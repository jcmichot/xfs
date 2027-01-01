/* SPDX-License-Identifier: BSD-2-Clause
 * Descend paired selected AG trees iteratively. Only the leaf and its immediate
 * parent can change during an ordinary chunk transaction. */
#define IB_FAN ((BS - 56) / 8)
static unsigned ib_bytes(const uint8_t *p)
{
	unsigned n = be16dec(p + 6);
	return roundup2(be16dec(p + 4) ? IB_PTR + 4 * n : 56 + 16 * n, 128);
}

static int inode_descend(struct volume *fs, struct inode_pair *pair,
			 uint8_t **pages, uint64_t *blocks, uint64_t wanted,
			 unsigned height)
{
	uint8_t *agi = pair->header + 1024;
	if (height > 16 || height < 3 || be32dec(agi + 332) != height ||
	    be32dec(agi + 336) != be32dec(agi + 340))
		return EOPNOTSUPP;
	for (unsigned l = height - 1; l > 0; l--) {
		unsigned n = be16dec(pages[1] + 6);
		if (!n || n > IB_FAN || be16dec(pages[2] + 6) != n ||
		    memcmp(pages[1] + 56, pages[2] + 56, 4 * n))
			return EIO;
		unsigned slot = n - 1;
		for (unsigned j = 1; j < n; j++)
			if (be32dec(pages[1] + 56 + 4 * j) <=
			    be32dec(pages[1] + 52 + 4 * j))
				return EIO;
		while (wanted && slot &&
		       wanted < be32dec(pages[1] + 56 + 4 * slot))
			slot--;
		unsigned low = be32dec(pages[1] + 56 + 4 * slot);
		for (unsigned i = 0; i < 2; i++) {
			uint8_t *p = pages[1 + i];
			unsigned magic = i ? 0x46494233 : 0x49414233;
			if (be32dec(p) != magic || be16dec(p + 4) != l ||
			    be64dec(p + 16) != blocks[1 + i] * 8 ||
			    memcmp(p + 32, fs->uuid, 16) ||
			    be32dec(p + 48) != pair->agno ||
			    !valid_crc(p, BS, 52) ||
			    (!wanted && be32dec(p + 12) != UINT32_MAX))
				return EIO;
			unsigned b = be32dec(p + IB_PTR + 4 * slot);
			if (b < 6 || b >= pair->length ||
			    owner_check(fs, pair->base + b, 1, (uint64_t)-6, 0))
				return EIO;
			uint8_t *child;
			int e = read_block(fs, pair->base + b, &child);
			if (e)
				return e;
			if (be32dec(child) != magic ||
			    be16dec(child + 4) != l - 1 ||
			    be64dec(child + 16) != (pair->base + b) * 8 ||
			    be32dec(child + 56) != low ||
			    memcmp(child + 32, fs->uuid, 16) ||
			    be32dec(child + 48) != pair->agno ||
			    !valid_crc(child, BS, 52) ||
			    (!wanted && be32dec(child + 12) != UINT32_MAX)) {
				g_free(child);
				return EIO;
			}
			if (l == 1) {
				pair->extra[i] = p;
				pair->disk[i] = blocks[1 + i];
			} else
				g_free(p);
			pages[1 + i] = child;
			blocks[1 + i] = pair->base + b;
		}
	}
	unsigned n = be16dec(pages[1] + 6);
	if (!n || n > MAX_CHUNKS || be32dec(agi + 16) % 64 ||
	    be32dec(agi + 16) / 64 < n)
		return EIO;
	unsigned free = 0;
	for (unsigned j = 0; j < n; j++)
		free += pages[1][56 + 16 * j + 7];
	if (free > be32dec(agi + 28) || be32dec(agi + 28) > be32dec(agi + 16))
		return EIO;
	pair->other_count = be32dec(agi + 16) / 64 - n;
	pair->other_free = be32dec(agi + 28) - free;
	pair->existing = height - 1;
	return 0;
}

/* Split the highest full node on the append path. Each split is a
 * complete, reachable tree before retrying down the next level. */
static int inode_make_room(struct volume *fs, struct inode_pair *pair,
			   struct changes *c, uint8_t **pages, uint64_t *blocks)
{
	uint8_t *sb = pages[0], *agi = pair->header + 1024;
	unsigned height = be32dec(agi + 24), level = height - 1;
	unsigned disk[2] = {3, 4}, parent_disk[2] = {0};
	uint8_t *old[2] = {NULL, NULL}, *up[2] = {NULL, NULL};
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	int error = EIO;
	for (; level; level--) {
		for (unsigned i = 0; i < 2; i++) {
			if (disk[i] >= pair->length ||
			    (disk[i] != 3 + i &&
			     (disk[i] < 6 ||
			      owner_check(fs, pair->base + disk[i], 1,
					  (uint64_t)-6, 0))))
				goto done;
			if (read_block(fs, pair->base + disk[i], &old[i]))
				goto done;
			uint8_t *p = old[i];
			if (be32dec(p) != (i ? 0x46494233 : 0x49414233) ||
			    be16dec(p + 4) != level || !be16dec(p + 6) ||
			    be16dec(p + 6) > IB_FAN ||
			    be32dec(p + 12) != UINT32_MAX ||
			    be64dec(p + 16) != (pair->base + disk[i]) * 8 ||
			    memcmp(p + 32, fs->uuid, 16) ||
			    be32dec(p + 48) != pair->agno ||
			    !valid_crc(p, BS, 52))
				goto done;
		}
		unsigned count = be16dec(old[0] + 6);
		if (count != be16dec(old[1] + 6) ||
		    memcmp(old[0] + 56, old[1] + 56, count * 4))
			goto done;
		if (count == IB_FAN)
			break;
		for (unsigned i = 0; i < 2; i++) {
			if (up[i])
				g_free(up[i]);
			up[i] = old[i];
			old[i] = NULL;
			parent_disk[i] = disk[i];
			disk[i] = be32dec(up[i] + IB_PTR + 4 * (count - 1));
		}
	}
	if (!level)
		goto done;
	bool root = level + 1 == height;
	unsigned cost = root ? 4 : 2;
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
	    be32dec(a + 28) != 1 || be32dec(a + 32) != 1 || !be32dec(a + 36) ||
	    read_block(fs, pair->base + bno_root_block(c), &c->bno) ||
	    read_block(fs, pair->base + cnt_root_block(c), &c->cnt) ||
	    read_block(fs, pair->base + rmap_root_block(c), &c->rmap) ||
	    !leaf_ok(fs, c->bno, pair->base + bno_root_block(c), 0x41423342) ||
	    !leaf_ok(fs, c->cnt, pair->base + cnt_root_block(c), 0x41423343))
		goto done;
	if (rm_stage(fs, c, a))
		goto done;
	if (read_ranges(c, a, &ranges, pair->length))
		goto done;
	struct interval *tail = ranges.item + ranges.count - 1;
	unsigned first = tail->start, nr = be16dec(c->rmap + 6);
	if (!nr || nr > c->rm_capacity)
		goto done;
	uint8_t *rec = c->rmap + 56 + 24 * (nr - 1);
	if (be32dec(rec) >= first || be32dec(rec + 4) > first - be32dec(rec))
		goto done;
	error = ENOSPC;
	if (tail->length <= cost || be64dec(sb + 144) < cost)
		goto done;
	if (be32dec(rec) + be32dec(rec + 4) == first &&
	    be64dec(rec + 8) == (uint64_t)-6)
		be32enc(rec + 4, be32dec(rec + 4) + cost);
	else {
		if (nr == c->rm_capacity)
			goto done;
		rec += 24;
		be32enc(rec, first);
		be32enc(rec + 4, cost);
		be64enc(rec + 8, (uint64_t)-6);
		be64enc(rec + 16, 0);
		be16enc(c->rmap + 6, nr + 1);
	}
	tail->start += cost;
	tail->length -= cost;
	write_ranges(c, a, &ranges);
	be64enc(sb + 144, be64dec(sb + 144) - cost);
	for (unsigned i = 0; i < 2; i++) {
		unsigned leftb = root ? first + 2 + i : disk[i],
			 rightb = first + i;
		unsigned half = IB_FAN / 2;
		uint8_t *left = old[i],
			*right = g_malloc(BS, M_WAITOK | M_ZERO);
		memcpy(right, left, 56);
		memcpy(right + 56, left + 56 + 4 * half, 4 * (IB_FAN - half));
		memcpy(right + IB_PTR, left + IB_PTR + 4 * half,
		       4 * (IB_FAN - half));
		be16enc(right + 6, IB_FAN - half);
		be32enc(right + 8, leftb);
		be64enc(right + 16, (pair->base + rightb) * 8);
		be16enc(left + 6, half);
		be32enc(left + 12, rightb);
		be64enc(left + 16, (pair->base + leftb) * 8);
		if (root) {
			up[i] = g_malloc(BS, M_WAITOK | M_ZERO);
			memcpy(up[i], left, 56);
			parent_disk[i] = 3 + i;
			be32enc(up[i] + 4, ((level + 1) << 16) | 1);
			be64enc(up[i] + 8, UINT64_MAX);
			be64enc(up[i] + 16, (pair->base + 3 + i) * 8);
			be32enc(up[i] + 56, be32dec(left + 56));
			be32enc(up[i] + IB_PTR, leftb);
			be32enc(agi + (i ? 332 : 24), height + 1);
		}
		unsigned at = be16dec(up[i] + 6);
		be32enc(up[i] + 56 + 4 * at, be32dec(right + 56));
		be32enc(up[i] + IB_PTR + 4 * at, rightb);
		be16enc(up[i] + 6, at + 1);
		be32enc(agi + 336 + 4 * i,
			be32dec(agi + 336 + 4 * i) + cost / 2);
		g_free(pair->extra[i]);
		g_free(pages[i + 1]);
		pair->extra[i] = up[i];
		pair->disk[i] = pair->base + parent_disk[i];
		pair->extra[2 + i] = left;
		pair->disk[2 + i] = pair->base + leftb;
		pages[1 + i] = right;
		blocks[1 + i] = pair->base + rightb;
		up[i] = old[i] = NULL;
	}
	pair->existing = 0;
	error = 0;
done:
	for (unsigned i = 0; i < 2; i++) {
		if (up[i])
			g_free(up[i]);
		if (old[i])
			g_free(old[i]);
	}
	return error;
}
