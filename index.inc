/* SPDX-License-Identifier: BSD-2-Clause */
/* XFS dir2 uses byte offsets divided by eight for data pointers. The
 * hash index begins at byte 2^35, regardless of the size of the data. */
#define DA_ROOT (1U << 23)
#define DA_NODE 0x3ebe
#define DA_LEAF1 0x3df1
#define DA_LEAFN 0x3dff

static uint32_t name_hash(const struct componentname *cn)
{
	uint32_t hash = 0;
	for (unsigned i = 0; i < cn->cn_namelen; i++)
		hash =
		    ((hash << 7) | (hash >> 25)) ^ (uint8_t)cn->cn_nameptr[i];
	return hash;
}

static int index_lookup(struct volume *fs, struct node *n, struct walk *w)
{
	/* DA pointers count filesystem blocks, data pointers use units
	 * of eight bytes. Neither depends on the native FreeBSD page
	 * size. */
	uint32_t root = (1ULL << 35) / fs->bs;
	unsigned ratio = fs->dirbs / fs->bs;
	uint32_t previous = 0;
	uint64_t scanned = UINT64_MAX;
	uint32_t hash = name_hash(w->name), lbn = root;
	int expected = -1;
	atomic_add_64(&indexed, 1);
	/* A bounded traversal also covers equal hashes split across leaves. */
	for (unsigned steps = 0; steps < root / ratio; steps++) {
		if (lbn < root || lbn >= 2 * root || lbn % ratio)
			return EIO;
		uint64_t disk = 0;
		int e = 0;
		uint8_t *p = g_malloc(fs->dirbs, M_WAITOK);
		for (unsigned j = 0; j < ratio; j++) {
			uint64_t phys;
			struct line *piece;
			if ((e = map_block(fs, n, lbn + j, &phys)) || !phys ||
			    (e = pin_metadata(fs, phys, &piece, 1))) {
				g_free(p);
				return e ? e : EIO;
			}
			if (!j)
				disk = phys;
			memcpy(p + j * fs->bs, piece->data, fs->bs);
			drop_line(piece);
		}
		atomic_add_64(&index_blocks, 1);
		unsigned magic = be16dec(p + 8), count = be16dec(p + 56);
		if ((previous && be32dec(p + 4) != previous) ||
		    !valid_crc(p, fs->dirbs, 12) ||
		    be64dec(p + 16) != disk * (fs->bs / 512) ||
		    memcmp(p + 32, fs->uuid, 16) || be64dec(p + 48) != n->ino ||
		    !count || count > (fs->dirbs - 64) / 8) {
			g_free(p);
			return EIO;
		}
		unsigned lo = 0, hi = count;
		while (lo < hi) {
			unsigned mid = lo + (hi - lo) / 2;
			if (be32dec(p + 64 + mid * 8) < hash)
				lo = mid + 1;
			else
				hi = mid;
		}
		if (magic == DA_NODE) {
			int level = be16dec(p + 58);
			if (level < 1 || level > 8 ||
			    (expected >= 0 && expected != level)) {
				g_free(p);
				return EIO;
			}
			if (lo == count) {
				g_free(p);
				return 0;
			}
			expected = level - 1;
			lbn = be32dec(p + 68 + lo * 8);
			g_free(p);
			continue;
		}
		if (expected > 0 || (magic != DA_LEAF1 && magic != DA_LEAFN)) {
			g_free(p);
			return EIO;
		}
		for (; lo < count; lo++) {
			if (be32dec(p + 64 + lo * 8) != hash)
				break;
			uint32_t addr = be32dec(p + 68 + lo * 8);
			if (!addr)
				continue; /* stale leaf record */
			uint64_t byte = (uint64_t)addr * 8;
			if (byte >= n->size || byte % fs->dirbs < 64) {
				g_free(p);
				return EIO;
			}
			/* Verify the full name in the referenced, CRC-checked
			 * data block. */
			/* data_dir searches the entire block. Equal hashes
			 * often refer to adjacent records on the same page. */
			if (scanned == byte / fs->dirbs)
				continue;
			scanned = byte / fs->dirbs;
			e = data_dir(fs, n, w, scanned);
			if (e || w->found) {
				g_free(p);
				return e;
			}
		}
		uint32_t next = be32dec(p);
		bool follow = magic == DA_LEAFN && next && lo == count &&
			      be32dec(p + 64 + (count - 1) * 8) == hash;
		g_free(p);
		if (!follow)
			return 0;
		previous = lbn;
		expected = 0;
		lbn = next;
	}
	return EIO;
}
