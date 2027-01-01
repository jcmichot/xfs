/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Host-only unit test of the actual bmap.inc traversal. The fixture has
 * two internal children under an inode root; the next mapped extent
 * lies in a different parent. No disk or device is opened.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define CORE 176
#define EXTENTS 2
#define BTREE 3
struct volume { bool v4; unsigned bs; uint8_t uuid[16]; };
struct node { uint8_t data[512]; unsigned count, forklen; uint64_t ino; };
static uint64_t holes, tree_reads;
#define atomic_add_64(p, n) (*(p) += (n))
#define g_free free
static uint8_t pages[5][4096];

static uint16_t be16dec(const uint8_t *p)
{
    return (uint16_t)p[0] << 8 | p[1];
}
static uint32_t be32dec(const uint8_t *p)
{
    return (uint32_t)be16dec(p) << 16 | be16dec(p+2);
}
static uint64_t be64dec(const uint8_t *p)
{
    return (uint64_t)be32dec(p) << 32 | be32dec(p+4);
}
static void be16enc(uint8_t *p, uint16_t n)
{
    p[0] = n >> 8; p[1] = n;
}
static void be32enc(uint8_t *p, uint32_t n)
{
    be16enc(p, n >> 16); be16enc(p+2, n);
}
static void be64enc(uint8_t *p, uint64_t n)
{
    be32enc(p, n >> 32); be32enc(p+4, n);
}
static int physical(struct volume *fs, uint64_t encoded, uint64_t *block)
{
    (void)fs;
    *block = encoded;
    return 0;
}
static int extent_physical(struct volume *fs, const uint8_t *record, uint64_t *block)
{
    uint64_t encoded = ((be64dec(record) & 511) << 43) | (be64dec(record+8) >> 21);
    return physical(fs, encoded, block);
}
static int metadata(struct volume *fs, uint64_t block, uint8_t **buf)
{
    (void)fs;
    if (!block || block >= 5)
        return EIO;
    *buf = malloc(4096);
    assert(*buf);
    memcpy(*buf, pages[block], 4096);
    return 0;
}
static bool valid_crc(const uint8_t *buf, unsigned bytes, unsigned off)
{
    /* V4 only; V5 is exercised in actual kernel guests. */
    (void)buf; (void)bytes; (void)off;
    return false;
}
#include "../../src/bmap.inc"

static void record(uint8_t *p, uint64_t logical, uint64_t physical_block,
    unsigned length, bool unwritten)
{
    be64enc(p, (logical << 9) | (physical_block >> 43) |
        ((uint64_t)unwritten << 63));
    be64enc(p+8, (physical_block << 21) | length);
}
static void header(unsigned index, unsigned level)
{
    be32enc(pages[index], 0x424d4150);
    be16enc(pages[index]+4, level);
    be16enc(pages[index]+6, 1);
}
static void key(uint8_t *p, unsigned capacity, unsigned index,
    uint64_t logical, uint64_t pointer)
{
    be64enc(p + index * 8, logical);
    be64enc(p + (capacity + index) * 8, pointer);
}
static void expect_window(struct volume *fs, struct node *node,
    uint64_t logical, unsigned expected)
{
    unsigned blocks = 0;
    assert(v4_write_window(fs, node, logical, &blocks) == 0);
    assert(blocks == expected);
}
int main(void)
{
    struct volume fs = {.v4 = true, .bs = 4096};
    struct node node = {.count = 2, .forklen = 156};
    const uint64_t start = UINT64_C(1) << 32;
    node.data[5] = EXTENTS;
    record(node.data+100, start, 500, 3, true);
    record(node.data+116, start+10, 600, 4, false);
    expect_window(&fs, &node, start-7, 7);
    expect_window(&fs, &node, start+1, 2);
    expect_window(&fs, &node, start+3, 7);
    expect_window(&fs, &node, start+12, 2);
    expect_window(&fs, &node, start+14, UINT32_MAX);
    uint64_t disk = 0;
    unsigned run = 1;
    assert(map_run(&fs, &node, start+1, &disk, &run) == 0 && !disk && run == 1);
    assert(map_block(&fs, &node, start+12, &disk) == 0 && disk == 602);

    memset(node.data+100, 0, node.forklen);
    node.data[5] = BTREE;
    be16enc(node.data+100, 2);
    be16enc(node.data+102, 2);
    key(node.data+104, (node.forklen-4)/16, 0, start, 1);
    key(node.data+104, (node.forklen-4)/16, 1, start+100, 2);
    header(1, 1);
    header(2, 1);
    key(pages[1]+24, (4096-24)/16, 0, start, 3);
    key(pages[2]+24, (4096-24)/16, 0, start+100, 4);
    header(3, 0);
    header(4, 0);
    record(pages[3]+24, start, 700, 2, true);
    record(pages[4]+24, start+100, 900, 2, false);
    expect_window(&fs, &node, start-1, 1);
    expect_window(&fs, &node, start+1, 1);
    expect_window(&fs, &node, start+20, 80);
    expect_window(&fs, &node, start+99, 1);
    expect_window(&fs, &node, start+100, 2);
    expect_window(&fs, &node, start+102, UINT32_MAX);
    assert(map_block(&fs, &node, start+101, &disk) == 0 && disk == 901);
    puts("WINDOW_UNIT_PASS inline and depth-2 cross-parent gaps");
    return 0;
}
