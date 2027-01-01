/* SPDX-License-Identifier: BSD-2-Clause
 * Check the actual tail range. The longest interval can be an interior
 * hole and tells us nothing about the space for simultaneous splits. */
static int reservation_group(struct volume *fs, struct changes *c, uint8_t *hdr,
			     unsigned add, bool *usable)
{
	*usable = false;
	if (!agf_roots(c, hdr, be32dec(hdr + 12)) ||
	    be32dec(hdr + 28) != 1 ||
	    be32dec(hdr + 32) != 1 || be32dec(hdr + 36) != 1)
		return 0;
	uint8_t *bno = NULL, *rm = NULL;
	int e = read_block(fs, c->base + bno_root_block(c), &bno);
	if (e)
		return e;
	e = read_block(fs, c->base + rmap_root_block(c), &rm);
	if (e)
		goto out;
	if (!leaf_ok(fs, bno, c->base + bno_root_block(c), 0x41423342) ||
	    !leaf_ok(fs, rm, c->base + rmap_root_block(c), 0x524d4233)) {
		e = EIO;
		goto out;
	}
	unsigned nr = be16dec(bno + 6), owners = be16dec(rm + 6);
	if (!nr || nr > SPACE_MAX || !owners || owners >= RMAP_MAX)
		goto out;
	uint8_t *tail = bno + 56 + 8 * (nr - 1);
	unsigned start = be32dec(tail), len = be32dec(tail + 4);
	unsigned extra = c->leaf_count == BM_LIMIT ? 2 : 0;
	unsigned size = be32dec(hdr + 12);
	*usable = start < size && len == size - start &&
		  len > add + extra && owners + 1 + extra <= RMAP_MAX;
out:
	if (rm)
		g_free(rm);
	g_free(bno);
	return e;
}
