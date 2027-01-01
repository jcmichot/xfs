/* SPDX-License-Identifier: BSD-2-Clause */
/* One complete v2 log record, no continuation.
 * Unmodified fork bytes stay in the home inode. The item logs its core
 * in little-endian Linux format. Operation headers are big endian. */
static uint8_t *
xw_op(uint8_t *p, uint32_t tid, unsigned len, unsigned flags)
{
	be32enc(p, tid);
	be32enc(p + 4, len);
	p[8] = flags == 32 ? 0xaa : 0x69;
	p[9] = flags;
	return p + 12;
}
static void
xw_core(uint8_t *dst, const uint8_t *src)
{
	/* V3 bigtime + nrext64 only. There is no data fork in this item. */
	static const uint8_t words[] = {0, 2, 6, 20, 22, 80, 88, 90};
	static const uint8_t dwords[] = {8, 12, 16, 72, 76, 84, 92, 96};
	static const uint8_t qwords[] = {24,  32,  40,	48,  56,  64, 104,
					 112, 120, 128, 136, 144, 152};
	memcpy(dst, src, 176);
	for (unsigned i = 0; i < nitems(words); i++)
		le16enc(dst + words[i], be16dec(src + words[i]));
	for (unsigned i = 0; i < nitems(dwords); i++)
		le32enc(dst + dwords[i], be32dec(src + dwords[i]));
	for (unsigned i = 0; i < nitems(qwords); i++)
		le64enc(dst + qwords[i], be64dec(src + qwords[i]));
	le32enc(dst + 100, 0);
}
/* Metadata-only updates must not change the inode type, allocation,
 * attribute fork, or set-ID bits. Only a live, tracked orphan may use
 * the descriptor exception; recovery must not assume a live vnode. */
static bool
metadata_inode(struct volume *fs, const uint8_t *ip, uint64_t ino,
    bool allow_unlinked)
{
	unsigned type = be16dec(ip + 2) & S_IFMT;
	return ip[4] == 3 && be64dec(ip + 120) == 24 &&
	    !be16dec(ip + 90) && !(be16dec(ip + 2) & 06000) &&
	    (!ip[82] || (ip[83] == EXTENTS && !be32dec(ip + 76) &&
	    ip[82] <= (512 - CORE) / 8)) &&
	    ((type == S_IFREG && namespace_inode(fs, ino) &&
	    (be32dec(ip + 16) > 0 || allow_unlinked) &&
	    (ip[5] == EXTENTS || ip[5] == BTREE)) ||
	    (type == S_IFLNK && namespace_inode(fs, ino) && be32dec(ip + 16) > 0 &&
	    (ip[5] == LOCAL || ip[5] == EXTENTS)) ||
	    (type == S_IFDIR && (ino == fs->root || namespace_inode(fs, ino)) &&
	    be32dec(ip + 16) >= 2 &&
	    (ip[5] == LOCAL || ip[5] == EXTENTS || ip[5] == BTREE)));
}

/* XFS bigtime stores unsigned nanoseconds since 1901-12-13.
 * Use the Linux-compatible upper bound, rounded down to whole seconds. */
static int
metadata_time(const struct timespec *t, uint64_t *stamp)
{
	if (t->tv_nsec < 0 || t->tv_nsec >= 1000000000)
		return EINVAL;
	if (t->tv_sec < INT32_MIN || t->tv_sec > 16299260424LL)
		return EOVERFLOW;
	*stamp = (uint64_t)(t->tv_sec - (int64_t)INT32_MIN) *
	    1000000000ULL + t->tv_nsec;
	return 0;
}

#define XW_META_TID 0x16000000U

/* Shared encoder: recovery verifies the complete canonical bytes. */
static void
xw_encode(struct volume *fs, uint8_t *inode, uint64_t block, uint8_t *h,
	  uint32_t pos, uint32_t cycle, uint32_t prev, bool metadata)
{
	uint32_t tid = (metadata ? XW_META_TID : 0x09000000U) + pos;

	uint8_t *data = h + 512;
	memset(h, 0, 1024);
	be32enc(h, 0xfeedbabe);
	be32enc(h + 4, cycle);
	be32enc(h + 8, 2);
	be32enc(h + 12, 512);
	uint64_t lsn = ((uint64_t)cycle << 32) | pos;
	be64enc(h + 16, lsn);
	be64enc(h + 24, lsn);
	be32enc(h + 36, prev);
	be32enc(h + 40, inode ? 5 : 1);
	be32enc(h + 300, 1);
	memcpy(h + 304, fs->log_uuid, 16);
	be32enc(h + 320, 32768);
	if (inode) {
		uint8_t *p = xw_op(data, tid, 0, 1);
		p = xw_op(p, tid, 16, 0);
		memcpy(p, "NART", 4);
		le32enc(p + 4, 40);
		le32enc(p + 8, tid);
		le32enc(p + 12, 2);
		p = xw_op(p + 16, tid, 56, 0);
		le16enc(p, 0x123b);
		le16enc(p + 2, 2);
		le32enc(p + 4, 1);
		uint64_t ino = be64dec(inode + 152);
		le64enc(p + 16, ino);
		le64enc(p + 40, inode_log_sector(ino, block));
		le32enc(p + 48, 32);
		le32enc(p + 52, (ino % 32) * 512);
		p = xw_op(p + 56, tid, 176, 0);
		xw_core(p, inode);
		xw_op(p + 176, tid, 0, 2);
	} else {
		uint8_t *p = xw_op(data, tid, 0, 32);
		le16enc(p, 0x556e);
	}
	memcpy(h + 44, data, 4);
	be32enc(data, cycle + (pos + 1 == fs->logblocks * 8));
	uint32_t crc = calculate_crc32c(~0U, h, 328);
	le32enc(h + 32, ~calculate_crc32c(crc, data, 512));
}
static int
xw_record_kind(struct volume *fs, uint8_t *inode, uint64_t block, bool metadata)
{
	uint32_t sectors = fs->logblocks * 8, pos = fs->next;
	if (!fs->cycle || fs->cycle >= 0xfeedbabd || pos >= sectors)
		return ENOSPC;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | pos;
	uint8_t *h = g_malloc(1024, M_WAITOK);
	xw_encode(fs, inode, block, h, pos, fs->cycle, fs->prev, metadata);
	/* Previous home update and current data must precede tail advancement.
	 * The new COMMIT must be persistent before changing the home inode. */
	int e = g_io_flush(fs->cp);
	if (!e)
		e = g_write_data(fs->cp, fs->logbase * BS + (uint64_t)pos * 512,
				 h, pos + 1 == sectors ? 512 : 1024);
	if (!e && pos + 1 == sectors)
		e = g_write_data(fs->cp, fs->logbase * BS, h + 512, 512);
	if (!e)
		e = g_io_flush(fs->cp);
	g_free(h);
	if (!e) {
		fs->logged = true;
		fs->prev = pos;
		fs->next = (pos + 2) % sectors;
		fs->cycle += pos + 2 >= sectors;
		if (inode) {
			be64enc(inode + 112, lsn);
			if (fs->stop_after) {
				printf("xfs: test stop at durable COMMIT, "
				       "inode %ju timestamp %ju\n",
				       (uintmax_t)be64dec(inode + 152),
				       (uintmax_t)be64dec(inode + 40));
				return EIO;
			}
		}
	}
	return e;
}
static int
xw_record(struct volume *fs, uint8_t *inode, uint64_t block)
{
	return xw_record_kind(fs, inode, block, false);
}

/* Replay only a canonical single-inode transaction. Compare the reconstructed
 * image, including CRC and COMMIT, before submitting any writes. */
static int
replay_core(struct volume *fs, const uint8_t *header)
{
	uint32_t pos = be32dec(header + 20), cycle = be32dec(header + 4);
	uint64_t lsn = be64dec(header + 16), block;
	int e = 0;
	uint8_t *data =
	    g_read_data(fs->cp,
			fs->logbase * BS +
			    (uint64_t)((pos + 1) % (fs->logblocks * 8)) * 512,
			512, &e);
	if (!data)
		return e ? e : EIO;
	const uint8_t *core = data + 120;
	uint64_t ino = le64dec(data + 68);
	bool metadata = be32dec(header + 44) == XW_META_TID + pos;
	uint8_t *page = NULL, *expected = g_malloc(1024, M_WAITOK);
	e = EIO;
	if ((!metadata && (!namespace_inode(fs, ino) || ino / 8 >= fs->agsize)) ||
	    physical(fs, ino >> 3, &block) ||
	    owner_check(fs, block, 1, (uint64_t)-7, 0) ||
	    read_block(fs, block, &page))
		goto out;
	uint8_t *p = page + (ino % 8) * 512;
	if (!valid_crc(p, 512, 100) || be64dec(p + 152) != ino ||
	    memcmp(p + 160, fs->uuid, 16) ||
	    be64dec(p + 112) > lsn ||
	    (metadata ? !metadata_inode(fs, p, ino, false) :
	    ((be16dec(p + 2) & S_IFMT) != S_IFREG || p[5] != EXTENTS ||
	    p[82] || !be32dec(p + 16) ||
	    be64dec(p + 24) > (512 - CORE) / 16 ||
	    (be64dec(p + 120) & 24) != 24)))
		goto out;
	uint64_t size = le64dec(core + 56), old = be64dec(p + 56);
	bool applied = be64dec(p + 112) == lsn;
	if (!applied && metadata) {
		uint16_t mode = le16dec(core + 2);
		if ((mode & S_IFMT) != (be16dec(p + 2) & S_IFMT) ||
		    (mode & 06000) || be64dec(p + 104) == UINT64_MAX)
			goto out;
		/* Reconstruct only allowed fields. Full canonical comparison
		 * below rejects changes to any other core field. */
		be16enc(p + 2, mode);
		be32enc(p + 8, le32dec(core + 8));
		be32enc(p + 12, le32dec(core + 12));
		static const unsigned times[] = {32, 40, 48, 144};
		for (unsigned i = 0; i < nitems(times); i++)
			be64enc(p + times[i], le64dec(core + times[i]));
		be64enc(p + 104, be64dec(p + 104) + 1);
	} else if (!applied) {
		if (old > INT64_MAX || size > (1ULL << 40) || size < old)
			goto out;
		/* Growth may reveal only a trailing hole or the old EOF
		 * block, whose data was flushed before COMMIT. */
		for (unsigned i = 0; i < be64dec(p + 24); i++) {
			uint8_t *ex = p + CORE + 16 * i;
			uint64_t start = be64dec(ex),
				 len = be64dec(ex + 8) & 0x1fffff;
			if (start >> 63 ||
			    (start >> 9) + len > howmany(old, BS))
				goto out;
		}
		be64enc(p + 56, size);
		be64enc(p + 40, le64dec(core + 40));
		be64enc(p + 48, le64dec(core + 40));
		be64enc(p + 104, be64dec(p + 104) + 1);
	} else {
		/* The log holds the previous home LSN; normalize for
		 * comparison. */
		be64enc(p + 112, le64dec(core + 112));
	}
	xw_encode(fs, p, block, expected, pos, cycle, be32dec(header + 36),
	    metadata);
	if (memcmp(expected, header, 512) || memcmp(expected + 512, data, 512))
		goto out;
	if (!applied) {
		be64enc(p + 112, lsn);
		le32enc(p + 100, 0);
		le32enc(p + 100, ~calculate_crc32c(~0U, p, 512));
		e = g_write_data(fs->cp, block * BS, page, BS);
		if (e)
			goto out;
	}
	e = xw_record(fs, NULL, 0);
	if (!e) {
		fs->logged = false;
		printf("xfs: recovered inode %ju size %ju applied=%d\n",
		       (uintmax_t)ino, (uintmax_t)size, applied);
	}
out:
	if (page)
		g_free(page);
	g_free(expected);
	g_free(data);
	return e;
}
