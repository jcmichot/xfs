/* SPDX-License-Identifier: BSD-2-Clause
 * Edit a leaf in place when the directory already has enough data and
 * index space. Keep the high key, even for an unlink, using the XFS
 * stale address convention. No interior separator needs to move. */
#define DA_BESTS ((BS - 64) / 2)
static int large_page(struct volume *fs, struct node *n, unsigned db,
		      uint64_t *disk, uint8_t **out)
{
	if (map_block(fs, n, db, disk) || !*disk ||
	    owner_check(fs, *disk, 1, n->ino, db))
		return EIO;
	return read_block(fs, *disk, out);
}

#include "route.inc"
static int large_add(uint8_t *p, uint32_t hash, unsigned addr)
{
	unsigned count = be16dec(p + 56), stale = be16dec(p + 58);
	if (!count || count > MAX_CHILD || stale > count)
		return EIO;
	/* Reuse a stale slot without discarding the final separator. */
	if (stale) {
		for (unsigned i = 0; i < count; i++) {
			uint8_t *entry = p + 64 + i * 8;
			if (be32dec(entry + 4))
				continue;
			if (be32dec(entry) == hash) {
				be32enc(entry + 4, addr);
				be16enc(p + 58, stale - 1);
				return 0;
			}
			if (i + 1 < count) {
				memmove(entry, entry + 8, 8 * (count - i - 1));
				count--;
				be16enc(p + 58, stale - 1);
				break;
			}
		}
	}
	if (count == MAX_CHILD)
		return ENOSPC;
	unsigned j = 0;
	while (j < count && be32dec(p + 64 + 8 * j) < hash)
		j++;

	uint8_t *entry = p + 64 + 8 * j;
	memmove(entry + 8, entry, 8 * (count - j));
	be32enc(entry, hash);
	be32enc(entry + 4, addr);
	be16enc(p + 56, count + 1);
	return 0;
}

/* A longer rename may need another data page. Reuse an already
 * staged summary instead of writing two versions of the same block. */
static int large_relocate(struct volume *fs, struct node *n,
			  struct leaf_image *l, struct componentname *cn,
			  uint64_t ino, unsigned type, uint8_t *leaf)
{
	unsigned pages = n->size / BS, need = roundup2(12 + cn->cn_namelen, 8);
	if (l->used + 2 > nitems(l->extra))
		return ENOSPC;
	for (unsigned g = (pages - 1) / DA_BESTS + 1; g > 0;) {
		unsigned group = --g;
		struct da_buffer *z = NULL;
		for (unsigned j = 0; j < l->used; j++)
			if (l->extra[j].type == 0x6000 &&
			    be32dec(l->extra[j].p + 48) == group * DA_BESTS)
				z = &l->extra[j];
		bool fresh = !z;
		int e;
		if (fresh) {
			z = &l->extra[l->used++];
			z->type = 0x6000;
			z->bytes = BS;
			if ((e = large_page(fs, n, FREE_DB + group, &z->disk,
					    &z->p)))
				return e;
			uint8_t *p = z->p;
			if (!valid_crc(p, BS, 4) || be32dec(p) != DIR_FREE ||
			    be64dec(p + 8) != z->disk * 8 ||
			    memcmp(p + 24, fs->uuid, 16) ||
			    be64dec(p + 40) != n->ino ||
			    be32dec(p + 48) != group * DA_BESTS)
				return EIO;
		}
		unsigned nr = be32dec(z->p + 52);
		if (nr > DA_BESTS || nr > pages - group * DA_BESTS)
			return EIO;
		while (nr) {
			unsigned db = group * DA_BESTS + (--nr);
			uint8_t *best = z->p + 64 + 2 * nr;
			unsigned len = be16dec(best);
			if (len == 0xffff || len < need)
				continue;
			struct da_buffer *data = &l->extra[l->used++];
			data->type = 0x5800;
			data->bytes = BS;
			if ((e = large_page(fs, n, db, &data->disk, &data->p)))
				return e;
			if (!da_valid_data(fs, n, data->disk, data->p) ||
			    be16dec(data->p + 50) != len)
				return EIO;
			unsigned pos;
			if ((e = da_place(data->p, cn, ino, type, &pos)))
				return e;
			be16enc(best, be16dec(data->p + 50));
			return large_add(leaf, name_hash(cn),
					 db * (BS / 8) + pos / 8);
		}
		if (fresh) {
			g_free(z->p);
			memset(z, 0, sizeof(*z));
			l->used--;
		}
	}
	return ENOSPC;
}
/* Keep the last entry deletion and redistribution in one transaction.
 * Select a dense neighbour covered by the same free-space summary.
 * Only the address changes in the donor index, preserving separators. */
static int refill_group(struct volume *fs, struct node *n, struct leaf_image *l,
			uint8_t *summary, unsigned db, uint8_t *empty)
{
	if (l->used + 2 > nitems(l->extra))
		return EOPNOTSUPP;
	unsigned first = be32dec(summary + 48), nr = be32dec(summary + 52);
	for (unsigned i = 0; i < nr; i++) {
		unsigned src = first + i;
		uint8_t *best = summary + 64 + 2 * i;
		if (src == db || be16dec(best) > BS / 2)
			continue;
		struct da_buffer *d = &l->extra[l->used++];
		d->type = 0x5800;
		d->bytes = BS;
		int e = large_page(fs, n, src, &d->disk, &d->p);
		if (e)
			return e;
		uint8_t *p = d->p;
		if (!da_valid_data(fs, n, d->disk, p) || da_rescan(p) ||
		    be16dec(p + 50) != be16dec(best))
			return EIO;
		unsigned off = 0, live = 0;
		for (unsigned j = 64; j < BS;) {
			uint8_t *r = p + j;
			if (be16dec(r) == 0xffff) {
				j += be16dec(r + 2);
				continue;
			}
			live++;
			/* Block zero is a valid donor, but the dot entries
			 * and a staged rename destination must not move. */
			if (!off && da_movable(r, l->avoid_name))
				off = j;
			j += roundup2(12 + r[8], 8);
		}
		if (live < 2 || !off) {
			g_free(p);
			memset(d, 0, sizeof(*d));
			l->used--;
			continue;
		}
		uint8_t *r = p + off, *leaf;
		struct componentname name = {.cn_nameptr = (char *)r + 9,
					     .cn_namelen = r[8]};
		uint32_t hash = name_hash(&name);
		if ((e = large_leaf(fs, n, l, hash, &leaf, NULL)))
			return e;
		for (unsigned j = 0; j < be16dec(leaf + 56); j++) {
			uint8_t *item = leaf + 64 + 8 * j;
			if (be32dec(item) != hash ||
			    be32dec(item + 4) != src * (BS / 8) + off / 8)
				continue;
			unsigned pos;
			if ((e = da_place(empty, &name, be64dec(r), r[9 + r[8]],
					  &pos)))
				return e;
			da_unused(p, off, roundup2(12 + r[8], 8));
			if ((e = da_rescan(p)))
				return e;
			be16enc(best, be16dec(p + 50));
			be32enc(item + 4, db * (BS / 8) + pos / 8);
			return 0;
		}
		return EOPNOTSUPP;
	}
	return EOPNOTSUPP;
}
/* A new summary may cover a single data block. In that case look
 * one group back and journal both free-space pages with the relocation. */
static int large_refill(struct volume *fs, struct node *n, struct leaf_image *l,
			uint8_t *summary, unsigned db, uint8_t *empty)
{
	unsigned first = be32dec(summary + 48);
	if (!first || be32dec(summary + 52) != 1)
		return refill_group(fs, n, l, summary, db, empty);
	if (l->used + 3 > nitems(l->extra))
		return EOPNOTSUPP;
	struct da_buffer *z = &l->extra[l->used++];
	z->type = 0x6000;
	z->bytes = BS;
	int e =
	    large_page(fs, n, FREE_DB + first / DA_BESTS - 1, &z->disk, &z->p);
	if (e)
		return e;
	uint8_t *p = z->p;
	if (!valid_crc(p, BS, 4) || be32dec(p) != DIR_FREE ||
	    be64dec(p + 8) != z->disk * 8 || memcmp(p + 24, fs->uuid, 16) ||
	    be64dec(p + 40) != n->ino || be32dec(p + 48) != first - DA_BESTS ||
	    be32dec(p + 52) != DA_BESTS || be32dec(p + 56) > DA_BESTS)
		return EIO;
	return refill_group(fs, n, l, p, db, empty);
}
static int large_edit(struct volume *fs, struct node *n, struct block_image *b,
		      struct leaf_image *l, struct componentname *cn,
		      struct componentname *to, uint64_t ino, unsigned type, bool remove)
{
	unsigned pages = n->size / BS, db = 0, pos = 0;
	uint32_t hash = name_hash(cn);
	uint8_t *child = NULL;
	l->node = true;
	unsigned logical;
	int e = large_leaf(fs, n, l, hash, &child, &logical);
	if (e)
		return e;
	unsigned need = roundup2(12 + cn->cn_namelen, 8);
	if (remove) {
		unsigned hops = 0, loaded = UINT32_MAX;
		bool found = false;
	next_leaf:;
		unsigned nr = be16dec(child + 56);
		for (unsigned i = 0; i < nr; i++) {
			uint8_t *item = child + 64 + 8 * i;
			unsigned addr = be32dec(item + 4);
			if (!addr || be32dec(item) != hash)
				continue;
			db = addr / (BS / 8);
			pos = addr % (BS / 8) * 8;
			if (db >= pages || pos < 64 || pos + 16 > BS)
				return EIO;
			if (loaded != db) {
				if (b->page)
					g_free(b->page);
				b->page = NULL;
				if ((e = large_page(fs, n, db, &b->disk,
						    &b->page)))
					return e;
				if (!da_valid_data(fs, n, b->disk, b->page))
					return EIO;
				loaded = db;
			}
			uint8_t *r = b->page + pos;
			if (pos + need <= BS && be64dec(r) == ino &&
			    r[8] == cn->cn_namelen &&
			    !memcmp(r + 9, cn->cn_nameptr, r[8]) &&
			    r[9 + r[8]] == type) {
				if (be16dec(r + need - 2) != pos ||
				    be16dec(child + 58) >= nr)
					return EIO;
				found = true;
				be32enc(item + 4, 0);
				be16enc(child + 58, be16dec(child + 58) + 1);
				break;
			}
		}
		if (!found) {
			if (++hops >= MIN(be64dec(n->data + 64), DA_ROOT))
				return EIO;
			struct da_buffer *z = &l->extra[l->used - 1];
			if ((e = large_next(fs, n, z, &logical, hash)))
				return e;
			child = z->p;
			goto next_leaf;
		}
	}
	/* Search backwards so a partially filled tail is considered first.
	 * Only the selected free-space page joins the transaction. */
	unsigned group = remove ? db / DA_BESTS : (pages - 1) / DA_BESTS;
	struct da_buffer *z = &l->extra[l->used++];
	z->type = 0x6000;
	z->bytes = BS;
	for (;;) {
		if ((e = large_page(fs, n, FREE_DB + group, &z->disk, &z->p)))
			return e;
		uint8_t *p = z->p;
		unsigned first = group * DA_BESTS, nr = be32dec(p + 52);
		if (be32dec(p) != DIR_FREE || !valid_crc(p, BS, 4) ||
		    be64dec(p + 8) != z->disk * 8 ||
		    memcmp(p + 24, fs->uuid, 16) || be64dec(p + 40) != n->ino ||
		    be32dec(p + 48) != first || !nr || nr > DA_BESTS ||
		    nr > pages - first)
			return EIO;
		if (remove) {
			if (db - first >= nr)
				return EIO;
			break;
		}
		unsigned i = nr;
		while (i) {
			unsigned len = be16dec(p + 64 + 2 * (--i));
			if (len != 0xffff && len >= need) {
				db = first + i;
				goto selected;
			}
		}
		if (!group)
			return ENOSPC;
		g_free(z->p);
		z->p = NULL;
		group--;
	}
selected:;
	uint8_t *best = z->p + 64 + 2 * (db % DA_BESTS);
	if (!remove && (e = large_page(fs, n, db, &b->disk, &b->page)))
		return e;
	if (!da_valid_data(fs, n, b->disk, b->page) ||
	    be16dec(best) != be16dec(b->page + 50))
		return EIO;
	if (remove) {
		l->compact_db = db;
		da_unused(b->page, pos, need);
		if ((e = da_rescan(b->page)))
			return e;
		if (!to && be16dec(b->page + 50) == BS - 64 &&
		    (e = large_refill(fs, n, l, z->p, db, b->page)))
			return e;
		if (to) {
			hash = name_hash(to);
			if ((e = large_leaf(fs, n, l, hash, &child, NULL)))
				return e;
			if (be16dec(b->page + 50) <
			    roundup2(12 + to->cn_namelen, 8)) {
				be16enc(best, be16dec(b->page + 50));
				return large_relocate(fs, n, l, to, ino, type, child);
			}
			cn = to;
		}
	}
	if (!remove || to) {
		if ((e = da_place(b->page, cn, ino, type, &pos)))
			return e;
		if ((e = large_add(child, hash, db * (BS / 8) + pos / 8)))
			return e;
	}
	be16enc(best, be16dec(b->page + 50));
	return 0;
}
#include "reserve.inc"
