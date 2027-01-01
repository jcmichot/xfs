/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * XFS_RMAP_OWN_AG covers AG trees and AGFL blocks. These blocks have no
 * logical offset, so physically adjacent records with this owner must be
 * combined. Returning one tree block to the free-space tree may then
 * require cutting a range out of the middle of the combined record.
 *
 * The helpers operate on ordered, encoded 24-byte RMAP leaf records.
 * Keep inode-owned records unchanged: those may have logical/attribute/
 * unwritten flags or represent overlapping shared data.
 */
#define RM_AG_OWNER ((uint64_t)-5)
#define RM_RECORD_BYTES 24U

static bool
rm_ag_owner_record(const uint8_t *record)
{
	return be64dec(record + 8) == RM_AG_OWNER &&
	    be64dec(record + 16) == 0;
}

static bool
rm_ag_mergeable(const uint8_t *left, const uint8_t *right)
{
	unsigned left_length = be32dec(left + 4);
	unsigned right_length = be32dec(right + 4);
	return rm_ag_owner_record(left) && rm_ag_owner_record(right) &&
	    left_length && right_length &&
	    (uint64_t)be32dec(left) + left_length == be32dec(right) &&
	    (uint64_t)left_length + right_length <= UINT32_MAX;
}

/* This also works on flattened leaves and on a buffer containing two
 * neighbouring leaves before a split or redistribution. */
static unsigned
rm_ag_coalesce(uint8_t *records, unsigned count)
{
	unsigned kept = 0;
	for (unsigned index = 0; index < count; index++) {
		uint8_t *record = records + RM_RECORD_BYTES * index;
		uint8_t *previous = kept ?
		    records + RM_RECORD_BYTES * (kept - 1) : NULL;
		if (previous && rm_ag_mergeable(previous, record)) {
			be32enc(previous + 4, be32dec(previous + 4) +
			    be32dec(record + 4));
			continue;
		}
		uint8_t *destination = records + RM_RECORD_BYTES * kept++;
		if (destination != record)
			memmove(destination, record, RM_RECORD_BYTES);
	}
	memset(records + RM_RECORD_BYTES * kept, 0,
	    RM_RECORD_BYTES * (count - kept));
	return kept;
}

/* The free-space allocator reserves metadata from the highest free
 * interval. Its new owner necessarily follows all existing records in
 * the selected rightmost leaf or the flattened tree. */
static int
rm_ag_append(uint8_t *records, unsigned *count, unsigned capacity,
    unsigned start, unsigned length)
{
	if (!length || (uint64_t)start + length > (uint64_t)UINT32_MAX + 1 ||
	    *count > capacity)
		return EIO;
	uint8_t new_record[RM_RECORD_BYTES];
	be32enc(new_record, start);
	be32enc(new_record + 4, length);
	be64enc(new_record + 8, RM_AG_OWNER);
	be64enc(new_record + 16, 0);
	if (*count) {
		uint8_t *previous = records + RM_RECORD_BYTES * (*count - 1);
		if (!be32dec(previous + 4) ||
		    (uint64_t)be32dec(previous) + be32dec(previous + 4) > start)
			return EIO;
		if (rm_ag_mergeable(previous, new_record)) {
			be32enc(previous + 4, be32dec(previous + 4) + length);
			return 0;
		}
	}
	if (*count == capacity)
		return ENOSPC;
	memcpy(records + RM_RECORD_BYTES * (*count)++, new_record,
	    RM_RECORD_BYTES);
	return 0;
}

struct rm_ag_cut {
	unsigned record_index;
	unsigned prefix_length;
	unsigned suffix_length;
};

/* Find exactly one covering AG owner. Do not remove a partial mapping
 * when another owner overlaps it, and do not mutate the staging buffer
 * until the caller has reserved capacity and can return the free range. */
static int
rm_ag_plan_cut(const uint8_t *records, unsigned count, unsigned capacity,
    unsigned start, unsigned length, struct rm_ag_cut *cut)
{
	uint64_t end = (uint64_t)start + length;
	bool found = false;
	if (!length || end > (uint64_t)UINT32_MAX + 1 || count > capacity)
		return EIO;
	for (unsigned index = 0; index < count; index++) {
		const uint8_t *record = records + RM_RECORD_BYTES * index;
		unsigned record_start = be32dec(record);
		unsigned record_length = be32dec(record + 4);
		uint64_t record_end = (uint64_t)record_start + record_length;
		if (!record_length || record_end > (uint64_t)UINT32_MAX + 1)
			return EIO;
		if (record_end <= start || record_start >= end)
			continue;
		if (found || !rm_ag_owner_record(record) ||
		    record_start > start || record_end < end)
			return EIO;
		found = true;
		cut->record_index = index;
		cut->prefix_length = start - record_start;
		cut->suffix_length = record_end - end;
	}
	if (!found)
		return EIO;
	if (cut->prefix_length && cut->suffix_length && count == capacity)
		return ENOSPC;
	return 0;
}

static unsigned
rm_ag_apply_cut(uint8_t *records, unsigned count,
    const struct rm_ag_cut *cut, unsigned start, unsigned length)
{
	uint8_t *record = records + RM_RECORD_BYTES * cut->record_index;
	unsigned following = count - cut->record_index - 1;
	if (cut->prefix_length && cut->suffix_length) {
		memmove(record + 2 * RM_RECORD_BYTES, record + RM_RECORD_BYTES,
		    RM_RECORD_BYTES * following);
		memcpy(record + RM_RECORD_BYTES, record, RM_RECORD_BYTES);
		be32enc(record + 4, cut->prefix_length);
		be32enc(record + RM_RECORD_BYTES, start + length);
		be32enc(record + RM_RECORD_BYTES + 4, cut->suffix_length);
		return count + 1;
	}
	if (cut->prefix_length)
		be32enc(record + 4, cut->prefix_length);
	else if (cut->suffix_length) {
		be32enc(record, start + length);
		be32enc(record + 4, cut->suffix_length);
	} else {
		memmove(record, record + RM_RECORD_BYTES,
		    RM_RECORD_BYTES * following);
		memset(records + RM_RECORD_BYTES * (count - 1), 0,
		    RM_RECORD_BYTES);
		return count - 1;
	}
	return count;
}
