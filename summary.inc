/* SPDX-License-Identifier: BSD-2-Clause
 * Allocate the summary before its first entry. If the second transaction
 * fails, accept only an authenticated, still empty reservation on retry. */
static int reserve_summary(struct volume *fs, struct node *n, unsigned pages)
{
	unsigned db = FREE_DB + pages / DA_BESTS;
	uint64_t disk;
	int e = map_block(fs, n, db, &disk);
	if (e)
		return e;
	if (disk)
		return EEXIST;
	struct da_reservation *r;
	uint8_t *ip = NULL;
	e = reserve_start(fs, n, db, 1, &r, &ip, &disk);
	if (!e) {
		uint8_t *p = reserve_page(r, disk, 0x6000)->p;
		be32enc(p, DIR_FREE);
		be64enc(p + 8, disk * 8);
		memcpy(p + 24, fs->uuid, 16);
		be64enc(p + 40, n->ino);
		be32enc(p + 48, pages);
	}
	return reserve_finish(fs, n, r, ip, e);
}
