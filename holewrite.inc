/* SPDX-License-Identifier: BSD-2-Clause */
/* A write entirely inside an unmapped interval receives a new, zeroed
 * extent. Keep data stable before making the extent visible in the log. */
static int xw_drain(struct vnode *, bool);
static int
fill_hole(struct vnode *vp, struct uio *u)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	uint64_t start = u->uio_offset, end = start + u->uio_resid;
	unsigned skip = start % BS, total = howmany(skip + u->uio_resid, BS);
	if (end > (1ULL << 40) || u->uio_resid > 1024 * 1024)
		return EFBIG;
	int e = xw_drain(vp, true);
	if (e)
		return e;
	struct changes c = {.hole = true, .logical = start / BS};
	uint8_t *ip, *data = g_malloc(total * BS, M_WAITOK);
	uint64_t target;
	memset(data, 0, total * BS);
	sx_xlock(&fs->inode_lock);
	e = fs->failed ? EIO : layout_prepare(fs, n, &c, total, &ip, &target);
	sx_xunlock(&fs->inode_lock);
	if (!e)
		e = uiomove(data + skip, u->uio_resid, u);
	if (!e)
		e = vinvalbuf(vp, 0, 0, 0);
	sx_xlock(&fs->inode_lock);
	if (!e) {
		/* uiomove can sleep. Revalidate allocation state under the
		 * lock. */
		release_changes(fs, c, EAGAIN);
		memset(&c, 0, sizeof c);
		c.hole = true;
		c.logical = start / BS;
		e = fs->failed ? EIO
			       : layout_prepare(fs, n, &c, total, &ip, &target);
	}
	if (!e && end > n->size && n->size % BS) {
		uint64_t old;
		e = map_block(fs, n, n->size / BS, &old);
		if (!e && old) {
			uint8_t *page = NULL;
			e = owner_check(fs, old, 1, n->ino, n->size / BS);
			if (!e)
				e = read_block(fs, old, &page);
			if (!e) {
				memset(page + n->size % BS, 0,
				       BS - n->size % BS);
				e = g_write_data(fs->cp, old * BS, page, BS);
			}
			if (page)
				g_free(page);
		}
	}
	if (!e) {
		be64enc(ip + 56, MAX(end, n->size));
		unsigned limit = MIN(maxphys, vp->v_mount->mnt_iosize_max) / BS;
		if (!limit)
			e = EINVAL;
		for (unsigned i = 0; !e && i < total; i += limit)
			e = g_write_data(fs->cp, (target + i) * BS,
					 data + i * BS,
					 MIN(limit, total - i) * BS);
		if (!e)
			e = layout_commit(fs, &c, ip);
		if (e)
			fs->failed = true;
		else {
			memcpy(n->data, ip, 512);
			n->count = be64dec(ip + 24);
			n->size = be64dec(ip + 56);
			fs->freeblocks = be64dec(c.ag + 144);
		}
	}
	release_changes(fs, c, e);
	sx_xunlock(&fs->inode_lock);
	g_free(data);
	if (!e)
		vnode_pager_setsize(vp, n->size);
	return e;
}
