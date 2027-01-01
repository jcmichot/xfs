/* SPDX-License-Identifier: BSD-2-Clause
 * Retain a path by level. The root is borrowed. All other pages belong
 * to the route until explicitly handed to a transaction. */
struct da_route {
	struct da_buffer node[9];
	unsigned db[9], slot[9], top;
	bool extend;
};
static void route_drop(struct da_route *r)
{
	for (unsigned i = 0; i < r->top; i++)
		if (r->node[i].p)
			g_free(r->node[i].p);
}
static int route_find(struct volume *fs, struct node *n, uint8_t *root,
		      uint64_t disk, uint32_t hash, struct da_route *r)
{
	unsigned level = be16dec(root + 58);
	if (!level || level > 8 || be16dec(root + 8) != DA_NODE)
		return EIO;
	r->top = level;
	r->db[level] = DA_ROOT;
	r->node[level] = (struct da_buffer){root, disk, 0x7800, BS};
	while (level) {
		uint8_t *p = r->node[level].p;
		unsigned count = be16dec(p + 56);
		if (!count || count > MAX_CHILD)
			return EIO;
		unsigned j = 0;
		while (j + 1 < count && be32dec(p + 64 + 8 * j) < hash)
			j++;
		unsigned high = be32dec(p + 64 + 8 * j),
			 db = be32dec(p + 68 + 8 * j);
		if (hash > high) {
			if (level != r->top && !r->extend)
				return EIO;
			r->extend = true;
		}
		if (db <= DA_ROOT || db >= FREE_DB)
			return EIO;
		r->slot[level] = j;
		level--;
		r->db[level] = db;
		struct da_buffer *z = &r->node[level];
		int e = large_page(fs, n, db, &z->disk, &z->p);
		if (e)
			return e;
		z->type = level ? 0x7800 : 0x7000;
		z->bytes = BS;
		p = z->p;
		unsigned nr = be16dec(p + 56);
		if (!nr || nr > MAX_CHILD || !valid_crc(p, BS, 12) ||
		    be64dec(p + 16) != z->disk * 8 ||
		    memcmp(p + 32, fs->uuid, 16) || be64dec(p + 48) != n->ino ||
		    be32dec(p + 56 + 8 * nr) != high ||
		    be16dec(p + 8) != (level ? DA_NODE : DA_LEAFN) ||
		    (level ? be16dec(p + 58) != level : be16dec(p + 58) > nr))
			return EIO;
	}
	return 0;
}
static int large_leaf(struct volume *fs, struct node *n, struct leaf_image *l,
		      uint32_t hash, uint8_t **out, unsigned *logical)
{
	struct da_route r = {0};
	int e = route_find(fs, n, l->page, l->disk, hash, &r);
	if (e)
		goto done;
	if (l->used + (r.extend ? r.top : 1) > nitems(l->extra)) {
		e = EOPNOTSUPP;
		goto done;
	}
	if (r.extend) {
		for (unsigned k = r.top; k; k--) {
			struct da_buffer *z = &r.node[k];
			be32enc(z->p + 64 + 8 * r.slot[k], hash);
			if (k != r.top) {
				z->bytes =
				    roundup2(64 + 8 * be16dec(z->p + 56), 128);
				l->extra[l->used++] = *z;
				z->p = NULL;
			}
		}
	}
	if (logical)
		*logical = r.db[0];
	for (unsigned j = 0; j < l->used; j++) {
		if (l->extra[j].disk == r.node[0].disk) {
			*out = l->extra[j].p;
			goto done;
		}
	}
	*out = r.node[0].p;
	l->extra[l->used++] = r.node[0];
	r.node[0].p = NULL;
done:
	route_drop(&r);
	return e;
}

/* A hash can span leaves. Follow only reciprocal sibling links and
 * retain the matching page, without adding read-only pages to the log. */
static int large_next(struct volume *fs, struct node *n, struct da_buffer *z,
		      unsigned *logical, uint32_t hash)
{
	unsigned count = be16dec(z->p + 56), next = be32dec(z->p);
	if (!next || be32dec(z->p + 56 + 8 * count) != hash)
		return ENOENT;
	if (next <= DA_ROOT || next >= FREE_DB || next == *logical)
		return EIO;
	uint64_t disk;
	uint8_t *p;
	int e = large_page(fs, n, next, &disk, &p);
	if (e)
		return e;
	count = be16dec(p + 56);
	if (!count || count > MAX_CHILD || be16dec(p + 58) > count ||
	    be16dec(p + 8) != DA_LEAFN || be32dec(p + 4) != *logical ||
	    !valid_crc(p, BS, 12) || be64dec(p + 16) != disk * 8 ||
	    memcmp(p + 32, fs->uuid, 16) || be64dec(p + 48) != n->ino) {
		g_free(p);
		return EIO;
	}
	if (be32dec(p + 64) != hash) {
		g_free(p);
		return ENOENT;
	}
	g_free(z->p);
	z->p = p;
	z->disk = disk;
	*logical = next;
	return 0;
}
