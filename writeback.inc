/* SPDX-License-Identifier: BSD-2-Clause */
/* Small, aligned rewrites use the VM-backed FreeBSD buffer cache.
 * Keep one sequential range per vnode. Use a short cluster to avoid
 * retaining unbounded dirty data. Runs never cross an extent. */
static uint64_t cached_blocks, write_bios;
SYSCTL_U64(_vfs_xfs, OID_AUTO, cached_blocks, CTLFLAG_RD, &cached_blocks, 0,
	   "Blocks queued using bdwrite");
SYSCTL_U64(_vfs_xfs, OID_AUTO, write_bios, CTLFLAG_RD, &write_bios, 0,
	   "Buffer-cache writes submitted to GEOM");

static int
flush_run(struct vnode *vp)
{
	struct node *n = NODE(vp);
	if (!n->dirty_count)
		return 0;
	cluster_wbuild(vp, BS, n->dirty_first, n->dirty_count, 0);
	int e = vn_fsync_buf(vp, MNT_WAIT);
	if (!e)
		n->dirty_count = 0;
	return e;
}

static int
queue_block(struct vnode *vp, uint64_t lbn, uint64_t disk, uint8_t *src,
	    bool last)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	int e;
	if (n->dirty_count &&
	    (lbn != n->dirty_first + n->dirty_count ||
	     disk != n->dirty_disk + n->dirty_count ||
	     n->dirty_count >= MIN(32U, vp->v_mount->mnt_iosize_max / BS))) {
		if ((e = flush_run(vp)))
			return e;
	}
	if (!n->dirty_count) {
		n->dirty_first = lbn;
		n->dirty_disk = disk;
	}
	struct buf *bp = getblk(vp, lbn, BS, 0, 0, 0);
	if (!bp)
		return EIO;
	memcpy(bp->b_data, src, BS);
	bp->b_blkno = disk * (BS / DEV_BSIZE);
	bp->b_flags &= ~B_INVAL;
	bp->b_flags |= B_CLUSTEROK | B_CACHE;
	bp->b_dirtyoff = 0;
	bp->b_dirtyend = BS;
	n->dirty_count++;
	bdwrite(bp);
	atomic_add_64(&cached_blocks, 1);
	/* Timestamp batching counts requests, irrespective of cluster size. */
	if (!last)
		return 0;
	nanotime(&n->pending_time);
	n->pending++;
	if (n->pending >= 64) {
		uint64_t block;
		if ((e = flush_run(vp)) ||
		    (e = physical(fs, n->ino >> fs->inoplog, &block)))
			return e;
		return update_times(fs, n, block);
	}
	return 0;
}
