/* SPDX-License-Identifier: BSD-2-Clause */
/* Exercise the exact record helpers used by the kernel without a disk. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t be32dec(const void *p)
{
	const uint8_t *b = p;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 |
	    (uint32_t)b[2] << 8 | b[3];
}
static uint64_t be64dec(const void *p)
{
	return (uint64_t)be32dec(p) << 32 | be32dec((const uint8_t *)p + 4);
}
static void be32enc(void *p, uint32_t value)
{
	uint8_t *b = p;
	for (unsigned index = 0; index < 4; index++)
		b[index] = value >> (24 - 8 * index);
}
static void be64enc(void *p, uint64_t value)
{
	be32enc(p, value >> 32);
	be32enc((uint8_t *)p + 4, value);
}
#include "../../src/rmapag.inc"

#define CAPACITY 256U
#define SLOTS 1024U
static void set_record(uint8_t *records, unsigned index,
    unsigned start, unsigned length, uint64_t owner, uint64_t offset)
{
	uint8_t *record = records + RM_RECORD_BYTES * index;
	be32enc(record, start);
	be32enc(record + 4, length);
	be64enc(record + 8, owner);
	be64enc(record + 16, offset);
}
static void expect_record(const uint8_t *records, unsigned index,
    unsigned start, unsigned length, uint64_t owner, uint64_t offset)
{
	uint8_t expected[RM_RECORD_BYTES];
	set_record(expected, 0, start, length, owner, offset);
	assert(!memcmp(records + RM_RECORD_BYTES * index, expected,
	    RM_RECORD_BYTES));
}

static void test_known_failure(void)
{
	uint8_t records[CAPACITY * RM_RECORD_BYTES] = {0};
	unsigned count = 2;
	/* Reproduction extracted from both dev14.5 repair failures.
	 * The second range may be in an adjacent leaf in a flattened view. */
	set_record(records, 0, 673, 1, RM_AG_OWNER, 0);
	set_record(records, 1, 674, 2, RM_AG_OWNER, 0);
	assert(rm_ag_mergeable(records, records + RM_RECORD_BYTES));
	count = rm_ag_coalesce(records, count);
	assert(count == 1);
	expect_record(records, 0, 673, 3, RM_AG_OWNER, 0);
	/* A root split allocates another contiguous metadata run. */
	assert(rm_ag_append(records, &count, count, 676, 3) == 0);
	assert(count == 1);
	expect_record(records, 0, 673, 6, RM_AG_OWNER, 0);

	struct rm_ag_cut cut = {0};
	/* Return one block from within the coalesced run, then a prefix,
	 * suffix and the remaining whole record. */
	assert(rm_ag_plan_cut(records, count, count, 675, 1, &cut) == ENOSPC);
	expect_record(records, 0, 673, 6, RM_AG_OWNER, 0);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 675, 1, &cut) == 0);
	count = rm_ag_apply_cut(records, count, &cut, 675, 1);
	assert(count == 2);
	expect_record(records, 0, 673, 2, RM_AG_OWNER, 0);
	expect_record(records, 1, 676, 3, RM_AG_OWNER, 0);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 673, 1, &cut) == 0);
	count = rm_ag_apply_cut(records, count, &cut, 673, 1);
	expect_record(records, 0, 674, 1, RM_AG_OWNER, 0);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 678, 1, &cut) == 0);
	count = rm_ag_apply_cut(records, count, &cut, 678, 1);
	expect_record(records, 1, 676, 2, RM_AG_OWNER, 0);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 674, 1, &cut) == 0);
	count = rm_ag_apply_cut(records, count, &cut, 674, 1);
	assert(count == 1);
	expect_record(records, 0, 676, 2, RM_AG_OWNER, 0);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 676, 2, &cut) == 0);
	count = rm_ag_apply_cut(records, count, &cut, 676, 2);
	assert(count == 0);
}

static void test_nonmerge_and_errors(void)
{
	uint8_t records[CAPACITY * RM_RECORD_BYTES] = {0};
	set_record(records, 0, 10, 2, RM_AG_OWNER, 0);
	set_record(records, 1, 12, 1, 123, 10);
	set_record(records, 2, 13, 1, RM_AG_OWNER, 0);
	set_record(records, 3, 14, 1, RM_AG_OWNER, 1);
	set_record(records, 4, 15, 1, RM_AG_OWNER, 0);
	set_record(records, 5, 16, 1, 124, 11);
	set_record(records, 6, 18, 1, RM_AG_OWNER, 0);
	unsigned count = rm_ag_coalesce(records, 7);
	assert(count == 7);
	struct rm_ag_cut cut = {0};
	assert(rm_ag_plan_cut(records, count, CAPACITY, 12, 1, &cut) == EIO);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 14, 1, &cut) == EIO);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 10, 3, &cut) == EIO);
	assert(rm_ag_plan_cut(records, count, CAPACITY, 17, 1, &cut) == EIO);
	set_record(records, 7, 18, 1, 789, 0);
	assert(rm_ag_plan_cut(records, 8, CAPACITY, 18, 1, &cut) == EIO);
	assert(rm_ag_append(records, &count, CAPACITY, 18, 3) == EIO);
	assert(rm_ag_append(records, &count, count, 21, 1) == ENOSPC);
	assert(rm_ag_append(records, &count, CAPACITY, UINT32_MAX, 2) == EIO);
	set_record(records, 0, 1, UINT32_MAX - 1, RM_AG_OWNER, 0);
	count = 1;
	assert(rm_ag_append(records, &count, CAPACITY, UINT32_MAX, 1) == 0);
	assert(count == 1);
	expect_record(records, 0, 1, UINT32_MAX, RM_AG_OWNER, 0);
}

/* Deterministic generated disjoint runs, coalescence, then random
 * partial removals. Check the complete map against an independent
 * per-block bitmap after each edit, including adjacent leaf boundaries. */
static uint32_t random_state = 0x6d2b79f5U;
static unsigned random_below(unsigned limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % limit;
}
static void verify_map(const uint8_t *records, unsigned count,
    const bool *expected)
{
	bool actual[SLOTS] = {0};
	for (unsigned index = 0; index < count; index++) {
		const uint8_t *record = records + RM_RECORD_BYTES * index;
		unsigned start = be32dec(record), length = be32dec(record + 4);
		assert(rm_ag_owner_record(record));
		assert(length && start + length <= SLOTS);
		if (index) {
			assert(be32dec(record - RM_RECORD_BYTES) +
			    be32dec(record - RM_RECORD_BYTES + 4) < start);
		}
		for (unsigned block = start; block < start + length; block++) {
			assert(!actual[block]);
			actual[block] = true;
		}
	}
	assert(!memcmp(actual, expected, sizeof(actual)));
}

int main(void)
{
	test_known_failure();
	test_nonmerge_and_errors();
	for (unsigned trial = 0; trial < 400; trial++) {
		uint8_t records[CAPACITY * RM_RECORD_BYTES] = {0};
		bool expected[SLOTS] = {0};
		unsigned count = 0, start = 1;
		for (unsigned index = 0; index < 90; index++) {
			unsigned length = 1 + random_below(4);
			start += random_below(3) ? 0 : 1 + random_below(3);
			set_record(records, count++, start, length, RM_AG_OWNER, 0);
			for (unsigned block = start; block < start + length; block++)
				expected[block] = true;
			start += length;
		}
		count = rm_ag_coalesce(records, count);
		verify_map(records, count, expected);
		while (count) {
			unsigned index = random_below(count);
			const uint8_t *record = records + index * RM_RECORD_BYTES;
			unsigned start_block = be32dec(record);
			unsigned record_length = be32dec(record + 4);
			unsigned delta = random_below(record_length);
			unsigned length = 1 + random_below(record_length - delta);
			start_block += delta;
			struct rm_ag_cut cut = {0};
			assert(rm_ag_plan_cut(records, count, CAPACITY,
			    start_block, length, &cut) == 0);
			count = rm_ag_apply_cut(records, count, &cut, start_block, length);
			for (unsigned block = start_block; block < start_block + length; block++)
				expected[block] = false;
			verify_map(records, count, expected);
		}
	}
	puts("RMAP_AG_RECORDS_PASS 400 generated maps, exact prefix/suffix/interior cuts");
	return 0;
}
