/* SPDX-License-Identifier: BSD-2-Clause */
/* Attribute fork mappings are independent of data fork extents. */
static int
attr_block(struct vnode *vp, unsigned logical, bool leaf, uint8_t **out)
{
	struct volume *fs = VOL(vp);
	uint8_t *p = NODE(vp)->data;
	unsigned off = CORE + 8U * p[82], count = (be64dec(p + 120) & 16)
						      ? be32dec(p + 76)
						      : be16dec(p + 80);
	if (off >= fs->isize ||
	    (p[83] == EXTENTS && count > (fs->isize - off) / 16))
		return EIO;
	if (!count)
		return ENOATTR;
	uint64_t disk = 0;
	unsigned run;
	int e = p[83] == BTREE
		    ? map_tree(fs, NODE(vp), p + off, fs->isize - off, logical,
			       &disk, &run)
		    : records(fs, p + off, count, logical, &disk, &run);
	if (e || !disk)
		return EIO;
	if ((e = read_block(fs, disk, &p)))
		return e;
	if (!valid_crc(p, fs->bs, 12) ||
	    memcmp(p + (leaf ? 32 : 16), fs->uuid, 16) ||
	    be64dec(p + (leaf ? 48 : 32)) != NODE(vp)->ino ||
	    be64dec(p + (leaf ? 16 : 40)) != disk * (fs->bs / 512)) {
		g_free(p);
		return EIO;
	}
	*out = p;
	return 0;
}

/* XARM carries 56 bytes of metadata per remote value block. */
static int
remote_attr(struct vnode *vp, unsigned block, uint8_t *dst, unsigned size)
{
	for (unsigned pos = 0; pos < size; block++) {
		uint8_t *p;
		int e = attr_block(vp, block, false, &p);
		if (e)
			return EIO;
		unsigned n = MIN(size - pos, VOL(vp)->bs - 56);
		if (be32dec(p) != 0x5841524d || be32dec(p + 4) != pos ||
		    be32dec(p + 8) != n)
			e = EIO;
		else
			memcpy(dst + pos, p + 56, n);
		g_free(p);
		if (e)
			return e;
		pos += n;
	}
	return 0;
}

/* Descend to the leftmost attribute leaf. Walk the linked leaves in
 * order for enumeration and ACL lookup, validating each block before
 * exposing a value. Never treat a broken chain as a missing ACL. */
static int
leaf_attrs(struct vnode *vp, int flags, const char *name, uint8_t **value,
	   size_t *len, struct uio *list)
{
	uint8_t *p;
	unsigned bs = VOL(vp)->bs, block = 0, previous = 0, count;
	uint64_t budget = MIN(be64dec(NODE(vp)->data + 64), UINT32_MAX);
	int level = -1, e;
	for (;;) {
		e = attr_block(vp, block, true, &p);
		if (e == ENOATTR && !block)
			return name ? ENOATTR : 0;
		if (e)
			return e == ENOATTR ? EIO : e;
		count = be16dec(p + 56);
		if (be16dec(p + 8) != DA_NODE)
			break;
		int height = be16dec(p + 58);
		if (!count || count > (bs - 64) / 8 || height < 1 ||
		    height > 8 || (level >= 0 && height != level) ||
		    !be32dec(p + 68)) {
			g_free(p);
			return EIO;
		}
		level = height - 1;
		block = be32dec(p + 68);
		g_free(p);
	}
next_leaf:
	if (!budget-- || level > 0 || be16dec(p + 8) != 0x3bee ||
	    be32dec(p + 4) != previous) {
		g_free(p);
		return EIO;
	}
	count = be16dec(p + 56);
	e = EIO;
	if (count > (bs - 80) / 8)
		goto done;
	for (unsigned i = 0; i < count; i++) {
		uint8_t *entry = p + 80 + 8 * i;
		unsigned off = be16dec(entry + 4), f = entry[6],
			 h = (f & 1) ? 3 : 9;
		if (off < 80 + 8 * count || off > bs - h || (f & 0x80))
			goto done;
		uint8_t *q = p + off, *key = q + h;
		unsigned n = q[h - 1],
			 v = (f & 1) ? be16dec(q) : be32dec(q + 4);
		if (!n || n > bs - off - h || v > 65536 ||
		    ((f & 1) && v > bs - off - h - n))
			goto done;
		if ((f & ~1U) != flags)
			continue;
		if (!name) {
			*len += 1 + n;
			if (list) {
				int err = uiomove(key - 1, 1 + n, list);
				if (err) {
					e = err;
					goto done;
				}
			}
		} else if (strlen(name) == n && !memcmp(key, name, n)) {
			*len = v;
			*value = malloc(MAX(1U, v), M_XRO, M_WAITOK);
			if (f & 1) {
				memcpy(*value, key + n, v);
				e = 0;
			} else
				e = remote_attr(vp, be32dec(q), *value, v);
			if (e) {
				free(*value, M_XRO);
				*value = NULL;
			}
			goto done;
		}
	}
	if (be32dec(p)) {
		previous = block;
		block = be32dec(p);
		g_free(p);
		e = attr_block(vp, block, true, &p);
		if (e)
			return EIO;
		goto next_leaf;
	}
	e = name ? ENOATTR : 0;
done:
	g_free(p);
	return e;
}
