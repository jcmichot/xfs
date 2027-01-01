/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * File data is owned by the FreeBSD VM. The default vnode pager uses
 * VOP_BMAP for mmap faults. cluster_read uses the same mapping for reads
 * and asynchronous read-ahead. Block size comes from the superblock.
 */
static int
xopen(struct vop_open_args *ap)
{
	struct vnode *vp = ap->a_vp;
	if (vp->v_type != VREG)
		return 0;
	if ((ap->a_mode & FWRITE) && !write_slot(vp))
		return EROFS;
	int e = vnode_create_vobject(vp, NODE(vp)->size, ap->a_td);
	if (!e && !write_slot(vp) && !(vn_irflag_read(vp) & VIRF_PGREAD))
		vn_irflag_set_cond(vp, VIRF_PGREAD);
	return e;
}

/* Return DEV_BSIZE sectors, a hole (-1), and the number of additional
 * contiguous blocks. Never cluster across EOF or an extent boundary. */
static int
file_block(struct vnode *vp, daddr_t lbn, daddr_t *sector, int *more)
{
	struct node *n = NODE(vp);
	struct volume *fs = VOL(vp);
	if (more)
		*more = 0;
	*sector = -1;
	if (vp->v_type != VREG || lbn < 0)
		return EINVAL;
	uint64_t end = howmany(n->size, fs->bs);
	if ((uint64_t)lbn >= end)
		return 0;
	unsigned run = 1;
	uint64_t disk;
	int e = map_run(fs, n, lbn, &disk, &run);
	if (e || !disk)
		return e;
	run = MIN(run, end - lbn);
	if (!run || run > fs->blocks - disk)
		return EIO;
	*sector = disk * (fs->bs / DEV_BSIZE);
	unsigned limit =
	    MIN((u_long)io_kib * 1024, vp->v_mount->mnt_iosize_max);
	limit = MAX(1U, MIN(limit, 1024U * 1024) / fs->bs);
	if (more)
		*more = MIN(run, limit) - 1;
	return 0;
}

static int
xbmap(struct vop_bmap_args *ap)
{
	if (ap->a_bop)
		*ap->a_bop = &VOL(ap->a_vp)->dev->v_bufobj;
	if (ap->a_runb)
		*ap->a_runb = 0;
	if (!ap->a_bnp)
		return 0;
	return file_block(ap->a_vp, ap->a_bn, ap->a_bnp, ap->a_runp);
}

static int
xstrategy(struct vop_strategy_args *ap)
{
	struct buf *bp = ap->a_bp;
	struct vnode *vp = ap->a_vp;
	int e = 0;
	if (bp->b_iocmd == BIO_WRITE) {
		/* Only emit full mapped buffers with the expected physical
		 * address. */
		uint64_t disk = 0;
		unsigned run = 0;
		struct node *n = NODE(vp);
		if (!write_slot(vp) || !n->dirty_count || bp->b_lblkno < 0 ||
		    (uint64_t)bp->b_lblkno < n->dirty_first ||
		    (uint64_t)bp->b_lblkno + bp->b_bcount / BS >
			n->dirty_first + n->dirty_count ||
		    bp->b_bcount <= 0 || bp->b_bcount % BS ||
		    map_run(VOL(vp), NODE(vp), bp->b_lblkno, &disk, &run) ||
		    !disk || bp->b_blkno != disk * (BS / DEV_BSIZE) ||
		    bp->b_bcount / BS > run)
			e = EROFS;
		else
			atomic_add_64(&write_bios, 1);
	} else if (bp->b_iocmd != BIO_READ)
		e = EROFS;
	else if (bp->b_blkno == bp->b_lblkno)
		e = file_block(vp, bp->b_lblkno, &bp->b_blkno, NULL);
	if (e) {
		bp->b_error = e;
		bp->b_ioflags |= BIO_ERROR;
		bufdone(bp);
		return 0;
	}
	if (bp->b_blkno == -1) {
		vfs_bio_clrbuf(bp);
		bufdone(bp);
		return 0;
	}
	atomic_add_64(&data_ios, 1);
	atomic_add_64(&disk_bytes, bp->b_bcount);
	if (bp->b_flags & B_ASYNC)
		atomic_add_64(&async_ios, 1);
	bp->b_iooffset = dbtob(bp->b_blkno);
	BO_STRATEGY(&VOL(vp)->dev->v_bufobj, bp);
	return 0;
}

/* Only touch VM state in the unlocked fast path. Restore the full residual
 * after each bounded page grab, including on partial hits and errors. */
static int
xpgread(struct vop_read_pgcache_args *ap)
{
	struct uio *u = ap->a_uio;
	if (write_slot(ap->a_vp))
		return EJUSTRETURN;
	if (u->uio_offset < 0 || (ap->a_ioflag & IO_DIRECT))
		return EJUSTRETURN;
	while (u->uio_resid > 0) {
		ssize_t before = u->uio_resid;
		ssize_t chunk = MIN(before, ptoa(io_hold_cnt));
		u->uio_resid = chunk;
		int e = vn_read_from_obj(ap->a_vp, u);
		u->uio_resid += before - chunk;
		atomic_add_64(&vm_bytes, before - u->uio_resid);
		atomic_add_64(&read_bytes, before - u->uio_resid);
		if (e)
			return e;
		if (before == u->uio_resid)
			return EJUSTRETURN;
	}
	return 0;
}

/* A large, aligned read miss can avoid allocating pages for a one-pass
 * stream. Resident pages have already been tried by xpgread. Immutable
 * read-only media let this path coexist with the generic vnode pager. */
static unsigned stream_mib = 192;
static uint64_t stream_bytes;
SYSCTL_UINT(_vfs_xfs, OID_AUTO, stream_mib, CTLFLAG_RW, &stream_mib, 0,
	    "Minimum file MiB for direct streaming, zero disables");
SYSCTL_U64(_vfs_xfs, OID_AUTO, stream_bytes, CTLFLAG_RD, &stream_bytes, 0,
	   "Bytes delivered directly from initialized extents");

static int
stream_read(struct vnode *vp, struct uio *u, uint64_t size)
{
	struct volume *fs = VOL(vp);
	unsigned threshold = stream_mib;
	unsigned limit =
	    MIN((u_long)io_kib * 1024, vp->v_mount->mnt_iosize_max);
	size_t bytes = MIN((uint64_t)u->uio_resid, size - u->uio_offset);
	bytes = rounddown(MIN(bytes, limit), fs->bs);
	if (!threshold || size < ((uint64_t)threshold << 20) ||
	    bytes < 128 * 1024 || u->uio_offset % fs->bs)
		return 0;
	uint64_t disk;
	unsigned run = 1;
	int e = map_run(fs, NODE(vp), u->uio_offset / fs->bs, &disk, &run);
	if (e || !disk)
		return e;
	bytes = MIN(bytes / fs->bs, run) * fs->bs;
	if (bytes < 128 * 1024)
		return 0;
	if (disk >= fs->blocks || bytes / fs->bs > fs->blocks - disk)
		return EIO;
	uint8_t *p = g_read_data(fs->cp, disk * fs->bs, bytes, &e);
	if (!p)
		return e ? e : EIO;
	atomic_add_64(&data_ios, 1);
	atomic_add_64(&disk_bytes, bytes);
	ssize_t before = u->uio_resid;
	e = uiomove(p, bytes, u);
	g_free(p);
	atomic_add_64(&stream_bytes, before - u->uio_resid);
	atomic_add_64(&read_bytes, before - u->uio_resid);
	return e;
}

static int
xread(struct vop_read_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct uio *u = ap->a_uio;
	if (vp->v_type != VREG)
		return EISDIR;
	if (u->uio_offset < 0)
		return EINVAL;
	struct volume *fs = VOL(vp);
	uint64_t size = NODE(vp)->size;
	while (u->uio_resid && (uint64_t)u->uio_offset < size) {
		ssize_t pending = u->uio_resid;
		int direct = write_slot(vp) ? 0 : stream_read(vp, u, size);
		if (direct)
			return direct;
		if (pending != u->uio_resid)
			continue;
		daddr_t lbn = u->uio_offset / fs->bs;
		unsigned off = u->uio_offset % fs->bs;
		unsigned len =
		    MIN((uint64_t)(fs->bs - off), size - u->uio_offset);
		struct buf *bp = NULL;
		int e;
		if ((uint64_t)(lbn + 1) * fs->bs < size &&
		    !(vp->v_mount->mnt_flag & MNT_NOCLUSTERR) && io_kib > 4)
			e = cluster_read(vp, size, lbn, fs->bs, NOCRED,
					 u->uio_resid,
					 (unsigned)ap->a_ioflag >> 16, 0, &bp);
		else
			e = bread(vp, lbn, fs->bs, NOCRED, &bp);
		if (e)
			return e;
		ssize_t before = u->uio_resid;
		if (bp->b_resid != 0)
			e = EIO;
		else
			e = uiomove(bp->b_data + off, len, u);
		brelse(bp);
		atomic_add_64(&read_bytes, before - u->uio_resid);
		if (e)
			return e;
	}
	return 0;
}
