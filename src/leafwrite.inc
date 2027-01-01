/* SPDX-License-Identifier: BSD-2-Clause */
/* Leaf1 with up to 128 XDD3 data pages. Compact the data and rebuild
 * the sorted array in the separate directory address space. */

struct leaf_image {
	struct da_buffer extra[10];
	unsigned used, compact_db;
	bool node;
	/* Only a same-parent rename can temporarily leave its source page
	 * empty: the new name is inserted into that private image. */
	bool defer_leaf1_refill;
	/* The donor refill must not move an existing rename destination. */
	struct componentname *avoid_name;
	uint8_t *page;
	uint64_t disk;
	unsigned count, db, pages;
};

static int leaf_add(struct block_image *b, struct leaf_image *leaf,
		    uint64_t ino, const uint8_t *name, unsigned len,
		    unsigned type)
{
	unsigned step = roundup2(12 + len, 8);
	if (!ino || !len || len > 255 || !type || type > 8)
		return EIO;
	if (b->pos + step > BS ||
	    64 + 8 * (leaf->count + 1) > BS - 4 - 2 * leaf->pages)
		return ENOSPC;
	uint8_t *r = b->page + b->pos;
	be64enc(r, ino);
	r[8] = len;
	memcpy(r + 9, name, len);
	r[9 + len] = type;
	be16enc(r + step - 2, b->pos);
	uint32_t hash = 0;
	for (unsigned i = 0; i < len; i++)
		hash = ((hash << 7) | (hash >> 25)) ^ name[i];
	unsigned j = leaf->count;
	uint8_t *entries = leaf->page + 64;
	while (j && be32dec(entries + 8 * (j - 1)) > hash) {
		memcpy(entries + 8 * j, entries + 8 * (j - 1), 8);
		j--;
	}
	be32enc(entries + 8 * j, hash);
	be32enc(entries + 8 * j + 4, (leaf->db * BS + b->pos) / 8);
	b->pos += step;
	leaf->count++;
	return 0;
}

#include "nodewrite.inc"
#include "large.inc"
#include "leafreclaim.inc"
/* A directory with holes no longer meets the dense editor's layout
 * invariant, even after its BMAP has collapsed into the inline fork. */
static bool sparse_node_dir(struct node *n, const uint8_t *root)
{
	return large_dir(n) || be16dec(root + 58) != 1 ||
	    be64dec(n->data + 64) != n->size / BS + be16dec(root + 56) +
		2 + (n->data[5] == BTREE);
}

static int leaf_edit(struct volume *fs, struct node *parent, uint8_t *dir,
		     struct block_image *b, struct leaf_image *leaf,
		     struct changes *c, struct componentname *cn, uint64_t ino,
		     unsigned type, bool deleting)
{
	bool converting = parent->count == 1;
	uint8_t *old = NULL;
	unsigned pages = parent->size / BS, db = 0;
	int e = EIO;
	if (!pages || (pages > (BS - 64) / 2 - 1 && !large_dir(parent)) ||
	    (converting && pages != 1))
		return EOPNOTSUPP;
	if (converting) {
		if (map_block(fs, parent, 0, &b->disk) || !b->disk ||
		    owner_check(fs, b->disk, 1, parent->ino, 0))
			return EIO;
		if ((e = read_block(fs, b->disk, &old)))
			return e;
		e = EIO;
		if (be32dec(old) != 0x58444233 ||
		    be64dec(old + 8) != b->disk * 8 ||
		    be64dec(old + 40) != parent->ino ||
		    memcmp(old + 24, fs->uuid, 16) || !valid_crc(old, BS, 4))
			goto out;
	}
	unsigned end = BS, expected;
	if (converting) {
		unsigned nr = be32dec(old + BS - 8),
			 stale = be32dec(old + BS - 4);
		if (nr > (BS - 72) / 8 || stale > nr)
			goto out;
		end -= 8 + nr * 8;
		expected = nr - stale;
		uint8_t *updated;
		c->directory_page = true;
		c->shrink = false;
		c->hole = true;
		c->logical = DA_ROOT;
		if ((e = layout_prepare(fs, parent, c, 1, &updated,
					&leaf->disk)))
			goto out;
		memcpy(dir + CORE, updated + CORE, 32);
		be64enc(dir + 24, 2);
		be64enc(dir + 64, 2);
		leaf->page = g_malloc(BS, M_WAITOK);
	} else {
		if (map_block(fs, parent, DA_ROOT, &leaf->disk) ||
		    !leaf->disk ||
		    owner_check(fs, leaf->disk, 1, parent->ino, DA_ROOT))
			return EOPNOTSUPP;
		if ((e = read_block(fs, leaf->disk, &leaf->page)))
			return e;
		uint8_t *p = leaf->page;
		unsigned nr = be16dec(p + 56), stale = be16dec(p + 58);
		if (be16dec(p + 8) == DA_NODE) {

			if (!valid_crc(p, BS, 12) ||
			    be64dec(p + 16) != leaf->disk * 8 ||
			    memcmp(p + 32, fs->uuid, 16) ||
			    be64dec(p + 48) != parent->ino)
				return EIO;
			/* Deletion must keep every mapped data page nonempty,
			 * including after a BMAP collapses to a dense inline
			 * extent fork. The dense editor cannot reclaim a
			 * singleton in its namespace transaction. */
			if (deleting || sparse_node_dir(parent, p))
				return large_edit(fs, parent, b, leaf, cn,
				    NULL, ino, type, deleting);
			return da_insert(fs, parent, dir, c, b, leaf, cn, ino,
					 type);
		}
		if (large_dir(parent) || parent->data[5] != EXTENTS ||
		    be64dec(dir + 64) != pages + 1 ||
		    be16dec(p + 8) != DA_LEAF1 || !valid_crc(p, BS, 12) ||
		    be64dec(p + 16) != leaf->disk * 8 ||
		    memcmp(p + 32, fs->uuid, 16) ||
		    be64dec(p + 48) != parent->ino ||
		    be32dec(p + BS - 4) != pages || stale > nr ||
		    64 + 8 * nr > BS - 4 - 2 * pages)
			return EIO;
		uint8_t *best = p + BS - 4 - 2 * pages;
		/* Select a page with space. For unlink, resolve hash collisions
		 * against the actual inode and name before selecting a page. */
		if (!deleting) {
			unsigned need = roundup2(12 + cn->cn_namelen, 8);
			while (db < pages && be16dec(best + 2 * db) < need)
				db++;
		} else {
			unsigned j;
			for (j = 0; j < nr; j++) {
				uint8_t *entry = p + 64 + 8 * j;
				unsigned addr = be32dec(entry + 4);
				if (!addr || be32dec(entry) != name_hash(cn))
					continue;
				db = addr / (BS / 8);
				unsigned pos = addr % (BS / 8) * 8;
				if (db >= pages || pos < 64 ||
				    pos + 12 + cn->cn_namelen > BS)
					continue;
				uint64_t disk;
				if (map_block(fs, parent, db, &disk) || !disk)
					return EIO;
				uint8_t *data;
				if ((e = read_block(fs, disk, &data)))
					return e;
				bool match =
				    be64dec(data + pos) == ino &&
				    data[pos + 8] == cn->cn_namelen &&
				    !memcmp(data + pos + 9, cn->cn_nameptr,
					    cn->cn_namelen);
				g_free(data);
				if (match)
					break;
			}
			if (j == nr)
				return EIO;
		}
		/* Keep pointers to other pages stable, dropping stale entries.
		 */
		expected = 0;
		for (unsigned j = 0; j < nr; j++) {
			uint8_t *entry = p + 64 + 8 * j;
			unsigned addr = be32dec(entry + 4);
			if (!addr)
				continue;
			if (addr / (BS / 8) >= pages || addr % (BS / 8) < 8)
				return EIO;
			if (addr / (BS / 8) == db)
				expected++;
			else {
				memmove(p + 64 + 8 * leaf->count, entry, 8);
				leaf->count++;
			}
		}
		if (expected + leaf->count != nr - stale)
			return EIO;
		if (db == pages) {
			/* The inode allocator may already own the transaction's
			 * trees. */
			if (c->ag || pages >= 128 ||
			    64 + 8 * (leaf->count + 1) >
				BS - 4 - 2 * (pages + 1))
				return ENOSPC;
			c->directory_page = true;
			c->shrink = false;
			c->hole = true;
			c->logical = db;
			uint8_t *updated;
			if ((e = layout_prepare(fs, parent, c, 1, &updated,
						&b->disk)))
				return e;
			unsigned count = be64dec(updated + 24);
			memcpy(dir + CORE, updated + CORE, 16 * count);
			be64enc(dir + 24, count);
			be64enc(dir + 64, pages + 2);
			be64enc(dir + 56, (pages + 1) * BS);
			memmove(best - 2, best, 2 * pages);
			pages++;
			end = 64;
		} else {
			if (map_block(fs, parent, db, &b->disk) || !b->disk ||
			    owner_check(fs, b->disk, 1, parent->ino, db))
				return EIO;
			if ((e = read_block(fs, b->disk, &old)))
				return e;
			e = EIO;
			if (be32dec(old) != 0x58444433 ||
			    be64dec(old + 8) != b->disk * 8 ||
			    be64dec(old + 40) != parent->ino ||
			    memcmp(old + 24, fs->uuid, 16) ||
			    !valid_crc(old, BS, 4))
				goto out;
		}
	}
	leaf->pages = pages;
	leaf->db = db;
	uint8_t *p = leaf->page;
	if (converting)
		memset(p, 0, BS);
	memset(p + 64 + 8 * leaf->count, 0,
	       BS - 4 - 2 * pages - 64 - 8 * leaf->count);
	be16enc(p + 58, 0);
	be16enc(p + 8, DA_LEAF1);
	be64enc(p + 16, leaf->disk * 8);
	memcpy(p + 32, fs->uuid, 16);
	be64enc(p + 48, parent->ino);
	b->page = g_malloc(BS, M_WAITOK);
	memset(b->page, 0, BS);
	be32enc(b->page, 0x58444433);
	be64enc(b->page + 8, b->disk * 8);
	memcpy(b->page + 24, fs->uuid, 16);
	be64enc(b->page + 40, parent->ino);
	b->pos = 64;
	bool found = false;
	unsigned live = 0;
	for (unsigned pos = 64; pos < end;) {
		e = EIO;
		uint8_t *r = old + pos;
		bool unused = be16dec(r) == 0xffff;
		if (!unused && end - pos < 16)
			goto out;
		unsigned step =
		    unused ? be16dec(r + 2) : roundup2(12 + r[8], 8);
		if (step < 8 || step % 8 || step > end - pos ||
		    be16dec(r + step - 2) != pos)
			goto out;
		if (!unused) {
			live++;
			if (r[8] == cn->cn_namelen &&
			    !memcmp(r + 9, cn->cn_nameptr, r[8])) {
				if (!deleting || found || be64dec(r) != ino ||
				    r[9 + r[8]] != (type))
					goto out;
				found = true;
			} else if ((e = leaf_add(b, leaf, be64dec(r), r + 9,
						 r[8], r[9 + r[8]])))
				goto out;
		}
		pos += step;
	}
	e = EIO;
	if (found != deleting || live != expected)
		goto out;
	if (!deleting &&
	    (e = leaf_add(b, leaf, ino, (const uint8_t *)cn->cn_nameptr,
			  cn->cn_namelen, type)))
		goto out;
	unsigned left = BS - b->pos;
	if (left) {
		be16enc(b->page + 48, b->pos);
		be16enc(b->page + 50, left);
		be16enc(b->page + b->pos, 0xffff);
		be16enc(b->page + b->pos + 2, left);
		be16enc(b->page + BS - 2, b->pos);
	}
	be16enc(p + 56, leaf->count);
	be16enc(p + BS - 4 - 2 * (pages - db), left);
	be32enc(p + BS - 4, pages);
	e = 0;
	if (deleting && db && left == BS - 64 && !leaf->defer_leaf1_refill)
		e = leaf1_refill(fs, parent, b, leaf);
	if (!deleting && !c->ag && leaf->count >= 460)
		e = da_promote(fs, parent, dir, c, leaf);
out:
	if (old)
		g_free(old);
	return e;
}
