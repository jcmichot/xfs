/* SPDX-License-Identifier: BSD-2-Clause
 * One internal DA node, linked LeafN blocks and one directory free
 * space block. Every changed buffer belongs to the creation transaction.
 */
#define FREE_DB (2U * DA_ROOT)
#define DIR_FREE 0x58444633
#define MAX_CHILD ((BS - 64) / 8)

static int
da_page(struct volume *fs, struct node *n, struct leaf_image *l, unsigned db,
	uint64_t fresh, uint8_t **out)
{
	if (l->used == nitems(l->extra))
		return EOPNOTSUPP;
	struct da_buffer *z = &l->extra[l->used++];
	bool space = db == FREE_DB;
	z->type = space ? 0x6000 : 0x7000;
	z->bytes =
	    fresh ? BS : (space ? roundup2(66 + 2 * (n->size / BS), 128) : BS);
	if (fresh) {
		z->disk = fresh;
		z->p = g_malloc(BS, M_WAITOK);
		memset(z->p, 0, BS);
	} else {
		if (db <= DA_ROOT || db > FREE_DB ||
		    map_block(fs, n, db, &z->disk) || !z->disk ||
		    owner_check(fs, z->disk, 1, n->ino, db))
			return EIO;
		int e = read_block(fs, z->disk, &z->p);
		if (e)
			return e;
	}
	uint8_t *p = z->p;
	*out = p;
	if (fresh) {
		if (space)
			be32enc(p, DIR_FREE);
		else
			be16enc(p + 8, DA_LEAFN);
		be64enc(p + (space ? 8 : 16), fresh * 8);
		memcpy(p + (space ? 24 : 32), fs->uuid, 16);
		be64enc(p + (space ? 40 : 48), n->ino);
		return 0;
	}
	if ((space ? be32dec(p) != DIR_FREE : be16dec(p + 8) != DA_LEAFN) ||
	    !valid_crc(p, BS, space ? 4 : 12) ||
	    be64dec(p + (space ? 8 : 16)) != z->disk * 8 ||
	    memcmp(p + (space ? 24 : 32), fs->uuid, 16) ||
	    be64dec(p + (space ? 40 : 48)) != n->ino)
		return EIO;
	return 0;
}

/* Insert a directory mapping before the high logical free-space extent. */
static int
da_alloc(struct volume *fs, struct node *n, uint8_t *dir, struct changes *c,
	 unsigned db, unsigned len, uint64_t *disk)
{
	if (c->ag || c->noalloc)
		return ENOSPC;
	c->shrink = false;
	c->hole = true;
	c->logical = db;
	/* Both directory growth paths can use a deep reverse-map tree.
	 * Leaf1 promotion must split its paired owner before rm_finish. */
	c->directory_page = true;
	c->directory_pair = len == 2;
	uint8_t *ip;
	int e = bm_stage(fs, n, c);
	if (e)
		return e;
	e = layout_prepare(fs, n, c, len, &ip, disk);
	if (e)
		return e;
	if (len != 1)
		return bm_finish(fs, n, c, dir, ip);
	/* layout_prepare finalized the fork before recomputing RMAP keys. */
	dir[5] = ip[5];
	be64enc(dir + 24, be64dec(ip + 24));
	be64enc(dir + 64, be64dec(ip + 64));
	memcpy(dir + CORE, ip + CORE, n->forklen);
	return 0;
}

/* Reserve two adjacent physical blocks in one allocator operation.
 * The second has a different logical address in both fork and rmap. */
static int
da_promote(struct volume *fs, struct node *n, uint8_t *dir, struct changes *c,
	   struct leaf_image *l)
{
	uint64_t disk;
	int e = da_alloc(fs, n, dir, c, DA_ROOT + 1, 2, &disk);
	if (e)
		return e;
	unsigned count = be64dec(dir + 24), nr = be16dec(c->rmap + 6);
	if (dir[5] != EXTENTS || count >= n->forklen / 16 ||
	    nr >= c->rm_capacity)
		return ENOSPC;
	uint8_t *ex = dir + CORE + 16 * (count - 1);
	uint64_t value = be64dec(ex + 8);
	unsigned len = value & 0x1fffff;
	uint64_t extent_start;
	if (extent_physical(fs, ex, &extent_start))
		return EIO;
	if (len < 2 || extent_start + len != disk + 2 ||
	    (be64dec(ex) >> 9) + len != DA_ROOT + 3)
		return EIO;
	unsigned j = 0;
	uint8_t *r = c->rmap + 56;
	while (j < nr && be32dec(r) + c->base != extent_start) {
		j++;
		r += 24;
	}
	if (j == nr || be32dec(r + 4) != len || be64dec(r + 8) != n->ino ||
	    be64dec(r + 16) != (be64dec(ex) >> 9))
		return EIO;
	memmove(r + 24, r, 24 * (nr - j));
	be32enc(r + 4, len - 1);
	be32enc(r + 24, disk + 1 - c->base);
	be32enc(r + 28, 1);
	be64enc(r + 40, FREE_DB);
	be16enc(c->rmap + 6, nr + 1);
	be64enc(ex + 8, value - 1);
	be64enc(ex + 16, (uint64_t)FREE_DB << 9);
	extent_store(fs, ex + 16, disk + 1, 1);
	be64enc(dir + 24, count + 1);
	uint8_t *child, *space, *root = l->page;
	if ((e = da_page(fs, n, l, DA_ROOT + 1, disk, &child)) ||
	    (e = da_page(fs, n, l, FREE_DB, disk + 1, &space)))
		return e;
	be16enc(child + 56, l->count);
	memcpy(child + 64, root + 64, 8 * l->count);
	be32enc(space + 52, l->pages);
	be32enc(space + 56, l->pages);
	memcpy(space + 64, root + BS - 4 - 2 * l->pages, 2 * l->pages);
	memset(root + 56, 0, BS - 56);
	be16enc(root + 8, DA_NODE);
	be16enc(root + 56, 1);
	be16enc(root + 58, 1);
	be32enc(root + 64, be32dec(child + 56 + 8 * l->count));
	be32enc(root + 68, DA_ROOT + 1);
	l->node = true;
	/* The two logical owners are now distinct, so recursive RMAP
	 * propagation sees the final records and no stale high key. */
	return rm_finish(fs, c, (c->base ? c->other : c->ag) + 512);
}

static int
da_split(struct volume *fs, struct node *n, uint8_t *dir, struct changes *c,
	 struct leaf_image *l, unsigned slot, uint8_t *left)
{
	uint8_t *root = l->page, *entry = root + 64 + slot * 8;
	unsigned children = be16dec(root + 56), nr = be16dec(left + 56),
		 half = nr / 2;
	if (children >= MAX_CHILD)
		return ENOSPC;
	unsigned db = DA_ROOT + children + 1, next = be32dec(left);
	uint64_t disk;
	int e = da_alloc(fs, n, dir, c, db, 1, &disk);
	if (e)
		return e;
	uint8_t *right;
	if ((e = da_page(fs, n, l, db, disk, &right)))
		return e;
	if (next) {
		uint8_t *neighbor;
		if ((e = da_page(fs, n, l, next, 0, &neighbor)))
			return e;
		if (be32dec(neighbor + 4) != be32dec(entry + 4))
			return EIO;
		be32enc(neighbor + 4, db);
		l->extra[l->used - 1].bytes = 128;
	}
	be32enc(right, next);
	be32enc(right + 4, be32dec(entry + 4));
	be32enc(left, db);
	memcpy(right + 64, left + 64 + 8 * half, 8 * (nr - half));
	be16enc(right + 56, nr - half);
	be16enc(left + 56, half);
	memset(left + 64 + 8 * half, 0, 8 * (nr - half));
	memmove(entry + 8, entry, (children - slot) * 8);
	be32enc(entry, be32dec(left + 56 + 8 * half));
	be32enc(entry + 12, db);
	be16enc(root + 56, children + 1);
	return 0;
}

#include "nodeedit.inc"
static int
da_insert(struct volume *fs, struct node *n, uint8_t *dir, struct changes *c,
	  struct block_image *b, struct leaf_image *l, struct componentname *cn,
	  uint64_t ino, unsigned type)
{
	uint8_t *root = l->page, *space, *child;
	unsigned pages = n->size / BS, children = be16dec(root + 56);
	if (!children || children > MAX_CHILD || be16dec(root + 58) != 1 ||
	    be64dec(dir + 64) != pages + children + 2 + (n->data[5] == BTREE))
		return EOPNOTSUPP;
	uint8_t seen[MAX_CHILD + 1] = {0};
	for (unsigned i = 0; i < children; i++) {
		unsigned id = be32dec(root + 68 + 8 * i) - DA_ROOT;
		if (!id || id > children || seen[id] ||
		    (i &&
		     be32dec(root + 64 + 8 * i) < be32dec(root + 56 + 8 * i)))
			return EIO;
		seen[id] = 1;
	}
	uint32_t hash = name_hash(cn);
	unsigned slot = 0;
	while (slot + 1 < children && be32dec(root + 64 + 8 * slot) < hash)
		slot++;
	uint8_t *entry = root + 64 + 8 * slot;
	int e;
	if ((e = da_page(fs, n, l, FREE_DB, 0, &space)) ||
	    (e = da_page(fs, n, l, be32dec(entry + 4), 0, &child)))
		return e;
	unsigned nr = be16dec(child + 56);
	if (!nr || nr > 504 || be16dec(child + 58) > nr ||
	    be32dec(child + 56 + 8 * nr) != be32dec(entry) ||
	    be32dec(child) != (slot + 1 < children ? be32dec(entry + 12) : 0) ||
	    be32dec(child + 4) != (slot ? be32dec(entry - 4) : 0) ||
	    be32dec(space + 48) || be32dec(space + 52) != pages ||
	    be32dec(space + 56) != pages)
		return EOPNOTSUPP;
	if ((e = da_compact_stale(child, &nr)))
		return e;
	if (nr >= 504)
		return ENOSPC;
	unsigned step = roundup2(12 + cn->cn_namelen, 8), db = 0;
	while (db < pages && be16dec(space + 64 + 2 * db) < step)
		db++;
	unsigned pos = 64;
	if (db == pages) {
		if (pages >= (BS - 64) / 2 - 1)
			return ENOSPC;
		if ((e = da_alloc(fs, n, dir, c, db, 1, &b->disk)))
			return e;
		b->page = g_malloc(BS, M_WAITOK);
		memset(b->page, 0, BS);
		be32enc(b->page, 0x58444433);
		be64enc(b->page + 8, b->disk * 8);
		memcpy(b->page + 24, fs->uuid, 16);
		be64enc(b->page + 40, n->ino);
		be64enc(dir + 56, (pages + 1) * BS);
		be32enc(space + 52, pages + 1);
		be32enc(space + 56, pages + 1);
	} else {
		if (map_block(fs, n, db, &b->disk) || !b->disk ||
		    owner_check(fs, b->disk, 1, n->ino, db))
			return EIO;
		if ((e = read_block(fs, b->disk, &b->page)))
			return e;
		uint8_t *data = b->page;
		pos = be16dec(data + 48);
		if (!da_valid_data(fs, n, b->disk, data) ||
		    be16dec(space + 64 + 2 * db) != be16dec(data + 50))
			return EIO;
	}
	if (db == pages) {
		be16enc(b->page + 48, 64);
		be16enc(b->page + 50, BS - 64);
		da_unused(b->page, 64, BS - 64);
	}
	if ((e = da_place(b->page, cn, ino, type, &pos)))
		return e;
	be16enc(space + 64 + 2 * db, be16dec(b->page + 50));
	unsigned j = nr;
	while (j && be32dec(child + 56 + j * 8) > hash) {
		memcpy(child + 64 + j * 8, child + 56 + j * 8, 8);
		j--;
	}
	be32enc(child + 64 + j * 8, hash);
	be32enc(child + 68 + j * 8, (db * BS + pos) / 8);
	be16enc(child + 56, nr + 1);
	be32enc(entry, be32dec(child + 64 + nr * 8));
	l->node = true;
	if (nr >= 489 && !c->ag && !c->noalloc)
		return da_split(fs, n, dir, c, l, slot, child);
	return 0;
}
