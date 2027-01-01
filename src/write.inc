/* SPDX-License-Identifier: BSD-2-Clause */
/* Buffered overwrites and bounded allocation on compatible XFS V5 volumes. */
#define V4_CORE 100
#define XFS_INODE_PREALLOC 0x0002U /* Linux fallocate / retained preallocation. */
#define V4_MAX_ITEMS 48 /* At most 200 KiB of buffer payload. */
#define V4_MAX_LEAVES 7 /* Keep room for directory pages in the journal. */

static bool xw_slot(struct vnode *vp)
{
	if (VOL(vp)->v4 || vp->v_type != VREG || !namespace_inode(VOL(vp), NODE(vp)->ino) || (vp->v_mount->mnt_flag & MNT_RDONLY))
		return false;
	const uint8_t *p = NODE(vp)->data;
	bool tree =
	    p[5] == BTREE && NODE(vp)->count > NODE(vp)->forklen / 16 &&
	    NODE(vp)->count <= 2 * BM_LIMIT &&
	    (be32dec(p + CORE) == 0x10001 || be32dec(p + CORE) == 0x10002);
	return (p[5] == EXTENTS || tree) && (be32dec(p + 16) > 0 || NODE(vp)->orphan) &&
	       !(be16dec(p + 90) & ~2U) && !(be16dec(p + 2) & 06000) &&
	       (be64dec(p + 120) == 24 ||
		(VOL(vp)->reflink && be64dec(p + 120) == 26 &&
		 p[5] == EXTENTS && NODE(vp)->count &&
		 NODE(vp)->count <= 21)) &&
	       (!p[82] || (p[83] == EXTENTS && !be32dec(p + 76)) ||
		(p[5] == EXTENTS && p[83] == LOCAL));
}

/* Existing initialized blocks need no BMAP allocation or root change.
 * Keep namespace and truncate paths on the narrower xw_slot predicate. */
static bool write_slot(struct vnode *vp)
{
	if (xw_slot(vp))
		return true;
	if (vp->v_type != VREG || (vp->v_mount->mnt_flag & MNT_RDONLY))
		return false;
	const uint8_t *p = NODE(vp)->data;
	if (VOL(vp)->v4) {
		/* PREALLOC records are handled by the legacy extent writer.
		 * Keep immutable, append-only, realtime and all other special
		 * inode flags out of this experimental update path. */
		uint16_t inode_flags = be16dec(p + 90);
		return VOL(vp)->v4write &&
		    (p[5] == EXTENTS || (p[5] == BTREE &&
		    be16dec(p + V4_CORE) && be16dec(p + V4_CORE) <= 9)) &&
		    (be32dec(p + 16) > 0 || NODE(vp)->orphan) && !(inode_flags & ~XFS_INODE_PREALLOC) &&
		    !(be16dec(p + 2) & 06000) &&
		    (!p[82] || (p[83] == EXTENTS && !be16dec(p + 80)));
	}
	return namespace_inode(VOL(vp), NODE(vp)->ino) && p[5] == BTREE && be16dec(p + CORE) && be16dec(p + CORE) <= 9 &&
	       (be32dec(p + 16) > 0 || NODE(vp)->orphan) && !be16dec(p + 90) &&
	       !(be16dec(p + 2) & 06000) && be64dec(p + 120) == 24 &&
	       (!p[82] || p[83] == LOCAL ||
		(p[83] == EXTENTS && !be32dec(p + 76)));
}

/* Check the allocation group header, then the selected reverse-map leaf.
 * A run must be covered by exactly one owner, with no flag bits or
 * conflicting records. Negative owner -7 denotes an inode allocation. */
static int owner_check(struct volume *fs, uint64_t disk, unsigned count,
		       uint64_t owner, uint64_t logical)
{
	unsigned ag = disk / fs->agsize, start = disk % fs->agsize;
	uint64_t base = (uint64_t)ag * fs->agsize;
	if (ag >= fs->agcount || disk >= fs->blocks)
		return EIO;
	unsigned length = MIN((uint64_t)fs->agsize, fs->blocks - base);
	if (!count || count > length - start)
		return EIO;
	struct line *group, *tree;
	int e = pin_metadata(fs, base, &group, 1);
	if (e)
		return e;
	const uint8_t *a = group->data + 512;
	unsigned root = be32dec(a + 24);
	unsigned height = be32dec(a + 36);
	bool ok = be32dec(a) == 0x58414746 && be32dec(a + 8) == ag &&
		  be32dec(a + 12) == length && height && height <= 16 && root &&
		  root < length && !memcmp(a + 64, fs->uuid, 16) &&
		  valid_crc(a, 512, 216);
	drop_line(group);
	if (!ok)
		return EOPNOTSUPP;
	e = pin_metadata(fs, base + root, &tree, 1);
	if (e)
		return e;
	const uint8_t *p = tree->data;
	/* RMAP internal keys contain inclusive low and high bounds.
	 * Reject ambiguous paths before allowing an in-place overwrite. */
	while (height > 1) {
		unsigned entries = be16dec(p + 6), capacity = (BS - 56) / 44;
		if (be32dec(p) != 0x524d4233 || be16dec(p + 4) != height - 1 ||
		    !entries || entries > capacity ||
		    be64dec(p + 16) != (base + root) * 8 ||
		    memcmp(p + 32, fs->uuid, 16) || be32dec(p + 48) != ag ||
		    !valid_crc(p, BS, 52)) {
			drop_line(tree);
			return EIO;
		}
		unsigned child = 0;
		for (unsigned j = 0; j < entries; j++) {
			unsigned lo = be32dec(p + 56 + 40 * j);
			unsigned hi = be32dec(p + 76 + 40 * j);
			if (hi < lo || hi >= length) {
				drop_line(tree);
				return EIO;
			}
			if (hi < start || lo >= start + count)
				continue;
			if (child || lo > start || hi < start + count - 1) {
				drop_line(tree);
				return EOPNOTSUPP;
			}
			child = be32dec(p + 56 + capacity * 40 + j * 4);
			if (!child || child >= length) {
				drop_line(tree);
				return EIO;
			}
		}
		drop_line(tree);
		if (!child)
			return EIO;
		root = child;
		height--;
		if ((e = pin_metadata(fs, base + root, &tree, 1)))
			return e;
		p = tree->data;
	}
	unsigned nr = be16dec(p + 6);
	e = EIO;
	if (be32dec(p) != 0x524d4233 || be16dec(p + 4) || nr > (BS - 56) / 24 ||
	    be64dec(p + 16) != (base + root) * 8 ||
	    memcmp(p + 32, fs->uuid, 16) || be32dec(p + 48) != ag ||
	    !valid_crc(p, BS, 52))
		goto out;
	unsigned hits = 0;
	for (unsigned i = 0; i < nr; i++) {
		const uint8_t *r = p + 56 + i * 24;
		unsigned b = be32dec(r), len = be32dec(r + 4);
		if (!len || b >= length || len > length - b)
			goto out;
		if (b + len <= start || b >= start + count)
			continue;
		if (b > start || b + len < start + count ||
		    be64dec(r + 8) != owner)
			goto out;
		/* A BMBT owner has no logical offset, including inside
		 * a run of consecutive metadata blocks. */
		if (logical == (1ULL << 62)) {
			if (be64dec(r + 16) != logical)
				goto out;
		} else if (owner == (uint64_t)-5) {
			if (be64dec(r + 16) || logical)
				goto out;
		} else if (owner != (uint64_t)-7 && owner != (uint64_t)-6 &&
			   (logical < start - b ||
			    be64dec(r + 16) != logical - (start - b)))
			goto out;
		hits++;
	}
	if (hits == 1)
		e = 0;
out:
	drop_line(tree);
	return e;
}

#include "transactions.inc"
#include "allocation.inc"
/* Serialize the read-modify-write of the shared inode block. Only
 * size, timestamps, change counter, LSN and checksum change. Log the core
 * before writing home.
 */
static int update_times(struct volume *fs, struct node *n, uint64_t block)
{
	uint8_t *page;
	int e = read_block(fs, block, &page);
	if (e)
		return e;
	uint8_t *p = page + (n->ino & 7) * 512;
	if (memcmp(n->data, p, 512) || !valid_crc(p, 512, 100)) {
		g_free(page);
		return EIO;
	}
	struct timespec t = n->pending_time;
	uint64_t stamp;
	if (be64dec(p + 120) & 8)
		stamp = ((uint64_t)t.tv_sec + 2147483648ULL) * 1000000000ULL +
			t.tv_nsec;
	else {
		if (t.tv_sec > INT32_MAX) {
			g_free(page);
			return EOVERFLOW;
		}
		stamp = ((uint64_t)t.tv_sec << 32) | t.tv_nsec;
	}
	be64enc(p + 56, n->size);
	be64enc(p + 40, stamp);
	be64enc(p + 48, stamp);
	be64enc(p + 104, be64dec(p + 104) + 1);
	e = xw_record(fs, p, block);
	if (e) {
		g_free(page);
		return e;
	}
	le32enc(p + 100, 0);
	le32enc(p + 100, ~calculate_crc32c(~0U, p, 512));
	e = g_write_data(fs->cp, block * BS, page, BS);
	if (e) {
		g_free(page);
		return e;
	}
	memcpy(n->data, p, 512);
	n->pending = 0;
	n->home_dirty = true;
	struct line **slot =
	    &fs->cache->meta[(block ^ (block >> 9)) % META_LINES];
	drop_line(publish(fs->cache, slot, block, BS, page));
	return 0;
}

#include "writeback.inc"
#include "holewrite.inc"
#include "detach.inc"
#include "legacy.inc"
/* Map and validate before touching disk. Stage bounded requests, merging
 * partial edge blocks only. Full aligned blocks avoid a read entirely. */
static int xw_piece(struct vop_write_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct uio *u = ap->a_uio;
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	if (!write_slot(vp) || ap->a_cred->cr_uid != 0)
		return EROFS;
	if (VOP_ISLOCKED(vp) != LK_EXCLUSIVE)
		return EBUSY;
	if (u->uio_offset < 0 || u->uio_resid < 0)
		return EINVAL;
	if (!u->uio_resid)
		return 0;
	if (fs->v4)
		return v4_change(vp, u, 0);
	if (be64dec(n->data + 120) & 2) {
		int err = unshare_file(vp);
		if (err)
			return err;
	}
	/* The separate layout path handles extension beyond the final block.
	 * Sparse gaps are explicitly cleared before recording the new size. */
	if (ap->a_ioflag & IO_APPEND)
		u->uio_offset = n->size;
	uint64_t start = u->uio_offset, first = start / BS, inode;
	uint64_t end = start + (uint64_t)u->uio_resid;

	if (end > INT64_MAX || u->uio_resid > 1024 * 1024)
		return EFBIG;
	if (!xw_slot(vp) && end > roundup2(n->size, (uint64_t)BS)) {
		if (first < howmany(n->size, BS))
			return EOPNOTSUPP;
		return fill_hole(vp, u);
	}
	if ((start < n->size || start > n->size || (!n->count && n->size)) &&
	    !(be16dec(n->data + 90) & 2)) {
		uint64_t disk;
		int err = map_block(fs, n, first, &disk);
		if (err)
			return err;
		if (!disk)
			return fill_hole(vp, u);
	}
	bool cached = n->count == 1 && start % BS == 0 &&
		      (u->uio_resid == BS ||
		       (fs->cachelarge && u->uio_resid % BS == 0)) &&
		      end <= n->size &&
		      !(ap->a_ioflag & (IO_SYNC | IO_DIRECT)) &&
		      !fs->stop_after;
	if (!cached && n->dirty_count) {
		int err = flush_run(vp);
		if (err)
			return err;
	}
	if (end > roundup2(n->size, (uint64_t)BS)) {
		/* Earlier overwrites on this descriptor may have queued a core
		 * update. Finish it before snapshotting the inode for growth.
		 */
		int err = n->pending ? xw_drain(vp, false) : 0;
		return err ? err : layout_write(vp, u);
	}
	if (end > INT64_MAX)
		return EFBIG;
	bool grow = end > n->size;
	if (u->uio_resid > 1024 * 1024)
		return E2BIG;
	unsigned skip = start % BS, total = howmany(skip + u->uio_resid, BS);
	int e = physical(fs, n->ino >> fs->inoplog, &inode);
	if (e || (e = owner_check(fs, inode, 1, (uint64_t)-7, 0)))
		return e;
	uint64_t *map = malloc(total * sizeof(*map), M_XRO, M_WAITOK);
	unsigned limit = MIN(maxphys, vp->v_mount->mnt_iosize_max) / BS;
	if (!limit) {
		e = EINVAL;
		goto finish;
	}
	for (unsigned i = 0; i < total;) {
		unsigned run = 1;
		uint64_t disk;
		e = map_run(fs, n, first + i, &disk, &run);
		if (e || !disk || !run) {
			e = EOPNOTSUPP;
			goto finish;
		}
		run = MIN(total - i, run);
		if ((e = owner_check(fs, disk, run, n->ino, first + i)))
			goto finish;
		for (unsigned j = 0; j < run; j++)
			map[i + j] = disk + j;
		i += run;
	}
	uint8_t *buf = g_malloc(total * BS, M_WAITOK);
	for (unsigned i = 0; i < total; i++) {
		unsigned off = i ? 0 : skip,
			 bytes = MIN(u->uio_resid, BS - off);
		if (bytes != BS) {
			uint8_t *old;
			if ((e = read_block(fs, map[i], &old)))
				goto release;
			memcpy(buf + i * BS, old, BS);
			g_free(old);
		}
		if (!i && start > n->size)
			memset(buf + n->size % BS, 0, start - n->size);
		if ((e = uiomove(buf + i * BS + off, bytes, u)))
			goto release;
	}
	if (cached) {
		sx_xlock(&fs->inode_lock);
		e = fs->failed ? EIO : 0;
		for (unsigned i = 0; !e && i < total; i++)
			e = queue_block(vp, first + i, map[i], buf + i * BS,
					i + 1 == total);
		if (e)
			fs->failed = true;
		sx_xunlock(&fs->inode_lock);
		goto release;
	}
	if ((e = vinvalbuf(vp, 0, 0, 0)))
		goto release;
	sx_xlock(&fs->inode_lock);
	if (fs->failed)
		e = EIO;
	else if (!fs->cycle || fs->cycle >= 0xfeedbabd)
		e = ENOSPC;
	else if ((be64dec(n->data + 120) & 24) != 24)
		e = EOPNOTSUPP;
	for (unsigned i = 0; !e && i < total;) {
		unsigned run = 1;
		while (i + run < total && run < limit &&
		       map[i + run] == map[i] + run)
			run++;
		e = g_write_data(fs->cp, map[i] * BS, buf + i * BS, run * BS);
		i += run;
	}
	if (!e) {
		uint64_t old = n->size;
		if (grow)
			n->size = end;
		nanotime(&n->pending_time);
		n->pending++;
		/* Keep a bounded batch of timestamp-only changes. Size changes
		 * and synchronous operations always commit before returning. */
		if (grow || n->pending >= 64 || (ap->a_ioflag & IO_SYNC) ||
		    fs->stop_after)
			e = update_times(fs, n, inode);
		if (e)
			n->size = old;
	}
	if (!e && (ap->a_ioflag & IO_SYNC))
		e = g_io_flush(fs->cp);
	if (e)
		fs->failed = true;
	sx_xunlock(&fs->inode_lock);
	if (!e && grow)
		vnode_pager_setsize(vp, n->size);
release:
	g_free(buf);
finish:
	free(map, M_XRO);
	return e;
}
/*
 * Keep bounded transactions even for a large writev. Resolve append once
 * under the vnode lock. Expose only completed chunks to the caller, since
 * layout preparation can fail after consuming the temporary uio.
 */
static int
xw_write(struct vop_write_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct uio *u = ap->a_uio;
	if (!write_slot(vp) || ap->a_cred->cr_uid != 0)
		return EROFS;
	if (VOP_ISLOCKED(vp) != LK_EXCLUSIVE)
		return EBUSY;
	if (u->uio_resid < 0 || u->uio_offset < 0)
		return EINVAL;
	if (!u->uio_resid)
		return 0;
	struct node *n = NODE(vp);
	uint64_t start = (ap->a_ioflag & IO_APPEND) ? n->size : (uint64_t)u->uio_offset;
	if ((uint64_t)u->uio_resid > INT64_MAX - start)
		return EFBIG;

	struct vop_write_args piece = *ap;
	struct uio *cursor = cloneuio(u);
	piece.a_uio = cursor;
	piece.a_ioflag &= ~IO_APPEND;
	cursor->uio_offset = start;
	ssize_t done = 0;
	int e = 0;
	while (done < u->uio_resid) {
		uint64_t pos = cursor->uio_offset;
		size_t bytes = MIN(u->uio_resid - done, 1024 * 1024);
		/* Do not mix overwrite, hole insertion and extension in
		 * a single allocator transaction. */
		if (VOL(vp)->v4 && pos >= n->size && pos / BS == n->size / BS && pos % BS)
			bytes = MIN(bytes, BS - pos % BS);
		if (VOL(vp)->v4 && pos >= n->size) {
			unsigned window_blocks;

			e = v4_write_window(VOL(vp), n, pos / BS, &window_blocks);
			if (e || !window_blocks) {
				if (!e)
					e = EIO;
				break;
			}
			bytes = MIN(bytes, (uint64_t)window_blocks * BS - pos % BS);
		} else if (pos < n->size) {
			uint64_t disk;
			unsigned run = 1;
			e = map_run(VOL(vp), n, pos / BS, &disk, &run);
			if (e)
				break;
			bytes = MIN(bytes, n->size - pos);
			bytes = MIN(bytes, (uint64_t)run * BS - pos % BS);
		}
		cursor->uio_resid = bytes;
		e = xw_piece(&piece);
		if (e || cursor->uio_resid) {
			if (!e)
				e = EIO;
			break;
		}
		done += bytes;
	}
	freeuio(cursor);
	if (!done)
		return e;
	u->uio_offset = start + done;
	u->uio_resid -= done;
	while (done) {
		struct iovec *iov = u->uio_iov;
		size_t bytes = MIN((size_t)done, iov->iov_len);
		if (bytes)
			iov->iov_base = (char *)iov->iov_base + bytes;
		iov->iov_len -= bytes;
		done -= bytes;
		if (!iov->iov_len) {
			u->uio_iov++;
			u->uio_iovcnt--;
		}
	}
	/* A committed prefix cannot be rolled back across transactions.
	 * Preserve I/O failures. Report a short write on resource exhaustion. */
	return e == ENOSPC || e == EFBIG ? 0 : e;
}

/* Called with vnode locked. Close commits pending metadata but
 * only explicit fsync requests a further home-block barrier. */
static int xw_drain(struct vnode *vp, bool sync)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	uint64_t block;
	sx_xlock(&fs->inode_lock);
	int e = fs->failed ? EIO : flush_run(vp);
	if (!e && n->pending) {
		e = physical(fs, n->ino >> fs->inoplog, &block);
		if (!e)
			e = update_times(fs, n, block);
	}
	/* A second fsync with no intervening inode write needs no barrier. */
	if (!e && sync && n->home_dirty) {
		e = g_io_flush(fs->cp);
		if (!e)
			n->home_dirty = false;
	}
	if (e)
		fs->failed = true;
	sx_xunlock(&fs->inode_lock);
	return e;
}
static int xw_fsync(struct vop_fsync_args *ap)
{
	if (!write_slot(ap->a_vp))
		return vop_stdfsync(ap);
	return xw_drain(ap->a_vp, true);
}
static int xw_close(struct vop_close_args *ap)
{
	if (!(ap->a_fflag & FWRITE) || !write_slot(ap->a_vp))
		return 0;
	return xw_drain(ap->a_vp, false);
}
