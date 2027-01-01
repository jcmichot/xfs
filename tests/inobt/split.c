/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Userland test of the actual V4 insertion code. Only the I/O adapters and
 * the block allocator are simulated. No path or device is opened.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS 4096
#define AG 31U
#define WIDTH 167772160U
#define BASE ((uint64_t)AG * WIDTH)
#define FIRST 65536U
#define M_WAITOK 0
#define PAGE_CAPACITY 6000

static uint16_t
be16dec(const uint8_t *p)
{
	return (p[0] << 8) | p[1];
}
static uint32_t
be32dec(const uint8_t *p)
{
	return ((uint32_t)be16dec(p) << 16) | be16dec(p + 2);
}
static uint64_t
be64dec(const uint8_t *p)
{
	return ((uint64_t)be32dec(p) << 32) | be32dec(p + 4);
}
static void
be16enc(uint8_t *p, uint16_t v)
{
	p[0] = v >> 8;
	p[1] = v;
}
static void
be32enc(uint8_t *p, uint32_t v)
{
	be16enc(p, v >> 16);
	be16enc(p + 2, v);
}
static void
be64enc(uint8_t *p, uint64_t v)
{
	be32enc(p, v >> 32);
	be32enc(p + 4, v);
}
struct volume {
	uint64_t blocks;
	unsigned agsize, inoplog;
};
struct item {
	uint8_t *data;
};
struct v4_tx {
	struct volume *fs;
	unsigned count;
	struct item item[24];
};
static struct volume fs = {BASE + WIDTH, WIDTH, 3};
static uint8_t pages[PAGE_CAPACITY][BS], agi[512];
static unsigned nextblock;
static unsigned page_reads;
static void *
g_malloc(size_t n, int flags)
{
	(void)flags;
	return malloc(n);
}
static void
g_free(void *p)
{
	for (unsigned i = 3; i < nextblock; i++)
		if (p == pages[i])
			return;
	free(p);
}
static bool
v4_range(struct volume *v, uint64_t d, unsigned n)
{
	return d >= BASE + 4 && d + n <= v->blocks;
}
static int
v4_space(struct v4_tx *tx, unsigned ag, unsigned n, uint64_t *d, bool give)
{
	assert(tx->fs == &fs && ag == AG && n == 1 && !give && nextblock < PAGE_CAPACITY);
	*d = BASE + nextblock++;
	return 0;
}
static int
v4_get(struct v4_tx *tx, uint64_t sector, unsigned type, uint8_t **out)
{
	page_reads++;
	assert(type == 0x2000 && sector % 8 == 0 && sector / 8 >= BASE);
	uint64_t id = sector / 8 - BASE;
	assert(id < nextblock);
	*out = pages[id];
	for (unsigned i = 0; i < tx->count; i++)
		if (tx->item[i].data == *out)
			return 0;
	assert(tx->count < 24);
	tx->item[tx->count++].data = *out;
	return 0;
}

#include "../../src/v4inobt.inc"

static void
init_tree(void)
{
	memset(pages, 0, sizeof pages);
	memset(agi, 0, sizeof agi);
	be32enc(agi + 16, 510 * 255 * 64);
	be32enc(agi + 20, 3);
	be32enc(agi + 24, 2);
	uint8_t *root = pages[3];
	be32enc(root, V4_IB_MAGIC);
	be16enc(root + 4, 1);
	be16enc(root + 6, 510);
	be64enc(root + 8, UINT64_MAX);
	nextblock = 514;
	for (unsigned i = 0; i < 510; i++) {
		unsigned first = FIRST + i * 255 * 128;
		be32enc(root + 16 + i * 4, first);
		be32enc(root + 2056 + i * 4, 4 + i);
		uint8_t *p = pages[4 + i];
		be32enc(p, V4_IB_MAGIC);
		be16enc(p + 6, 255);
		be32enc(p + 8, i ? 3 + i : UINT32_MAX);
		be32enc(p + 12, i == 509 ? UINT32_MAX : 5 + i);
		for (unsigned j = 0; j < 255; j++)
			be32enc(p + 16 + 16 * j, first + j * 128);
	}
}

/* Independently traverse the promoted root, checking both sibling chains
 * and every original record on either side of the inserted chunk. */
static void
check(unsigned position)
{
	init_tree();
	unsigned key = FIRST + position * 128 - 64;
	struct v4_tx tx = {.fs = &fs};
	uint8_t *r = NULL;
	assert(v4_ib_insert(&tx, AG, agi, key, &r) == 0);
	assert(r && be32dec(r) == key && be32dec(r + 4) == 64 &&
	       be64dec(r + 8) == UINT64_MAX);
	assert(be32dec(agi + 24) == 3 && nextblock == 517);
	uint8_t *root = pages[be32dec(agi + 20)];
	assert(be16dec(root + 4) == 2 && be16dec(root + 6) == 2);
	unsigned prev = UINT32_MAX, old = 0, leaves = 0;
	for (unsigned j = 0; j < 2; j++) {
		unsigned id = be32dec(root + 2056 + 4 * j);
		uint8_t *node = pages[id];
		assert(be32dec(node + 16) == be32dec(root + 16 + 4 * j));
		assert(be32dec(node + 8) == (j ? be32dec(root + 2056) : UINT32_MAX));
		assert(be32dec(node + 12) == (j ? UINT32_MAX : be32dec(root + 2060)));
		assert(be16dec(node + 6) == 255 + j);
		for (unsigned k = 0; k < 255 + j; k++) {
			unsigned child = be32dec(node + 2056 + 4 * k);
			uint8_t *leaf = pages[child];
			assert(be32dec(leaf + 16) == be32dec(node + 16 + 4 * k));
			assert(be32dec(leaf + 8) == prev);
			if (prev != UINT32_MAX)
				assert(be32dec(pages[prev] + 12) == child);
			prev = child;
			leaves++;
			for (unsigned i = 0; i < be16dec(leaf + 6); i++) {
				uint8_t *item = leaf + 16 + 16 * i;
				if (item == r)
					assert(old == position);
				else {
					assert(be32dec(item) == FIRST + 128 * old);
					old++;
				}
			}
		}
	}
	assert(old == 510 * 255 && leaves == 511 &&
	       be32dec(pages[prev] + 12) == UINT32_MAX);
	be32enc(agi + 16, (old + 1) * 64);
	be32enc(agi + 28, 64);
	tx.count = 0;
	uint8_t *found = NULL;
	assert(v4_ib_free_record(&tx, AG, agi, &found) == 0 && found == r &&
	       tx.count == 1);
	tx.count = 0;
	found = NULL;
	assert(v4_ib_hint_record(&tx, AG, agi, key, &found) == 0 &&
	       found == r && tx.count == 1);
	/* An exhausted/invalidated advisory key must not hide free
	 * records elsewhere. The original scan remains available. */
	tx.count = 0;
	found = NULL;
	unsigned stale = position < 255 * 255 ? FIRST + 128 * (510 * 255 - 1) : FIRST;
	assert(v4_ib_hint_record(&tx, AG, agi, stale, &found) == ENOENT &&
	       tx.count == 0 && found == NULL);
	assert(v4_ib_free_record(&tx, AG, agi, &found) == 0 && found == r);
	printf("position %u: three levels, %u leaves, %u records verified; hint/fallback PASS\n",
	       position, leaves, old + 1);
}

/*
 * Model the user's 78,128,768 initialized V4 inodes in AG0. This test
 * constructs only INOBT metadata in memory, not 78 million disk inodes.
 * Pack three levels with legal occupancies, put the sole free inode in
 * the last leaf and verify that the advisory lookup retains only that
 * leaf. This intentionally represents a near-exhausted allocation
 * workload rather than the reported 19 million free inodes in AG0.
 */
static void
check_production_scale(void)
{
	const unsigned initialized_inodes = 78128768;
	const unsigned chunks = initialized_inodes / 64;
	const unsigned leaves = (chunks + V4_IB_LEAF - 1) / V4_IB_LEAF;
	const unsigned internal_nodes = (leaves + V4_IB_NODE - 1) / V4_IB_NODE;
	const unsigned root_block = 3, first_internal = 4;
	const unsigned first_leaf = first_internal + internal_nodes;
	/* Use sixteen 256-byte inodes per 4 KiB block for this model.
	 * The harness's synthetic AG identity is otherwise immaterial. */
	unsigned saved_inode_block_log = fs.inoplog;
	fs.inoplog = 4;
	memset(pages, 0, sizeof pages);
	memset(agi, 0, sizeof agi);
	nextblock = first_leaf + leaves;
	assert(nextblock < PAGE_CAPACITY);
	be32enc(agi + 16, initialized_inodes);
	be32enc(agi + 20, root_block);
	be32enc(agi + 24, 3);
	be32enc(agi + 28, 1);
	uint8_t *root = pages[root_block];
	be32enc(root, V4_IB_MAGIC);
	be16enc(root + 4, 2);
	be16enc(root + 6, internal_nodes);
	be64enc(root + 8, UINT64_MAX);
	unsigned placed_chunks = 0, placed_leaves = 0;
	uint8_t *last_record = NULL;
	for (unsigned node_index = 0; node_index < internal_nodes; node_index++) {
		unsigned node_block = first_internal + node_index;
		unsigned children = leaves / internal_nodes +
		    (node_index < leaves % internal_nodes);
		assert(children >= V4_IB_NODE / 2 && children <= V4_IB_NODE);
		uint8_t *node = pages[node_block];
		be32enc(root + 16 + 4 * node_index, FIRST + 128 * placed_chunks);
		be32enc(root + V4_IB_PTR + 4 * node_index, node_block);
		be32enc(node, V4_IB_MAGIC);
		be16enc(node + 4, 1);
		be16enc(node + 6, children);
		be32enc(node + 8, node_index ? node_block - 1 : UINT32_MAX);
		be32enc(node + 12, node_index + 1 == internal_nodes ?
		    UINT32_MAX : node_block + 1);
		for (unsigned child = 0; child < children; child++) {
			unsigned leaf_block = first_leaf + placed_leaves;
			unsigned records = chunks / leaves + (placed_leaves < chunks % leaves);
			assert(records >= V4_IB_LEAF / 2 && records <= V4_IB_LEAF);
			uint8_t *leaf = pages[leaf_block];
			be32enc(node + 16 + 4 * child, FIRST + 128 * placed_chunks);
			be32enc(node + V4_IB_PTR + 4 * child, leaf_block);
			be32enc(leaf, V4_IB_MAGIC);
			be16enc(leaf + 6, records);
			be32enc(leaf + 8, placed_leaves ? leaf_block - 1 : UINT32_MAX);
			be32enc(leaf + 12, placed_leaves + 1 == leaves ?
			    UINT32_MAX : leaf_block + 1);
			for (unsigned record = 0; record < records; record++) {
				last_record = leaf + 16 + 16 * record;
				be32enc(last_record, FIRST + 128 * placed_chunks++);
			}
			placed_leaves++;
		}
	}
	assert(placed_chunks == chunks && placed_leaves == leaves && last_record);
	be32enc(last_record + 4, 1);
	be64enc(last_record + 8, 1ULL << 63);
	struct v4_tx transaction = {.fs = &fs};
	uint8_t *found = NULL;
	page_reads = 0;
	assert(v4_ib_hint_record(&transaction, AG, agi, be32dec(last_record),
	    &found) == 0 && found == last_record && transaction.count == 1);
	assert(page_reads == 3);
	unsigned hint_reads = page_reads;
	transaction.count = 0;
	found = NULL;
	page_reads = 0;
	assert(v4_ib_hint_record(&transaction, AG, agi, FIRST, &found) == ENOENT &&
	    !transaction.count && !found);
	assert(v4_ib_free_record(&transaction, AG, agi, &found) == 0 &&
	    found == last_record && transaction.count == 1);
	printf("Production-scale INOBT model: %u inode slots, %u chunks, %u leaves, "
	    "%u internal children; hint %u node reads, stale hint + scan %u reads\n",
	    initialized_inodes, chunks, leaves, internal_nodes, hint_reads, page_reads);
	fs.inoplog = saved_inode_block_log;
}

int
main(void)
{
	check(0);
	check(255 * 252 + 127);
	check(255 * 255);
	check(255 * 510);
	init_tree();
	struct v4_tx tx = {.fs = &fs};
	uint8_t *r = NULL;
	assert(v4_ib_insert(&tx, AG, agi, FIRST, &r) == EIO);
	be32enc(pages[3] + 2056, 3);
	assert(v4_ib_insert(&tx, AG, agi, FIRST - 64, &r) == EIO);
	puts("Duplicate chunk and self-reference rejected");

	/* Corrupt independent copies, then exercise the read-side guards. */
	init_tree();
	tx.count = 0;
	be32enc(agi + 28, 1);
	be32enc(pages[4] + 20, 1);
	assert(v4_ib_free_record(&tx, AG, agi, &r) == EIO);
	tx.count = 0;
	be64enc(pages[4] + 24, 3);
	be32enc(pages[4] + 20, 2);
	assert(v4_ib_free_record(&tx, AG, agi, &r) == EIO);
	tx.count = 0;
	be32enc(pages[4] + 20, 0);
	be64enc(pages[4] + 24, 0);
	be32enc(pages[5] + 8, UINT32_MAX);
	assert(v4_ib_free_record(&tx, AG, agi, &r) == EIO);
	tx.count = 0;
	be32enc(pages[5] + 8, 4);
	be32enc(pages[3] + 16, FIRST - 64);
	assert(v4_ib_free_record(&tx, AG, agi, &r) == EIO);
	tx.count = 0;
	be32enc(pages[3] + 16, FIRST);
	assert(v4_ib_free_record(&tx, AG, agi, &r) == EIO);
	puts("Bitmap, AGI count, back link, low key and missing free inode rejected");
	check_production_scale();
	return 0;
}
