/* SPDX-License-Identifier: BSD-2-Clause
 * Exact, aligned deallocation. Reject partial records before commit. */
static int
xfs_deallocate(struct vop_deallocate_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct node *n = NODE(vp);
	struct volume *fs = VOL(vp);
	off_t off = *ap->a_offset, len = *ap->a_len;
	if (VOL(vp)->v4 || !ap->a_cred || ap->a_cred->cr_uid || !write_slot(vp))
		return EACCES;
	if (n->data[5] != BTREE || VOP_ISLOCKED(vp) != LK_EXCLUSIVE ||
	    off < 0 || len <= 0 || off % BS || len % BS ||
	    off / BS > UINT32_MAX || (uint64_t)off + len > n->size ||
	    n->count <= BM_LIMIT)
		return EOPNOTSUPP;
	int e = xw_drain(vp, true);
	if (e || (e = vinvalbuf(vp, 0, 0, 0)))
		return e;
	struct changes c = {
	    .shrink = true, .punch = true, .logical = off / BS, .newsize = len};
	uint8_t *ip;
	uint64_t unused;
	sx_xlock(&fs->inode_lock);
	e = fs->failed ? EIO : layout_prepare(fs, n, &c, 0, &ip, &unused);
	if (!e) {
		e = layout_commit(fs, &c, ip);
		if (e)
			fs->failed = true;
		else {
			memcpy(n->data, ip, 512);
			n->count = be64dec(ip + 24);
			fs->freeblocks = be64dec(c.ag + 144);
			*ap->a_offset += len;
			*ap->a_len = 0;
		}
	}
	release_changes(fs, c, e);
	sx_xunlock(&fs->inode_lock);
	return e;
}
