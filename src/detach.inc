/* SPDX-License-Identifier: BSD-2-Clause
 * Complete an independent unshare transaction before accepting user
 * data. A failed subsequent write leaves unchanged file contents.
 */
static int
detach_record(struct vnode *vp, unsigned index)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	const uint8_t *record = n->data + CORE + index * 16;
	uint64_t disk;
	if (extent_physical(fs, record, &disk))
		return EIO;
	unsigned len = be64dec(record + 8) & 0x1fffff;
	int e = xw_drain(vp, true);
	if (e)
		return e;
	if ((e = vinvalbuf(vp, 0, 0, 0)))
		return e;
	struct changes c = {.cow = true, .cow_index = index};
	uint8_t *ip;
	uint64_t target;
	sx_xlock(&fs->inode_lock);
	e = fs->failed ? EIO : layout_prepare(fs, n, &c, len, &ip, &target);
	if (!e) {
		for (unsigned i = 0; i < len; i++) {
			uint8_t *page;
			if ((e = read_block(fs, disk + i, &page)))
				break;
			e = g_write_data(fs->cp, (target + i) * BS, page, BS);
			g_free(page);
			if (e)
				break;
		}
		if (!e)
			e = layout_commit(fs, &c, ip);
		if (e)
			fs->failed = true;
		else {
			memcpy(n->data, ip, 512);
			fs->freeblocks = be64dec(c.ag + 144);
		}
	}
	release_changes(fs, c, e);
	sx_xunlock(&fs->inode_lock);
	return e == EALREADY ? 0 : e;
}

/* Validate the entire inline fork before any transaction. Each commit
 * leaves a readable inode even when a later reservation fails. */
static int
unshare_file(struct vnode *vp)
{
	struct node *n = NODE(vp);
	struct volume *fs = VOL(vp);
	uint64_t end = 0, blocks = 0;
	for (unsigned i = 0; i < n->count; i++) {
		const uint8_t *p = n->data + CORE + 16 * i;
		uint64_t key = be64dec(p), value = be64dec(p + 8);
		uint64_t disk, len = value & 0x1fffff;
		if (extent_physical(fs, p, &disk))
			return EIO;
		if ((key >> 63) || (key & 511) || (key >> 9) < end || !len ||
		    len > 256 || !disk || disk >= fs->blocks ||
		    len > fs->blocks - disk ||
		    len > fs->agsize - disk % fs->agsize)
			return EOPNOTSUPP;
		end = (key >> 9) + len;
		blocks += len;
	}
	if (end > howmany(n->size, BS) || blocks != be64dec(n->data + 64))
		return EOPNOTSUPP;
	for (unsigned i = 0; i < n->count; i++) {
		int error = detach_record(vp, i);
		if (error)
			return error;
	}
	return 0;
}
