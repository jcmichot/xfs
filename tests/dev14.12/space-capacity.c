/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Host-only test of the actual V5 allocation-leaf editor, extracted
 * verbatim by space-capacity.sh. No kernel module or disk is opened.
 */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS 4096U
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define M_WAITOK 0
#define g_malloc(bytes, flags) malloc(bytes)
#define g_free(pointer) free(pointer)

struct changes {
    uint8_t *ag;
    uint8_t *bno;
    uint8_t *cnt;
    uint64_t base;
};

static uint16_t
be16dec(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static uint32_t
be32dec(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
        (uint32_t)p[2] << 8 | p[3];
}

static uint64_t
be64dec(const uint8_t *p)
{
    return (uint64_t)be32dec(p) << 32 | be32dec(p + 4);
}

static void
be16enc(uint8_t *p, uint16_t value)
{
    p[0] = value >> 8;
    p[1] = value;
}

static void
be32enc(uint8_t *p, uint32_t value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

#include "space-editor.inc"

int
main(void)
{
    uint8_t superblock[512] = {0}, agf[512] = {0};
    uint8_t *bno = calloc(1, BS), *cnt = calloc(1, BS);
    assert(bno && cnt);
    struct changes change = {.ag = superblock, .bno = bno, .cnt = cnt};
    const uint32_t ag_blocks = 2200;
    be32enc(superblock + 12, ag_blocks);
    be32enc(agf + 12, ag_blocks);

    struct ranges original __attribute__((cleanup(ranges_cleanup))) = {
        .count = SPACE_MAX,
        .item = calloc(SPACE_MAX + 1, sizeof(struct interval))
    };
    assert(original.item && SPACE_MAX == 505);
    for (unsigned index = 0; index + 1 < SPACE_MAX; index++)
        original.item[index] = (struct interval){4 + 4 * index, 1};
    original.item[SPACE_MAX - 1] = (struct interval){
        4 * SPACE_MAX, ag_blocks - 4 * SPACE_MAX
    };
    write_ranges(&change, agf, &original);
    struct ranges ranges __attribute__((cleanup(ranges_cleanup))) = {0};
    assert(read_ranges(&change, agf, &ranges, ag_blocks) == 0);
    assert(ranges.count == 505);
    /* A new independent interval would require a root split. The
     * rejected edit must not change either staged on-disk leaf. */
    uint8_t old_bno[BS], old_cnt[BS];
    memcpy(old_bno, bno, BS);
    memcpy(old_cnt, cnt, BS);
    assert(return_range(&ranges, 2, 1) == ENOSPC);
    assert(!memcmp(old_bno, bno, BS) && !memcmp(old_cnt, cnt, BS));
    assert(read_ranges(&change, agf, &ranges, ag_blocks) == 0);
    /* At capacity, a return adjacent to two extents is legal and
     * must coalesce both, reducing the record count by one. */
    assert(return_range(&ranges, 5, 3) == 0 && ranges.count == 504);
    write_ranges(&change, agf, &ranges);
    assert(read_ranges(&change, agf, &ranges, ag_blocks) == 0);
    assert(ranges.count == 504 && ranges.item[0].start == 4 &&
        ranges.item[0].length == 5);
    /* Refill the final free slot and verify full-leaf round trip. */
    assert(return_range(&ranges, 2, 1) == 0 && ranges.count == 505);
    write_ranges(&change, agf, &ranges);
    assert(read_ranges(&change, agf, &ranges, ag_blocks) == 0);
    assert(ranges.count == 505 && ranges.item[0].start == 2);
    free(cnt);
    free(bno);
    puts("SPACE_CAPACITY_PASS 505 records; coalesce, safe overflow refusal, final slot");
    return 0;
}
