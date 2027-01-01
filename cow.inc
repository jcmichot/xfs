/* SPDX-License-Identifier: BSD-2-Clause
 * Detach one extent with any number of shared intervals.
 * The caller owns the volume lock and works on private metadata.
 */
static int
cow_remap(struct volume *fs, struct changes *c, uint8_t *agf, uint8_t *ip,
	  uint8_t *match, unsigned old, unsigned len, unsigned replacement,
	  struct ranges *ranges)
{
	if (!match || c->pair || be32dec(agf + 92) != 1 ||
	    be32dec(agf + 88) != 6)
		return EOPNOTSUPP;
	c->ref_disk = c->base + 6;
	int e = read_block(fs, c->ref_disk, &c->ref);
	if (e)
		return e;
	uint8_t *p = c->ref;
	unsigned nr = be16dec(p + 6);
	if (!leaf_ok(fs, p, c->ref_disk, 0x52334643) || nr > (BS - 56) / 12)
		return EIO;
	/* Count surviving mappings per block. The detach path limits the
	 * request to 256 blocks and one RMAP leaf holds at most 168 owners. */
	uint8_t refs[256] = {0};
	unsigned mappings = be16dec(c->rmap + 6);
	if (!len || len > sizeof(refs) || mappings > (BS - 56) / 24)
		return EIO;
	for (unsigned i = 0; i < mappings; i++) {
		uint8_t *r = c->rmap + 56 + 24 * i;
		unsigned start = be32dec(r), end = start + be32dec(r + 4);
		if (r == match || start >= old + len || end <= old)
			continue;
		if (be64dec(r + 8) >> 63 || be64dec(r + 16) >> 61)
			return EOPNOTSUPP;
		for (unsigned b = MAX(old, start); b < MIN(old + len, end); b++)
			refs[b - old]++;
	}
	/* Check every refcount record against the independent owner map.
	 * Compact in place. Counts of one are implicit on disk. */
	unsigned out = 0, prev = 0, covered = 0;
	for (unsigned i = 0; i < nr; i++) {
		uint8_t *r = p + 56 + 12 * i;
		unsigned start = be32dec(r), size = be32dec(r + 4);
		unsigned count = be32dec(r + 8);
		if (start >> 31)
			return EOPNOTSUPP;
		if (start < prev || !size || start >= fs->agsize ||
		    size > fs->agsize - start || count < 2)
			return EIO;
		prev = start + size;
		if (start < old + len && prev > old) {
			if (start < old || prev > old + len)
				return EOPNOTSUPP;
			for (unsigned b = start; b < prev; b++)
				if (refs[b - old] + 1U != count)
					return EIO;
			covered += size;
			if (--count == 1)
				continue;
		}
		uint8_t *dst = p + 56 + 12 * out;
		if (out && be32dec(dst - 4) == count &&
		    be32dec(dst - 12) + be32dec(dst - 8) == start) {
			be32enc(dst - 8, be32dec(dst - 8) + size);
			continue;
		}
		be32enc(dst, start);
		be32enc(dst + 4, size);
		be32enc(dst + 8, count);
		out++;
	}
	memset(p + 56 + out * 12, 0, (nr - out) * 12);
	be16enc(p + 6, out);
	unsigned released = 0;
	for (unsigned i = 0; i < len;) {
		if (refs[i]) {
			i++;
			continue;
		}
		unsigned first = i++;
		while (i < len && !refs[i])
			i++;
		if ((e = return_range(ranges, old + first, i - first)))
			return e;
		released += i - first;
	}
	if (released + covered != len)
		return EIO;
	if (!covered)
		return EALREADY;
	be64enc(c->ag + 144, be64dec(c->ag + 144) + released);
	/* The new physical extent comes from the free tail. */
	uint8_t *last = c->rmap + 56 + 24 * (mappings - 1);
	memmove(match, match + 24, last - match);
	be32enc(last, replacement);
	be32enc(last + 4, len);
	be64enc(last + 8, be64dec(ip + 152));
	uint8_t *record = ip + CORE + c->cow_index * 16;
	be64enc(last + 16, be64dec(record) >> 9);
	be64enc(record + 8, ((c->base + replacement) << 21) | len);
	if (be64dec(ip + 24) == 1)
		be64enc(ip + 120, be64dec(ip + 120) & ~2ULL);
	return 0;
}
