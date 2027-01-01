/* SPDX-License-Identifier: BSD-2-Clause
 * Reserve space before changing a directory entry. A failed operation
 * can leave a valid split or an empty data page, never half a name.
 * The caller holds inode_lock and the destination vnode lock. */
#define DA_RESERVE_CAP 20
struct da_reservation {
	struct changes change;
	struct da_buffer page[DA_RESERVE_CAP];
};
static struct da_buffer *reserve_page(struct da_reservation *r, uint64_t disk,
				      unsigned type)
{
	struct da_buffer *z = &r->page[r->change.reserved++];
	z->disk = disk;
	z->type = type;
	z->bytes = BS;
	z->p = g_malloc(BS, M_WAITOK | M_ZERO);
	return z;
}
static void reserve_copy(struct da_reservation *r, struct da_buffer *old)
{
	struct da_buffer *z = reserve_page(r, old->disk, old->type);
	memcpy(z->p, old->p, BS);
}
static int reserve_finish(struct volume *fs, struct node *n,
			  struct da_reservation *r, uint8_t *ip, int e)
{
	struct changes *c = &r->change;
	if (!e) {
		if (fs->replay) {
			/* The timestamp is inside sector zero, beyond its cycle
			 * word. */
			unsigned header =
			    be32dec(fs->replay + 12) > 32768 ? 1024 : 512;
			uint64_t stamp = le64dec(fs->replay + header + 160);
			be64enc(ip + 40, stamp);
			be64enc(ip + 48, stamp);
		}
		e = layout_commit(fs, c, ip);
		if (e && e != ENOSPC)
			fs->failed = true;
	}
	if (!e) {
		n->count = be64dec(ip + 24);
		n->size = be64dec(ip + 56);
		memcpy(n->data, ip, 512);
		fs->freeblocks = be64dec(c->ag + 144);
	}
	for (unsigned i = 0; i < c->reserved; i++) {
		struct da_buffer *z = &r->page[i];
		if (e)
			g_free(z->p);
		else {
			uint64_t b = z->disk;
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(b ^ (b >> 9)) % META_LINES], b,
			    BS, z->p));
		}
	}
	release_changes(fs, *c, e);
	g_free(r);
	return e;
}
static int reserve_start(struct volume *fs, struct node *n, unsigned db,
			 unsigned add, struct da_reservation **out,
			 uint8_t **ip, uint64_t *disk)
{
	struct da_reservation *r = g_malloc(sizeof(*r), M_WAITOK | M_ZERO);
	r->change.reserve = r->page;
	r->change.hole = true;
	r->change.logical = db;
	*out = r;
	return layout_prepare(fs, n, &r->change, add, ip, disk);
}
#include "summary.inc"
#include "checkhome.inc"
static int reserve_data(struct volume *fs, struct node *n, unsigned need)
{
	unsigned pages = n->size / BS;
	if (!pages || pages >= DA_ROOT)
		return EFBIG;
	struct da_buffer last = {0};
	int e = 0;
	for (unsigned g = (pages - 1) / DA_BESTS + 1; g > 0;) {
		unsigned group = --g;
		uint64_t disk;
		uint8_t *p;
		if ((e = large_page(fs, n, FREE_DB + group, &disk, &p)))
			goto done;
		unsigned existing = pages - group * DA_BESTS;
		bool applied = fs->replay_summary && existing < DA_BESTS &&
			       undo_summary_append(fs, p, existing);
		unsigned nr = be32dec(p + 52);
		if (!last.p)
			last = (struct da_buffer){p, disk, 0x6000, BS};
		if (be32dec(p) != DIR_FREE ||
		    (!applied && !valid_crc(p, BS, 4)) ||
		    be64dec(p + 8) != disk * 8 ||
		    memcmp(p + 24, fs->uuid, 16) || be64dec(p + 40) != n->ino ||
		    be32dec(p + 48) != group * DA_BESTS || !nr ||
		    nr > DA_BESTS || nr > pages - group * DA_BESTS ||
		    be32dec(p + 56) > nr) {
			if (p != last.p)
				g_free(p);
			e = EIO;
			goto done;
		}
		bool fit = false;
		for (unsigned j = 0; j < nr; j++) {
			unsigned len = be16dec(p + 64 + 2 * j);
			if (len != 0xffff && len >= need) {
				fit = true;
				break;
			}
		}
		if (p != last.p)
			g_free(p);
		if (fit)
			goto done;
	}
	unsigned nr = be32dec(last.p + 52);
	if (nr + be32dec(last.p + 48) != pages) {
		e = EOPNOTSUPP;
		goto done;
	}
	if (nr == DA_BESTS) {
		e = reserve_summary(fs, n, pages);
		if (e && e != EEXIST)
			goto done;
		g_free(last.p);
		last.p = NULL;
		e = large_page(fs, n, FREE_DB + pages / DA_BESTS, &last.disk,
			       &last.p);
		if (e)
			goto done;
		uint8_t *q = last.p;
		bool applied = undo_summary_append(fs, q, 0);
		if (be32dec(q) != DIR_FREE ||
		    (!applied && !valid_crc(q, BS, 4)) ||
		    be64dec(q + 8) != last.disk * 8 ||
		    memcmp(q + 24, fs->uuid, 16) || be64dec(q + 40) != n->ino ||
		    be32dec(q + 48) != pages || be32dec(q + 52) ||
		    be32dec(q + 56)) {
			e = EIO;
			goto done;
		}
		nr = 0;
	}
	struct da_reservation *r;
	uint8_t *ip = NULL;
	uint64_t disk;
	e = reserve_start(fs, n, pages, 1, &r, &ip, &disk);
	if (!e) {
		uint8_t *p = reserve_page(r, disk, 0x5800)->p;
		be32enc(p, 0x58444433);
		be64enc(p + 8, disk * 8);
		memcpy(p + 24, fs->uuid, 16);
		be64enc(p + 40, n->ino);
		da_unused(p, 64, BS - 64);
		e = da_rescan(p);
		be32enc(last.p + 52, nr + 1);
		be32enc(last.p + 56, be32dec(last.p + 56) + 1);
		be16enc(last.p + 64 + nr * 2, BS - 64);
		reserve_copy(r, &last);
		be64enc(ip + 56, n->size + BS);
	}
	e = reserve_finish(fs, n, r, ip, e);
done:
	if (last.p)
		g_free(last.p);
	return e;
}

/* Find a free logical index interval without assuming contiguous disk
 * placement. All DA links use logical filesystem blocks. */
static int index_hole(struct volume *fs, struct node *n, unsigned add,
		      unsigned *db)
{
	for (unsigned i = DA_ROOT + 1; i <= FREE_DB - add;) {
		uint64_t disk;
		unsigned run;
		int e = map_run(fs, n, i, &disk, &run);
		if (e)
			return e;
		if (!disk) {
			if (add == 1) {
				*db = i;
				return 0;
			}
			if ((e = map_block(fs, n, i + 1, &disk)))
				return e;
			if (!disk) {
				*db = i;
				return 0;
			}
			i++;
			continue;
		}
		if (!run || run > FREE_DB - i)
			return EIO;
		i += run;
	}
	return ENOSPC;
}
static void half_page(uint8_t *p, unsigned level, unsigned count)
{
	be16enc(p + 56, count);
	if (level)
		return;
	unsigned stale = 0;
	for (unsigned i = 0; i < count; i++)
		stale += !be32dec(p + 68 + 8 * i);
	be16enc(p + 58, stale);
}
static int reserve_split(struct volume *fs, struct node *n,
			 struct da_route *path, unsigned level)
{
	bool root = level == path->top;
	if (root && level == 8)
		return EFBIG;
	unsigned db, add = root ? 2 : 1;
	int e = index_hole(fs, n, add, &db);
	if (e)
		return e;
	uint8_t *ip = NULL;
	struct da_reservation *r;
	uint64_t disk;
	e = reserve_start(fs, n, db, add, &r, &ip, &disk);
	if (e)
		return reserve_finish(fs, n, r, ip, e);
	struct da_buffer *old = &path->node[level];
	unsigned type = old->type;
	unsigned leftdb = root ? db : path->db[level], rightdb = db + add - 1;
	uint8_t *left = reserve_page(r, root ? disk : old->disk, type)->p;
	uint8_t *right = reserve_page(r, disk + add - 1, type)->p;
	memcpy(left, old->p, BS);
	memcpy(right, left, 64);
	unsigned half = MAX_CHILD / 2;
#ifdef XFS_TEST_DEPTH
	if (level && be16dec(left + 56) < MAX_CHILD) {
		unsigned actual = be16dec(left + 56);
		if (actual < 4 || actual % 2)
			return reserve_finish(fs, n, r, ip, EOPNOTSUPP);
		half = actual / 2;
	}
#endif
	memcpy(right + 64, left + 64 + 8 * half, 8 * half);
	memset(left + 64 + 8 * half, 0, 8 * half);
	half_page(left, level, half);
	half_page(right, level, half);
	be64enc(right + 16, (disk + add - 1) * 8);
	be32enc(right + 4, leftdb);
	unsigned next = be32dec(left);
	be32enc(left, rightdb);
	uint32_t low = be32dec(left + 56 + 8 * half),
		 high = be32dec(right + 56 + 8 * half);
	if (root) {
		if (next || be32dec(left + 4))
			return reserve_finish(fs, n, r, ip, EIO);
		be64enc(left + 16, disk * 8);
		uint8_t *top = reserve_page(r, old->disk, 0x7800)->p;
		memcpy(top, old->p, 64);
		be16enc(top + 56, 2);
		be16enc(top + 58, level + 1);
		be32enc(top + 64, low);
		be32enc(top + 68, leftdb);
		be32enc(top + 72, high);
		be32enc(top + 76, rightdb);
	} else {
		struct da_buffer *up = &path->node[level + 1];
		unsigned slot = path->slot[level + 1],
			 count = be16dec(up->p + 56);
		if (count >= MAX_CHILD || slot >= count)
			return reserve_finish(fs, n, r, ip, EIO);
		uint8_t *p = reserve_page(r, up->disk, up->type)->p;
		memcpy(p, up->p, BS);
		uint8_t *at = p + 64 + 8 * slot;
		memmove(at + 16, at + 8, 8 * (count - slot - 1));
		be32enc(at, low);
		be32enc(at + 8, high);
		be32enc(at + 12, rightdb);
		be16enc(p + 56, count + 1);
		if (next) {
			if (next <= DA_ROOT || next >= FREE_DB)
				return reserve_finish(fs, n, r, ip, EIO);
			uint8_t *q;
			uint64_t peer;
			if ((e = large_page(fs, n, next, &peer, &q)))
				return reserve_finish(fs, n, r, ip, e);
			if (!valid_crc(q, BS, 12) || be32dec(q + 4) != leftdb ||
			    be64dec(q + 16) != peer * 8 ||
			    be16dec(q + 8) != be16dec(left + 8) ||
			    memcmp(q + 32, fs->uuid, 16) ||
			    be64dec(q + 48) != n->ino ||
			    (level && be16dec(q + 58) != level))
				e = EIO;
			else {
				be32enc(q + 4, rightdb);
				memcpy(reserve_page(r, peer, type)->p, q, BS);
			}
			g_free(q);
		}
	}
	return reserve_finish(fs, n, r, ip, e);
}

/* Split the highest saturated ancestor first. Each commit preserves
 * every name and separator, so the next descent can start at the root. */
static int large_prepare(struct volume *fs, struct node *n,
			 struct componentname *cn, bool space)
{
	if (!large_dir(n))
		return 0;
	/* Linux can reserve an attribute fork even when it contains no
	 * attribute extents. The directory BMAP editor already respects the
	 * actual fork boundary. Reject populated attribute forks only. */
	if (fs->failed || !empty_attribute_fork(n->data) ||
	    be64dec(n->data + 120) != 24)
		return EOPNOTSUPP;
	for (unsigned attempt = 0; attempt < 12; attempt++) {
		uint8_t *p;
		uint64_t disk;
		int e = large_page(fs, n, DA_ROOT, &disk, &p);
		if (e)
			return e;
		struct da_route path = {0};
		if (!valid_crc(p, BS, 12) || be64dec(p + 16) != disk * 8 ||
		    memcmp(p + 32, fs->uuid, 16) || be64dec(p + 48) != n->ino)
			e = EIO;
		else
			e = route_find(fs, n, p, disk, name_hash(cn), &path);
		bool full = !e && be16dec(path.node[0].p + 56) == MAX_CHILD &&
			    be16dec(path.node[0].p + 58) <= 1;
		if (full) {
			unsigned k = 0;
			while (k < path.top &&
			       be16dec(path.node[k + 1].p + 56) == MAX_CHILD)
				k++;
#ifdef XFS_TEST_DEPTH
			/* Force a third level on a small fixture without
			 * changing disk geometry. */
			if (path.top == 2 && be16dec(p + 56) <= 4)
				k = be16dec(p + 56) == 4 ? 2 : 1;
#endif
			e = reserve_split(fs, n, &path, k);
		}
		route_drop(&path);
		g_free(p);
		if (e)
			return e;
		if (!full)
			return space ? reserve_data(
					   fs, n,
					   roundup2(12 + cn->cn_namelen, 8))
				     : 0;
	}
	return ENOSPC;
}
#include "reclaimdir.inc"
#include "dirjoin.inc"
