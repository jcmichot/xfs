/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Conservative internal log check. Only version 2 log records with a single
 * header sector or an extended cycle array are supported. Require a clean
 * unmount. Scan in bounded chunks and retain the greatest matching physical
 * LSN, including after wrap.
 */
static int log_check(struct volume *fs)
{
	uint64_t base;
	if (physical(fs, fs->logstart, &base) || !fs->logblocks ||
	    fs->logblocks > 524288 || fs->logblocks > fs->blocks - base)
		return EINVAL;
	uint64_t maxlsn = 0;
	uint32_t sectors = fs->logblocks * (fs->bs / 512);
	uint8_t header[512] = {0};
	/* The newest cycle must form a prefix, followed by sectors from
	 * the immediately preceding cycle (zero for a freshly made log).
	 * This rejects gaps, detached writes and torn tails even if an older
	 * unmount record still has a valid CRC. */
	uint32_t first_cycle = 0, boundary = sectors;
	static const uint8_t zero_sector[512] = {0};
	bool reset = false;
	for (uint32_t pos = 0; pos < sectors;) {
		unsigned size =
		    MIN((unsigned)MIN(maxphys / 512, 1024UL), sectors - pos);
		int err = 0;
		uint8_t *buf =
		    g_read_data(fs->cp, base * fs->bs + (uint64_t)pos * 512,
				size * 512, &err);
		if (!buf)
			return err ? err : EIO;
		for (unsigned j = 0; j < size; j++) {
			uint8_t *p = buf + j * 512;
			bool is_header = be32dec(p) == 0xfeedbabe;
			uint32_t cycle = be32dec(p + (is_header ? 4 : 0));
			if (pos + j == 0)
				first_cycle = cycle;
			/* xfs_db UUID regeneration initializes cycle two with a
			 * single unmount followed by zero padding to 256 KiB.
			 * Only accept that exact reset signature, never an
			 * arbitrary gap. */
			if (pos + j == 0 && is_header && first_cycle == 2 &&
			    sectors > 512 &&
			    memcmp(fs->uuid, fs->log_uuid, 16) &&
			    be64dec(p + 16) == (2ULL << 32) &&
			    be64dec(p + 24) == ((1ULL << 32) | (sectors - 2)) &&
			    be32dec(p + 12) == 512 && !be32dec(p + 32) &&
			    be32dec(p + 36) == UINT32_MAX &&
			    be32dec(p + 40) == 1 &&
			    !memcmp(p + 304, fs->log_uuid, 16))
				reset = true;
			if (reset && pos + j >= 2 && pos + j < 512 && !cycle &&
			    !memcmp(p, zero_sector, 512))
				cycle = 1;
			if (cycle != first_cycle && boundary == sectors)
				boundary = pos + j;
			if (!first_cycle ||
			    cycle != first_cycle - (boundary < sectors)) {
				g_free(buf);
				return EIO;
			}
			if (!is_header)
				continue;
			uint64_t lsn = be64dec(p + 16);
			if ((uint32_t)lsn != pos + j ||
			    (lsn >> 32) != be32dec(p + 4) ||
			    memcmp(p + 304, fs->log_uuid, 16)) {
				g_free(buf);
				return EIO;
			}
			if (lsn > maxlsn) {
				maxlsn = lsn;
				memcpy(header, p, 512);
			}
		}
		g_free(buf);
		pos += size;
	}
	uint32_t len = be32dec(header + 12), index = (uint32_t)maxlsn;
	if (!maxlsn || be32dec(header + 8) != 2 ||
	    (len > 32768 ? be32dec(header + 320) != 65536
			 : be32dec(header + 320) > 32768) ||
	    len < 512 || len > 64512 || len % 512 || len / 512 >= sectors)
		return EOPNOTSUPP;
	uint32_t end = index + (len > 32768 ? 2 : 1) + len / 512;
	uint64_t tail = be64dec(header + 24);
	fs->next = end % sectors;
	fs->prev = index;
	fs->cycle = (maxlsn >> 32) + (end >= sectors);
	fs->logbase = base;
	if ((end - 1) % sectors + 1 != boundary ||
	    (maxlsn >> 32) + (end > sectors) != first_cycle || !tail ||
	    tail > maxlsn || (uint32_t)tail >= sectors ||
	    be32dec(header + 300) != 1)
		return EIO;
	/* A noninitial unmount must point to a preceding log record. */
	uint32_t prev = be32dec(header + 36);
	bool initial =
	    maxlsn == (1ULL << 32) || (reset && maxlsn == (2ULL << 32));
	if (!initial && (prev >= sectors || prev == index))
		return EIO;
	/* Each recovery path requires explicit opt-in and must
	 * validate the complete supported transaction set before writing. */
	if (fs->recoverlinux && be32dec(header + 40) != 1)
		return linux_recover(fs, header);
	if (fs->recovercore && be32dec(header + 40) == 5 && len == 512 &&
	    tail == maxlsn)
		return replay_core(fs, header);
	if (fs->recoverlayout && tail == maxlsn && be32dec(header + 40) != 1)
		return replay_layout(fs, header);
	if (fs->recoverlayout && tail != maxlsn &&
	    (be32dec(header + 40) != 1 || len > 512))
		return replay_chain(fs, header);
	if (len > 32768 || be32dec(header + 40) != 1)
		return EBUSY;
	uint32_t want = le32dec(header + 32);
	le32enc(header + 32, 0);
	uint32_t crc = calculate_crc32c(~0U, header, 328);
	uint32_t legacy = calculate_crc32c(~0U, header, 324);
	for (unsigned j = 1; j <= len / 512; j++) {
		uint32_t sector = (index + j) % sectors;
		uint8_t *buf;
		int err = read_block(fs, base + sector / (fs->bs / 512), &buf);
		if (err)
			return err;
		uint8_t *p = buf + (sector % (fs->bs / 512)) * 512;
		bool valid = be32dec(p) == (maxlsn >> 32) + (sector < index);
		/* XLOG_CLIENT_LOG, unmount flag, little-endian unmount magic.
		 */
		if (j == 1 &&
		    (be16dec(p + 10) != 0 ||
		     (be32dec(p + 4) != 0 && be32dec(p + 4) != 8) ||
		     p[8] != 0xaa || p[9] != 0x20 || le16dec(p + 12) != 0x556e))
			valid = false;
		crc = calculate_crc32c(crc, p, 512);
		legacy = calculate_crc32c(legacy, p, 512);
		g_free(buf);
		if (!valid)
			return EBUSY;
	}
	/* mkfs.xfs creates an initial unmount record without a log CRC. */
	printf("xfs: log cycle=%u head=%u tail=%ju unmount=%u CRC=%08x\n",
	       first_cycle, boundary % sectors, (uintmax_t)tail, index, want);
	if (!want)
		return initial && be32dec(header + 36) == UINT32_MAX ? 0 : EIO;
	return want == ~crc || want == ~legacy ? 0 : EIO;
}
