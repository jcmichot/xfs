/* SPDX-License-Identifier: BSD-2-Clause */
/* Grow a dense prefix with a trailing hole. Do not expose old bytes
 * beyond the previous EOF, including after a partial block shrink. */
static int
resize_hole(struct volume *fs, struct node *n, uint64_t size)
{
	uint64_t block, old = n->size;
	int e = physical(fs, n->ino >> 3, &block);
	if (e || owner_check(fs, block, 1, (uint64_t)-7, 0))
		return EIO;
	if (size > old && old % BS) {
		uint64_t disk;
		if (map_block(fs, n, old / BS, &disk))
			return EIO;
		if (disk) {
			if (owner_check(fs, disk, 1, n->ino, old / BS))
				return EIO;
			uint8_t *page;
			if ((e = read_block(fs, disk, &page)))
				return e;
			memset(page + old % BS, 0, BS - old % BS);
			e = g_write_data(fs->cp, disk * BS, page, BS);
			g_free(page);
			if (e)
				return e;
		}
	}
	n->size = size;
	nanotime(&n->pending_time);
	e = update_times(fs, n, block);
	if (e)
		n->size = old;
	return e;
}

/* Return the end of the last initialized mapping, including holes. */
static uint64_t
mapped_end(struct node *n)
{
	if (!n->count)
		return 0;
	uint8_t *last = n->data + CORE + 16 * (n->count - 1);
	return ((be64dec(last) >> 9) + (be64dec(last + 8) & 0x1fffff)) * BS;
}
