/* SPDX-License-Identifier: BSD-2-Clause
 * User attributes on the local fork. Preserve all unrelated entries
 * byte-for-byte, including SGI ACLs in the root namespace.
 */
static int
attr_commit(struct volume *fs, struct node *n, uint8_t *ip, uint8_t *page,
    uint64_t block)
{
	unsigned pos = fs->next, tid = 0x0f000000 + pos;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | pos;
	unsigned off = CORE + 8U * ip[82],
		 bytes = ip[82] ? be16dec(ip + off) : 0;
	uint8_t *h = g_malloc(BS, M_WAITOK);
	memset(h, 0, BS);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	unsigned regions = bytes ? 3 : 2;
	le32enc(p + 12, regions);
	uint8_t *format = p + 16 + 12;
	p = creation_item(p + 16, tid, ip, block, 0);
	if (bytes) {
		le16enc(format + 2, 3);
		le32enc(format + 4, 0x41);
		le16enc(format + 8, bytes);
		p = xw_op(p, tid, roundup2(bytes, 4), 0);
		memcpy(p, ip + off, bytes);
		p += roundup2(bytes, 4);
	}
	int e = finish_transaction(fs, h, p, tid, regions);
	if (!e) {
		be64enc(ip + 112, lsn);
		seal_block(ip, 512, 100);
		e = g_write_data(fs->cp, block * BS, page, BS);
	}
	if (!e)
		e = g_io_flush(fs->cp);
	if (e)
		fs->failed = true;
	return e;
}

static int
attr_change(struct vnode *vp, int ns, const char *name, struct uio *u,
	    struct ucred *cred)
{
	struct node *n = NODE(vp);
	struct volume *fs = VOL(vp);
	if (vp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;
	if (!cred || cred->cr_uid)
		return EPERM;
	if (ns != EXTATTR_NAMESPACE_USER || !xw_slot(vp) ||
	    n->data[5] != EXTENTS || be64dec(n->data + 120) != 24 ||
	    VOP_ISLOCKED(vp) != LK_EXCLUSIVE)
		return EOPNOTSUPP;
	unsigned k = strlen(name);
	if (!k || k > 255)
		return EINVAL;
	if (u && (u->uio_resid < 0 || u->uio_resid > 255))
		return E2BIG;
	unsigned v = u ? u->uio_resid : 0;
	uint8_t value[255], buf[512 - CORE] = {0};
	int e;
	if (u && (e = uiomove(value, v, u)))
		return e;
	if ((e = xw_drain(vp, true)))
		return e;
	uint8_t *page = NULL;
	uint64_t block;
	if (physical(fs, n->ino >> 3, &block))
		return EIO;
	sx_xlock(&fs->inode_lock);
	e = EIO;
	if (fs->failed || block >= fs->agsize ||
	    owner_check(fs, block, 1, (uint64_t)-7, 0))
		goto out;
	if ((e = read_block(fs, block, &page)))
		goto out;
	uint8_t *ip = page + 512 * (n->ino % 8);
	e = EIO;
	if (memcmp(ip, n->data, 512) || !valid_crc(ip, 512, 100))
		goto out;
	unsigned used = 4, count = 0, old = CORE + ip[82] * 8;
	bool found = false;
	if (ip[82] && ip[83] == LOCAL) {
		if (old + 4 > 512)
			goto out;
		unsigned end = old + be16dec(ip + old), pos = old + 4;
		if (end > 512 || end < pos)
			goto out;
		for (unsigned i = 0; i < ip[old + 2]; i++) {
			if (pos + 3 > end || !ip[pos])
				goto out;
			unsigned len = 3 + ip[pos] + ip[pos + 1];
			if (pos + len > end || (ip[pos + 2] & 0x80))
				goto out;
			if (!ip[pos + 2] && ip[pos] == k &&
			    !memcmp(ip + pos + 3, name, k)) {
				if (found)
					goto out;
				found = true;
			} else {
				memcpy(buf + used, ip + pos, len);
				used += len;
				count++;
			}
			pos += len;
		}
		if (pos != end)
			goto out;
	}
	if (!u && !found) {
		e = ENOATTR;
		goto out;
	}
	if (u) {
		if (used + 3 + k + v > sizeof(buf)) {
			e = ENOSPC;
			goto out;
		}
		buf[used] = k;
		buf[used + 1] = v;
		buf[used + 2] = 0;
		memcpy(buf + used + 3, name, k);
		memcpy(buf + used + 3 + k, value, v);
		used += 3 + k + v;
		count++;
	}
	unsigned space = sizeof(buf) - roundup2(used, 8);
	if (count && space < MAX(64U, 16U * n->count)) {
		e = ENOSPC;
		goto out;
	}
	/* Keep room for inline data mappings and a possible BMAP root. */
	unsigned fork = count ? MIN(space, 192U) : sizeof(buf);
	if (fork < 16 * n->count) {
		e = ENOSPC;
		goto out;
	}
	memset(ip + CORE + 16 * n->count, 0, sizeof(buf) - 16 * n->count);
	ip[82] = count ? fork / 8 : 0;
	ip[83] = count ? LOCAL : EXTENTS;
	if (count) {
		be16enc(buf, used);
		buf[2] = count;
		memcpy(ip + CORE + fork, buf, used);
	}
	struct timespec ts;
	nanotime(&ts);
	be64enc(ip + 40, ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 +
			     ts.tv_nsec);
	be64enc(ip + 104, be64dec(ip + 104) + 1);
	e = attr_commit(fs, n, ip, page, block);
	if (!e) {
		memcpy(n->data, ip, 512);
		n->forklen = fork;
		drop_line(publish(
		    fs->cache,
		    &fs->cache->meta[(block ^ (block >> 9)) % META_LINES],
		    block, BS, page));
		page = NULL;
	}
out:
	if (page)
		g_free(page);
	sx_xunlock(&fs->inode_lock);
	return e;
}
static int
xattr_set(struct vop_setextattr_args *ap)
{
	return attr_change(ap->a_vp, ap->a_attrnamespace, ap->a_name, ap->a_uio,
			   ap->a_cred);
}
static int
xattr_delete(struct vop_deleteextattr_args *ap)
{
	return attr_change(ap->a_vp, ap->a_attrnamespace, ap->a_name, NULL,
			   ap->a_cred);
}
