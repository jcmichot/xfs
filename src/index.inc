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
	uint32_t previous = 0, expected_high = 0;
	bool verify_high = false;
	/* V4 stores the count and entries in the smaller legacy header;
	 * unlike V5, there are no CRC, UUID or owner fields. */
	unsigned header = fs->v4 ? 16 : 64;
	unsigned count_offset = fs->v4 ? 12 : 56;
	unsigned node_magic = fs->v4 ? 0xfebe : DA_NODE;
	unsigned leaf1_magic = fs->v4 ? 0xd2f1 : DA_LEAF1;
	unsigned leafn_magic = fs->v4 ? 0xd2ff : DA_LEAFN;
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
		unsigned magic = be16dec(p + 8), count = be16dec(p + count_offset);
		if ((previous && be32dec(p + 4) != previous) ||
		    (!fs->v4 && (!valid_crc(p, fs->dirbs, 12) ||
		    be64dec(p + 16) != disk * (fs->bs / 512) ||
		    memcmp(p + 32, fs->uuid, 16) || be64dec(p + 48) != n->ino)) ||
		    !count || count > (fs->dirbs - header) / 8) {
			g_free(p);
			return EIO;
		}
		if (fs->v4) {
			/* Legacy metadata has no checksum. Reject a misrouted child,
			 * invalid root links, or unordered keys before searching. */
			if ((lbn == root && be64dec(p)) ||
			    (verify_high && be32dec(p + header + 8 * (count - 1)) != expected_high)) {
				g_free(p);
				return EIO;
			}
			for (unsigned slot = 1; slot < count; slot++) {
				if (be32dec(p + header + 8 * slot) < be32dec(p + header + 8 * (slot - 1))) {
					g_free(p);
					return EIO;
				}
			}
		}
		unsigned lo = 0, hi = count;
		while (lo < hi) {
			unsigned mid = lo + (hi - lo) / 2;
			if (be32dec(p + header + mid * 8) < hash)
				lo = mid + 1;
			else
				hi = mid;
		}
		if (magic == node_magic) {
			int level = be16dec(p + count_offset + 2);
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
			expected_high = be32dec(p + header + lo * 8);
			verify_high = true;
			lbn = be32dec(p + header + 4 + lo * 8);
			if (lbn <= root || lbn >= 2 * root) {
				g_free(p);
				return EIO;
			}
			g_free(p);
			continue;
		}
		if (expected > 0 || (magic != leaf1_magic && magic != leafn_magic)) {
			g_free(p);
			return EIO;
		}
		for (; lo < count; lo++) {
			if (be32dec(p + header + lo * 8) != hash)
				break;
			uint32_t addr = be32dec(p + header + 4 + lo * 8);
			if (!addr)
				continue; /* stale leaf record */
			uint64_t byte = (uint64_t)addr * 8;
			if (byte >= n->size || byte % fs->dirbs < header) {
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
				if (!e)
					w->found_db = scanned;
				g_free(p);
				return e;
			}
		}
		uint32_t next = be32dec(p);
		bool follow = magic == leafn_magic && next && lo == count &&
			      be32dec(p + header + (count - 1) * 8) == hash;
		g_free(p);
		if (!follow)
			return 0;
		if (next == lbn || next <= root || next >= 2 * root)
			return EIO;
		previous = lbn;
		verify_high = false;
		expected = 0;
		lbn = next;
	}
	return EIO;
}
