/* SPDX-License-Identifier: BSD-2-Clause
 * Each AG keeps one free inode per chunk. Consequently the two trees
 * contain identical records and can split at the same chunk boundary.
 */
#define IB_PTR (56 + ((BS - 56) / 8) * 4)
struct inode_pair {
	/* Disk addresses include base. On-disk pointers remain AG-relative. */
	uint64_t base, ino_base;
	unsigned agno, length;
	uint8_t *header;
	uint8_t *extra[4];
	uint64_t disk[4];
	unsigned existing, other_count, other_free;
};

/*
 * A Linux FINOBT contains only chunks with at least one free inode.
 * When both trees are leaves, validate the relationship without requiring
 * identical record positions. Sparse inode chunks remain unsupported.
 */
static int
inode_leaf_validate(const uint8_t *inobt, const uint8_t *finobt,
    unsigned *free_count, bool *independent)
{
	unsigned inode_records = be16dec(inobt + 6);
	unsigned free_records = be16dec(finobt + 6);
	if (inode_records > MAX_CHUNKS || free_records > inode_records)
		return EIO;
	unsigned free_index = 0, total_free = 0;
	for (unsigned index = 0; index < inode_records; index++) {
		const uint8_t *record = inobt + 56 + 16 * index;
		if (record[7]) {
			if (free_index == free_records ||
			    memcmp(record, finobt + 56 + 16 * free_index, 16))
				return EIO;
			free_index++;
		}
		total_free += record[7];
	}
	if (free_index != free_records)
		return EIO;
	*free_count = total_free;
	*independent = inode_records != free_records;
	return 0;
}

/* Insert, replace or remove the FINOBT record after updating INOBT.
 * There is space for a reinserted record because the INOBT leaf includes
 * every chunk, including ones omitted by FINOBT. */
static int
inode_leaf_update_free(uint8_t *finobt, const uint8_t *record)
{
	unsigned count = be16dec(finobt + 6), index = 0;
	uint32_t start_inode = be32dec(record);
	while (index < count &&
	    be32dec(finobt + 56 + 16 * index) < start_inode)
		index++;
	uint8_t *slot = finobt + 56 + 16 * index;
	bool exists = index < count && be32dec(slot) == start_inode;
	if (record[7]) {
		if (!exists) {
			if (count >= MAX_CHUNKS)
				return ENOSPC;
			memmove(slot + 16, slot, 16 * (count - index));
			be16enc(finobt + 6, ++count);
		}
		memcpy(slot, record, 16);
	} else if (exists) {
		memmove(slot, slot + 16, 16 * (count - index - 1));
		memset(finobt + 56 + 16 * (--count), 0, 16);
		be16enc(finobt + 6, count);
	} else
		return EIO;
	return 0;
}

#include "inopath.inc"
static int inode_select(struct volume *fs, struct inode_pair *pair,
			uint8_t **pages, uint64_t *blocks, uint64_t wanted)
{
	uint8_t *agi = pair->header + 1024;
	if (be32dec(agi + 24) > 2)
		return inode_descend(fs, pair, pages, blocks, wanted,
				     be32dec(agi + 24));
	if (be32dec(agi + 24) == 1 && be32dec(agi + 332) == 1)
		return 0;
	unsigned children = be16dec(pages[1] + 6);
	if (children < 2 || children > (BS - 56) / 8 ||
	    be32dec(agi + 24) != 2 || be32dec(agi + 332) != 2 ||
	    be32dec(agi + 336) != children + 1 ||
	    be32dec(agi + 340) != children + 1)
		return EOPNOTSUPP;
	unsigned boundary = be32dec(pages[1] + 60);
	unsigned slot = children - 1;
	while (wanted && slot && wanted < be32dec(pages[1] + 56 + 4 * slot))
		slot--;
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *root = pages[1 + i];
		unsigned magic = i ? 0x46494233 : 0x49414233;
		if (be32dec(root) != magic ||
		    be32dec(root + 4) != 0x10000 + children ||
		    be64dec(root + 16) != (pair->base + 3 + i) * 8 ||
		    memcmp(root + 32, fs->uuid, 16) ||
		    be32dec(root + 48) != pair->agno ||
		    !valid_crc(root, BS, 52) ||
		    (!pair->agno && be32dec(root + 56) != 128) ||
		    be32dec(root + 60) != boundary)
			return EIO;
		for (unsigned j = 0; j < children; j++) {
			uint32_t b = be32dec(root + IB_PTR + 4 * j);
			if (b < 6 || b >= pair->length ||
			    owner_check(fs, pair->base + b, 1, (uint64_t)-6, 0))
				return EIO;
			uint8_t *leaf;
			int e = read_block(fs, pair->base + b, &leaf);
			if (e)
				return e;
			unsigned n = be16dec(leaf + 6);
			if (!n || n > MAX_CHUNKS || be32dec(leaf) != magic ||
			    be16dec(leaf + 4) ||
			    be64dec(leaf + 16) != (pair->base + b) * 8 ||
			    memcmp(leaf + 32, fs->uuid, 16) ||
			    be32dec(leaf + 48) != pair->agno ||
			    !valid_crc(leaf, BS, 52) ||
			    be32dec(leaf + 56) != be32dec(root + 56 + 4 * j) ||
			    be32dec(leaf + 8) !=
				(j ? be32dec(root + IB_PTR + 4 * (j - 1))
				   : UINT32_MAX) ||
			    be32dec(leaf + 12) !=
				(j + 1 == children
				     ? UINT32_MAX
				     : be32dec(root + IB_PTR + 4 * (j + 1)))) {
				g_free(leaf);
				return EIO;
			}
			/* Prefer an older leaf with reusable slots over
			 * extending the tail. FINOBT must use the same selected
			 * index. */
			if (!wanted && !i && j < slot) {
				for (unsigned k = 0; k < n; k++) {
					uint8_t *rec = leaf + 56 + 16 * k;
					if (rec[7] > 1 &&
					    (be64dec(rec + 8) &
					     (k ? UINT64_MAX : ~255ULL))) {
						slot = j;
						break;
					}
				}
			}
			if (j == slot) {
				pair->extra[i] = root;
				pair->disk[i] = pair->base + 3 + i;
				pages[1 + i] = leaf;
				blocks[1 + i] = pair->base + b;
			} else {
				if (!i) {
					pair->other_count += n;
					for (unsigned k = 0; k < n; k++)
						pair->other_free +=
						    leaf[56 + 16 * k + 7];
				}
				g_free(leaf);
			}
		}
	}
	pair->existing = 1;
	return 0;
}

/* Move a full tail's low records into its left neighbour before
 * allocating another pair of leaves. The same records move in both
 * trees. Never change an existing minimum on the left. */
static int inode_spread(struct volume *fs, struct inode_pair *pair,
			uint8_t **pages, uint64_t *blocks, bool *moved)
{
	unsigned children = be16dec(pair->extra[0] + 6);
	unsigned slot = children - 1;
	uint8_t *left[2] = {NULL, NULL};
	int error = 0;
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *root = pair->extra[i], *right = pages[1 + i];
		unsigned b = be32dec(root + IB_PTR + 4 * (slot - 1));
		if (be32dec(right + 8) != b ||
		    be32dec(right + 12) != UINT32_MAX ||
		    be32dec(root + IB_PTR + 4 * slot) !=
			blocks[1 + i] - pair->base) {
			error = EIO;
			goto done;
		}
		error = read_block(fs, pair->base + b, &left[i]);
		if (error)
			goto done;
		/* inode_select already validated addresses, owners and links
		 * under inode_lock. Recheck contents on this separate read. */
		uint8_t *p = left[i];
		unsigned nr = be16dec(p + 6);
		if (!nr || nr > MAX_CHUNKS || be32dec(p) != be32dec(root) ||
		    be16dec(p + 4) || be64dec(p + 16) != (pair->base + b) * 8 ||
		    be32dec(p + 12) != blocks[1 + i] - pair->base ||
		    !valid_crc(p, BS, 52) || memcmp(p + 32, root + 32, 20) ||
		    be32dec(p + 56) != be32dec(root + 56 + 4 * (slot - 1))) {
			error = EIO;
			goto done;
		}
	}
	unsigned n = be16dec(left[0] + 6);
	if (n != be16dec(left[1] + 6) ||
	    memcmp(left[0] + 56, left[1] + 56, n * 16)) {
		error = EIO;
		goto done;
	}
	if (n == MAX_CHUNKS || n < MAX_CHUNKS / 2)
		goto done;
	unsigned move = MAX_CHUNKS - n;
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *root = pair->extra[i], *right = pages[1 + i];

		pair->extra[i + 2] = left[i];
		pair->disk[i + 2] = pair->base + be32dec(right + 8);
		memcpy(left[i] + 56 + n * 16, right + 56, move * 16);
		be16enc(left[i] + 6, MAX_CHUNKS);
		left[i] = NULL;
		memmove(right + 56, right + 56 + 16 * move, n * 16);
		memset(right + 56 + 16 * n, 0, move * 16);
		be16enc(right + 6, n);
		be32enc(root + 56 + 4 * slot, be32dec(right + 56));
	}
	pair->existing = 0;
	*moved = true;
done:
	for (unsigned i = 0; i < 2; i++)
		if (left[i])
			g_free(left[i]);
	return error;
}

/* Split the full roots before inserting the next chunk. The new
 * internal roots stay at 3 and 4. Only the right leaves grow. */
static int inode_split(struct volume *fs, struct inode_pair *pair,
		       struct changes *c, uint8_t **pages, uint64_t *blocks)
{
	uint8_t *sb = pages[0], *agi = pair->header + 1024,
		*agf = (c->base ? c->other : c->ag) + 512;
	if (pair->existing) {
		bool moved = false;
		int error = inode_spread(fs, pair, pages, blocks, &moved);
		if (error || moved)
			return error;
	}
	struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
	int e = read_ranges(c, agf, &ranges, pair->length);
	if (e)
		return e;
	struct interval *tail = ranges.item + ranges.count - 1;
	unsigned nr = be16dec(c->rmap + 6), first = tail->start;
	unsigned cost = pair->existing ? 2 : 4;
	if (tail->length <= cost || nr >= c->rm_capacity ||
	    be64dec(sb + 144) < cost)
		return ENOSPC;
	uint8_t *r = c->rmap + 56 + 24 * nr;
	be32enc(r, first);
	be32enc(r + 4, cost);
	be64enc(r + 8, (uint64_t)-6);
	be64enc(r + 16, 0);
	be16enc(c->rmap + 6, nr + 1);
	tail->start += cost;
	tail->length -= cost;
	write_ranges(c, agf, &ranges);
	be64enc(sb + 144, be64dec(sb + 144) - cost);
	/* Keep the old leaf as the left sibling. This avoids rewriting
	 * the previous sibling when adding another chunk at the end. */
	if (pair->existing) {
		unsigned children = be16dec(pair->extra[0] + 6);
		if (children >= (BS - 56) / 8)
			return ENOSPC;
		for (unsigned i = 0; i < 2; i++) {
			uint8_t *root = pair->extra[i], *right = pages[1 + i];
			unsigned half = MAX_CHUNKS / 2,
				 old = blocks[1 + i] - pair->base,
				 b = first + i;
			if (be32dec(right + 12) != UINT32_MAX)
				return EIO;
			uint8_t *left = g_malloc(BS, M_WAITOK);
			memcpy(left, right, BS);

			pair->extra[2 + i] = left;
			pair->disk[2 + i] = pair->base + old;
			be16enc(left + 6, half);
			be32enc(left + 12, b);
			be16enc(root + 6, children + 1);
			be32enc(root + 56 + 4 * children,
				be32dec(right + 56 + 16 * half));
			be32enc(root + IB_PTR + 4 * children, b);
			memmove(right + 56, right + 56 + 16 * half,
				16 * (MAX_CHUNKS - half));
			memset(right + 56 + 16 * (MAX_CHUNKS - half), 0,
			       BS - 56 - 16 * (MAX_CHUNKS - half));
			be16enc(right + 6, MAX_CHUNKS - half);
			be32enc(right + 8, old);
			be64enc(right + 16, (pair->base + b) * 8);
			blocks[1 + i] = pair->base + b;
			be32enc(agi + 336 + 4 * i,
				be32dec(agi + 336 + 4 * i) + 1);
		}
		pair->existing = 0;
		return 0;
	}
	be32enc(agi + 24, 2);
	be32enc(agi + 332, 2);
	be32enc(agi + 336, 3);
	be32enc(agi + 340, 3);
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *right = pages[1 + i], *root = g_malloc(BS, M_WAITOK),
			*left = g_malloc(BS, M_WAITOK);
		unsigned b = first + i * 2, half = MAX_CHUNKS / 2;
		pair->extra[i] = root;
		pair->disk[i] = pair->base + 3 + i;
		pair->extra[2 + i] = left;
		pair->disk[2 + i] = pair->base + b;
		memset(root, 0, BS);
		memcpy(root, right, 56);
		memset(left, 0, BS);
		memcpy(left, right, 56 + 16 * half);
		be32enc(root + 4, 0x10002);
		be32enc(root + 56, be32dec(left + 56));
		be32enc(root + 60, be32dec(right + 56 + 16 * half));
		be32enc(root + IB_PTR, b);
		be32enc(root + IB_PTR + 4, b + 1);
		be16enc(left + 6, half);
		be32enc(left + 12, b + 1);
		be64enc(left + 16, (pair->base + b) * 8);
		memmove(right + 56, right + 56 + 16 * half,
			16 * (MAX_CHUNKS - half));
		memset(right + 56 + 16 * (MAX_CHUNKS - half), 0,
		       BS - 56 - 16 * (MAX_CHUNKS - half));
		be16enc(right + 6, MAX_CHUNKS - half);
		be32enc(right + 8, b);
		be64enc(right + 16, (pair->base + b + 1) * 8);
		blocks[1 + i] = pair->base + b + 1;
	}
	return 0;
}
