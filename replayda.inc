/* SPDX-License-Identifier: BSD-2-Clause
 * A reservation is an independent transaction. Use the log only to
 * identify the candidate path and timestamp. layout_commit reconstructs
 * the entire record and finish_transaction compares it byte for byte
 * before writing any home block. Reject ambiguous checkpoints. */
static int replay_reservation(struct volume *fs, struct node *n,
			      const uint8_t *d, unsigned len, unsigned ops)
{
	if (!large_dir(n) || len < BS || ops < 19 || ops > 80 ||
	    n->ino > UINT32_MAX)
		return EOPNOTSUPP;
	uint64_t size = le64dec(d + 176);
	if (size == n->size + BS) {
		unsigned off = 0;
		const uint8_t *summary = NULL;
		for (unsigned i = 0; i < ops; i++) {
			if (off > len || len - off < 12)
				return EIO;
			unsigned bytes = be32dec(d + off + 4);
			off += 12;
			if (bytes > len - off)
				return EIO;
			if (bytes == BS && be32dec(d + off) == DIR_FREE &&
			    be64dec(d + off + 40) == n->ino) {
				if (summary)
					return EIO;
				summary = d + off;
			}
			off += bytes;
		}
		fs->replay_summary = summary;
		int e = reserve_data(fs, n, UINT32_MAX);
		fs->replay_summary = NULL;
		return e;
	}
	if (size != n->size)
		return EOPNOTSUPP;
	/* The first logged DA page of a split is the left half. Its high
	 * key selects the original path unless the hash straddles a boundary.
	 * The final comparison rejects a different choice under a collision. */
	unsigned off = 0;
	for (unsigned i = 0; i < ops; i++) {
		if (off > len || len - off < 12)
			return EIO;
		unsigned bytes = be32dec(d + off + 4);
		off += 12;
		if (bytes > len - off)
			return EIO;
		const uint8_t *p = d + off;
		off += bytes;
		if (bytes == BS && be32dec(p) == DIR_FREE && n->size &&
		    !(n->size % (BS * DA_BESTS)) &&
		    be32dec(p + 48) == n->size / BS && !be32dec(p + 52) &&
		    !be32dec(p + 56) && be64dec(p + 40) == n->ino)
			return reserve_summary(fs, n, n->size / BS);
		if (bytes != BS || be64dec(p + 48) != n->ino ||
		    memcmp(p + 32, fs->uuid, 16))
			continue;
		unsigned magic = be16dec(p + 8);
		if (magic != DA_NODE && magic != DA_LEAFN)
			continue;
		unsigned level = magic == DA_NODE ? be16dec(p + 58) : 0;
		if (level > 8 || be16dec(p + 56) != MAX_CHILD / 2)
			return EIO;
		unsigned key = be32dec(p + 56 + 8 * (MAX_CHILD / 2));
		struct da_route path = {0};
		uint64_t disk;
		uint8_t *root;
		int e = large_page(fs, n, DA_ROOT, &disk, &root);
		if (e)
			return e;
		if (!valid_crc(root, BS, 12) ||
		    be64dec(root + 16) != disk * 8 ||
		    memcmp(root + 32, fs->uuid, 16) ||
		    be64dec(root + 48) != n->ino)
			e = EIO;
		else
			e = route_find(fs, n, root, disk, key, &path);
		if (!e) {
			if (level > path.top || path.extend ||
			    be16dec(path.node[level].p + 56) != MAX_CHILD)
				e = EIO;
			else
				e = reserve_split(fs, n, &path, level);
		}
		route_drop(&path);
		g_free(root);
		return e;
	}
	return EOPNOTSUPP;
}
