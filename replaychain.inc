/* SPDX-License-Identifier: BSD-2-Clause
 * Accept only a bounded chain with a single transaction and no split
 * operation. Canonical regeneration verifies every byte before home I/O.
 * This parser never uses a logged block number as a write destination. */
static int replay_chain(struct volume *fs, const uint8_t *last)
{
	uint64_t tail = be64dec(last + 24), head = be64dec(last + 16);
	unsigned sectors = fs->logblocks * 8, start = tail, cycle = tail >> 32;
	unsigned total = ((fs->next + sectors - start) % sectors) * 512;
	if (!cycle || start >= sectors || total < 2048 || total > CHAIN_MAX)
		return EBUSY;
	uint8_t *raw = g_malloc(total, M_WAITOK),
		*data = g_malloc(total, M_WAITOK);
	unsigned used = 0, ops = 0, tid = 0, prev = 0;
	int e = EIO;
	for (unsigned off = 0; off < total;) {
		unsigned sector = (start + off / 512) % sectors;
		unsigned size =
		    MIN(32768U, MIN(total - off, (sectors - sector) * 512));
		int err = 0;
		uint8_t *p = g_read_data(
		    fs->cp, fs->logbase * BS + (uint64_t)sector * 512, size,
		    &err);
		if (!p)
			goto out;
		memcpy(raw + off, p, size);
		g_free(p);
		off += size;
	}
	for (unsigned off = 0; off < total;) {
		uint8_t *h = raw + off, *d = h + 512;
		unsigned pos = (start + off / 512) % sectors;
		unsigned len = be32dec(h + 12), nr = be32dec(h + 40);
		if (len < 512 || len > 31744 || len % 512 ||
		    len + 512 > total - off || !nr || nr > 512 - ops ||
		    be32dec(h) != 0xfeedbabe || be32dec(h + 8) != 2 ||
		    be64dec(h + 24) != tail ||
		    be64dec(h + 16) !=
			(((uint64_t)(cycle + (pos < start)) << 32) | pos) ||
		    (off && be32dec(h + 36) != prev) ||
		    memcmp(h + 304, fs->log_uuid, 16))
			goto out;
		bool final = off + 512 + len == total;
		if (final && (be64dec(h + 16) != head || memcmp(h, last, 512)))
			goto out;
		unsigned begin = used;
		memcpy(data + used, d, len);
		for (unsigned j = 0; j < len / 512; j++)
			memcpy(data + used + j * 512, h + 44 + 4 * j, 4);
		for (unsigned j = 0; j < nr; j++) {
			uint8_t *op = data + used;
			if (begin + len - used < 12)
				goto out;
			unsigned size = be32dec(op + 4);
			if (!ops)
				tid = be32dec(op);
			if (size > begin + len - used - 12 ||
			    be32dec(op) != tid || op[8] != 0x69 ||
			    op[9] != (!ops		     ? 1
				      : final && j + 1 == nr ? 2
							     : 0))
				goto out;
			used += 12 + size;
			ops++;
		}
		prev = pos;
		off += len + 512;
	}
	if (used < 512 || ops < 19 || ops > 80)
		goto out;
	fs->chain = raw;
	fs->chain_bytes = total;
	fs->decoded = data;
	fs->decoded_bytes = used;
	fs->chain_ops = ops;
	e = replay_layout(fs, raw);
	fs->decoded = NULL;
	fs->chain = NULL;
	if (!e)
		printf(
		    "xfs: replayed linked records, %u operations, %u bytes\n",
		    ops, used);
out:
	g_free(raw);
	g_free(data);
	return e;
}
