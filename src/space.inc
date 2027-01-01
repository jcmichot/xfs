/* SPDX-License-Identifier: BSD-2-Clause */
/* A V5 allocation leaf fits 505 eight-byte records in a 4 KiB block.
 * Support all on-disk leaf records; promotion of an allocation root is
 * still refused before any home metadata is changed. */
#define SPACE_MAX ((BS - 56U) / 8U)
struct interval {
	unsigned start, length;
};
struct ranges {
	unsigned count;
	struct interval *item;
};

/* A full leaf plus one temporary insertion slot uses over 4 KiB.
 * Keep this workspace off the kernel stack, including nested RMAP/BMAP
 * operations. Scoped cleanup covers all validation and staging failures. */
static void
ranges_cleanup(struct ranges *ranges)
{
	if (ranges->item)
		g_free(ranges->item);
}

/* CNTBT keys are (length,start), BNO keys are start alone. */
static void
by_length(struct ranges *r)
{
	for (unsigned i = 1; i < r->count; i++) {
		struct interval entry = r->item[i];
		unsigned j = i;
		while (j && (r->item[j - 1].length > entry.length ||
			     (r->item[j - 1].length == entry.length &&
			      r->item[j - 1].start > entry.start))) {
			r->item[j] = r->item[j - 1];
			j--;
		}
		r->item[j] = entry;
	}
}

static int
read_ranges(struct changes *c, uint8_t *agf, struct ranges *r, unsigned size)
{
	/* Validate the tail against this AG, including short final groups. */
	uint64_t blocks = be64dec(c->ag + 8);
	if (c->base >= blocks)
		return EIO;
	size = MIN((uint64_t)size, blocks - c->base);
	if (be32dec(agf + 12) != size)
		return EIO;
	r->count = be16dec(c->bno + 6);
	if (!r->count || r->count > SPACE_MAX ||
	    r->count != be16dec(c->cnt + 6))
		return EOPNOTSUPP;
	if (r->item == NULL)
		r->item = g_malloc((SPACE_MAX + 1) * sizeof(*r->item), M_WAITOK);
	unsigned end = 0, total = 0;
	for (unsigned i = 0; i < r->count; i++) {
		uint8_t *p = c->bno + 56 + 8 * i;
		unsigned start = be32dec(p), len = be32dec(p + 4);
		if (start <= end || start >= size || !len || len > size - start)
			return EIO;
		r->item[i] = (struct interval){start, len};
		end = start + len;
		total += len;
	}
	if (end != size)
		return EOPNOTSUPP;
	struct ranges sorted __attribute__((cleanup(ranges_cleanup))) = {
		.count = r->count,
		.item = g_malloc(r->count * sizeof(*r->item), M_WAITOK)
	};
	memcpy(sorted.item, r->item, r->count * sizeof(*r->item));
	by_length(&sorted);
	for (unsigned i = 0; i < r->count; i++) {
		uint8_t *p = c->cnt + 56 + 8 * i;
		if (be32dec(p) != sorted.item[i].start ||
		    be32dec(p + 4) != sorted.item[i].length)
			return EIO;
	}
	return be32dec(agf + 52) == total &&
		       be32dec(agf + 56) == sorted.item[r->count - 1].length
		   ? 0
		   : EIO;
}

static void
write_ranges(struct changes *c, uint8_t *agf, struct ranges *r)
{
	unsigned total = 0;
	for (unsigned i = 0; i < r->count; i++)
		total += r->item[i].length;
	for (unsigned pass = 0; pass < 2; pass++) {
		uint8_t *p = pass ? c->cnt : c->bno;
		if (pass)
			by_length(r);
		be16enc(p + 6, r->count);
		memset(p + 56, 0, 8 * SPACE_MAX);
		for (unsigned i = 0; i < r->count; i++) {
			be32enc(p + 56 + i * 8, r->item[i].start);
			be32enc(p + 60 + i * 8, r->item[i].length);
		}
	}
	be32enc(agf + 52, total);
	be32enc(agf + 56, r->item[r->count - 1].length);
}

static int
return_range(struct ranges *r, unsigned start, unsigned length)
{
	if (!length || length > UINT32_MAX - start || r->count > SPACE_MAX)
		return EIO;
	unsigned i = 0;
	while (i < r->count && r->item[i].start < start)
		i++;
	memmove(r->item + i + 1, r->item + i,
		(r->count - i) * sizeof(*r->item));
	r->item[i] = (struct interval){start, length};
	r->count++;
	/* Coalesce both neighbours, rejecting any overlap as corruption. */
	unsigned out = 0;
	for (i = 0; i < r->count; i++) {
		if (out) {
			struct interval *prev = r->item + out - 1;
			unsigned end = prev->start + prev->length;
			if (end > r->item[i].start)
				return EIO;
			if (end == r->item[i].start) {
				prev->length += r->item[i].length;
				continue;
			}
		}
		r->item[out++] = r->item[i];
	}
	r->count = out;
	return out > SPACE_MAX ? ENOSPC : 0;
}

/* Walk the fork backwards. Only initialized extents in this AG
 * with exact reverse mappings can be shortened or released. */
static int
trim_fork(struct volume *fs, struct changes *c, struct ranges *r, uint8_t *ip, uint64_t used)
{
	uint64_t keep = howmany(c->newsize, BS),
		 cursor = used - (c->right_disk ? 2
				  : c->bm_disk	? 1
						: 0),
		 released = 0;
	unsigned nr = be16dec(c->rmap + 6);

	for (unsigned i = be64dec(ip + 24); i > 0; i--) {
		uint8_t *ex = (c->bm ? c->bm + 72 : ip + CORE) + 16 * (i - 1);
		uint64_t key = be64dec(ex), b = be64dec(ex + 8), disk;
		if (extent_physical(fs, ex, &disk))
			return EIO;
		unsigned len = b & 0x1fffff;
		if (!len || len > cursor || (key >> 63) || (key & 511) ||
		    disk < c->base || disk - c->base >= be32dec(c->ag + 84))
			return EOPNOTSUPP;
		cursor -= len;
		unsigned start = disk - c->base;
		uint64_t logical = key >> 9;
		unsigned left = keep <= logical ? 0 : MIN(keep - logical, len);
		released += len - left;
		if (left == len)
			continue;
		unsigned j = 0;
		for (; j < nr; j++) {
			uint8_t *rec = c->rmap + 56 + 24 * j;
			if (be32dec(rec) == start && be32dec(rec + 4) == len &&
			    be64dec(rec + 8) == be64dec(ip + 152) &&
			    be64dec(rec + 16) == logical)
				break;
		}
		if (j == nr)
			return EIO;
		int e = return_range(r, start + left, len - left);
		if (e)
			return e;
		uint8_t *rec = c->rmap + 56 + 24 * j;
		if (left) {
			be32enc(rec + 4, left);
			extent_store(fs, ex, disk, left);
		} else {
			memmove(rec, rec + 24, 24 * (nr - j - 1));
			memset(c->rmap + 56 + 24 * (--nr), 0, 24);
			memset(ex, 0, 16);
			be64enc(ip + 24, i - 1);
		}
	}
	if (cursor)
		return EIO;
	be16enc(c->rmap + 6, nr);
	be64enc(ip + 56, c->newsize);
	be64enc(ip + 64, used - released);
	be64enc(c->ag + 144, be64dec(c->ag + 144) + released);
	return 0;
}
