/* SPDX-License-Identifier: BSD-2-Clause
 * Split only between complete operations. All records retain one transaction
 * ID and the initial tail LSN. Preflight the complete ring footprint before
 * the first write. The only commit operation belongs to the last record. */
#define CHAIN_MAX (256U * 1024)
#ifdef XFS_TEST_CHAIN
#define CHAIN_PAYLOAD 6144U
#else
#define CHAIN_PAYLOAD 31744U
#endif
static int chain_emit(struct volume *fs, const uint8_t *stream, unsigned bytes,
		      unsigned ops, uint32_t tid)
{
	unsigned sectors = fs->logblocks * 8, pos = fs->next, cycle = fs->cycle,
		 prev = fs->prev;
	uint64_t tail = ((uint64_t)cycle << 32) | pos;
	if (!cycle || cycle >= 0xfeedbabd || pos >= sectors ||
	    bytes > CHAIN_MAX)
		return ENOSPC;
	unsigned consumed = 0, total = 0;
	uint8_t *raw = g_malloc(CHAIN_MAX, M_WAITOK | M_ZERO);
	int e = ENOSPC;
	while (consumed < bytes) {
		unsigned start = consumed, count = 0;
		while (consumed < bytes) {
			const uint8_t *op = stream + consumed;
			if (bytes - consumed < 12 || be32dec(op) != tid ||
			    be32dec(op + 4) > bytes - consumed - 12)
				goto done;
			unsigned step = 12 + be32dec(op + 4);
			if (consumed - start + step > CHAIN_PAYLOAD)
				break;
			consumed += step;
			count++;
		}
		unsigned len = roundup2(consumed - start, 512);
		if (!count || count > ops || total + 512 + len > CHAIN_MAX)
			goto done;
		ops -= count;
		uint8_t *h = raw + total, *d = h + 512;
		memcpy(d, stream + start, consumed - start);
		be32enc(h, 0xfeedbabe);
		be32enc(h + 4, cycle);
		be32enc(h + 8, 2);
		be32enc(h + 12, len);
		be64enc(h + 16, ((uint64_t)cycle << 32) | pos);
		be64enc(h + 24, tail);
		be32enc(h + 36, prev);
		be32enc(h + 40, count);
		be32enc(h + 300, 1);
		memcpy(h + 304, fs->log_uuid, 16);
		be32enc(h + 320, 32768);
		for (unsigned j = 0; j < len / 512; j++) {
			memcpy(h + 44 + j * 4, d + j * 512, 4);
			be32enc(d + j * 512, cycle + (pos + 1 + j >= sectors));
		}
		uint32_t crc = calculate_crc32c(~0U, h, 328);
		le32enc(h + 32, ~calculate_crc32c(crc, d, len));
		total += 512 + len;
		prev = pos;
		pos = (pos + 1 + len / 512) % sectors;
		cycle += pos <= prev;
	}
	if (ops || total / 512 + 2 >= sectors)
		goto done;
	if (fs->replay) {
		if (!fs->chain || total != fs->chain_bytes ||
		    memcmp(raw, fs->chain, total)) {
			e = EIO;
			goto done;
		}
	} else {
		e = g_io_flush(fs->cp);
		for (unsigned off = 0; !e && off < total;) {
			unsigned sector = (fs->next + off / 512) % sectors;
			unsigned size = MIN(512 + be32dec(raw + off + 12),
					    (sectors - sector) * 512);
			unsigned rec = 512 + be32dec(raw + off + 12);
			e = g_write_data(
			    fs->cp, fs->logbase * BS + (uint64_t)sector * 512,
			    raw + off, size);
			if (!e && size < rec)
				e = g_write_data(fs->cp, fs->logbase * BS,
						 raw + off + size, rec - size);
			if (!e)
				e = g_io_flush(fs->cp);
			off += rec;
		}
		if (e)
			goto done;
		fs->logged = true;
	}
	fs->next = pos;
	fs->cycle = cycle;
	fs->prev = prev;
#ifdef XFS_TEST_PARTIAL
	e = 0;
#else
	e = fs->stop_after ? EIO : 0;
#endif
done:
	g_free(raw);
	return e;
}
