/* SPDX-License-Identifier: BSD-2-Clause */
/* Grow the selected AG inode trees by one complete, aligned chunk. The current
 * transaction logs the occupied prefixes. At capacity, split both
 * trees together before appending the new inode record. */
#define MAX_CHUNKS ((BS - 56) / 16)
#include "inodepair.inc"
static int grow_chunk(struct volume *fs, struct changes *c, uint8_t *sb,
		      uint8_t *t, uint8_t *ft, struct inode_pair *pair,
		      uint8_t **pages, uint64_t *blocks)
{
	unsigned n = be16dec(t + 6);
	if (be32dec(sb + 180) != 8 || be64dec(sb + 144) < 8)
		return ENOSPC;
	uint8_t *agi = pair->header + 1024;
	c->ag = g_malloc(BS, M_WAITOK);
	memcpy(c->ag, sb, BS);
	c->base = pair->base;
	if (c->base) {
		c->other = g_malloc(BS, M_WAITOK);
		memcpy(c->other, pair->header, BS);
	}
	uint8_t *a = (c->base ? c->other : c->ag) + 512;
	if (!valid_crc(a, 512, 216) || be32dec(a) != 0x58414746 ||
	    be32dec(a + 8) != pair->agno || be32dec(a + 12) != pair->length ||
	    memcmp(a + 64, fs->uuid, 16) || !agf_roots(c, a, pair->length) ||
	    be32dec(a + 28) != 1 || be32dec(a + 32) != 1 || !be32dec(a + 36))
		return EOPNOTSUPP;
	int e;
	if ((e = read_block(fs, pair->base + bno_root_block(c), &c->bno)) ||
	    (e = read_block(fs, pair->base + cnt_root_block(c), &c->cnt)) ||
	    (e = read_block(fs, pair->base + rmap_root_block(c), &c->rmap)))
		return e;
	if (!leaf_ok(fs, c->bno, pair->base + bno_root_block(c), 0x41423342) ||
	    !leaf_ok(fs, c->cnt, pair->base + cnt_root_block(c), 0x41423343))
		return EIO;
	if ((e = rm_stage(fs, c, a)))
		return e;
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	if ((e = read_ranges(c, a, &ranges, pair->length)))
		return e;
	struct interval *tail = ranges.item + ranges.count - 1;
	unsigned first = roundup2(tail->start, 8);
	if (first > UINT32_MAX / 8 - 8 || first < 16 ||
	    first + 8 >= pair->length ||
	    (n && first * 8 <= be32dec(t + 56 + (n - 1) * 16)))
		return ENOSPC;
	unsigned nr = be16dec(c->rmap + 6);
	if (!nr || nr > c->rm_capacity)
		return EOPNOTSUPP;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *r = c->rmap + 56 + i * 24;
		if (be32dec(r) >= tail->start || !be32dec(r + 4) ||
		    be32dec(r + 4) > tail->start - be32dec(r))
			return EIO;
	}
	uint8_t *last = c->rmap + 56 + (nr - 1) * 24;
	if (be32dec(last) + be32dec(last + 4) == first &&
	    be64dec(last + 8) == (uint64_t)-7) {
		be32enc(last + 4, be32dec(last + 4) + 8);
	} else {
		if (nr == c->rm_capacity)
			return ENOSPC;
		last += 24;
		be32enc(last, first);
		be32enc(last + 4, 8);
		be64enc(last + 8, (uint64_t)-7);
		be64enc(last + 16, 0);
		be16enc(c->rmap + 6, nr + 1);
	}
	if (first != tail->start) {
		if (ranges.count == SPACE_MAX)
			return ENOSPC;
		tail->length = first - tail->start;
		tail = &ranges.item[ranges.count++];
	}
	tail->start = first + 8;
	tail->length = pair->length - tail->start;
	write_ranges(c, a, &ranges);
	/* The new pages remain unreachable until COMMIT. Initialize all slots
	 * first. finish_transaction flushes them before the log write. */
	for (unsigned j = 0; j < 8; j++) {
		uint8_t *page = g_malloc(BS, M_WAITOK);
		memset(page, 0, BS);
		for (unsigned k = 0; k < 8; k++) {
			uint8_t *ip = page + 512 * k;
			be16enc(ip, 0x494e);
			ip[4] = 3;
			be32enc(ip + 92, arc4random());
			be32enc(ip + 96, UINT32_MAX);
			be64enc(ip + 152, pair->ino_base + (first + j) * 8 + k);
			memcpy(ip + 160, fs->uuid, 16);
			seal_block(ip, 512, 100);
		}
		e = g_write_data(fs->cp, (pair->base + first + j) * BS, page,
				 BS);
		g_free(page);
		if (e) {
			fs->failed = true;
			return e;
		}
	}
	if (n == MAX_CHUNKS) {
		if ((e = inode_split(fs, pair, c, pages, blocks)))
			return e;
		n = be16dec(t + 6);
	}
	uint8_t *rec = t + 56 + n * 16;
	be32enc(rec, first * 8);
	be16enc(rec + 4, 0);
	rec[6] = rec[7] = 64;
	be64enc(rec + 8, UINT64_MAX);
	unsigned free_records = be16dec(ft + 6);
	if (free_records >= MAX_CHUNKS)
		return ENOSPC;
	memcpy(ft + 56 + free_records * 16, rec, 16);
	be16enc(t + 6, n + 1);
	be16enc(ft + 6, free_records + 1);
	be32enc(agi + 16, be32dec(agi + 16) + 64);
	be32enc(agi + 28, be32dec(agi + 28) + 64);
	be32enc(agi + 32, first * 8);
	be64enc(sb + 128, be64dec(sb + 128) + 64);
	be64enc(sb + 136, be64dec(sb + 136) + 64);
	be64enc(sb + 144, be64dec(sb + 144) - 8);
	return 0;
}
