/* SPDX-License-Identifier: BSD-2-Clause
 * Optional compaction after the unlink has committed. Move a singleton
 * into a free slot and release its mapping in the same layout transaction.
 * The inode lock still serializes the two commits. Never change the
 * namespace or report a failed unlink if compaction is unavailable. */
static void compact_page(struct volume *fs, struct node *n, unsigned db)
{
	unsigned pages = n->size / BS, slot = db % DA_BESTS;
	if (db >= pages || !db || fs->failed || fs->replay || !empty_attribute_fork(n->data))
		return;
	uint8_t *src = NULL, *dest = NULL, *sum = NULL, *root = NULL;
	uint64_t sd, dd, fd, rd, pd = 0;
	uint8_t *prev = NULL;
	struct da_route path = {0};
	if (large_page(fs, n, db, &sd, &src) ||
	    !da_valid_data(fs, n, sd, src) || da_rescan(src))
		goto done;
	unsigned off = 0;
	for (unsigned j = 64; j < BS;) {
		if (be16dec(src + j) == 0xffff) {
			j += be16dec(src + j + 2);
			continue;
		}
		if (off)
			goto done;
		off = j;
		j += roundup2(12 + src[j + 8], 8);
	}
	if (!off)
		goto done;
	uint8_t *r = src + off;
	if (!r[8] || (r[9 + r[8]] != XFT_REG && r[9 + r[8]] != XFT_SYMLINK &&
	    r[9 + r[8]] != XFT_DIR))
		goto done;
	struct componentname cn = {.cn_nameptr = (char *)r + 9,
				   .cn_namelen = r[8]};
	unsigned pos;
	if (large_page(fs, n, FREE_DB + db / DA_BESTS, &fd, &sum) ||
	    !valid_crc(sum, BS, 4) || be32dec(sum) != DIR_FREE ||
	    be64dec(sum + 8) != fd * 8 || memcmp(sum + 24, fs->uuid, 16) ||
	    be64dec(sum + 40) != n->ino || be32dec(sum + 48) != db - slot ||
	    be32dec(sum + 52) <= slot || be32dec(sum + 52) > DA_BESTS ||
	    be32dec(sum + 52) > pages - db + slot || !be32dec(sum + 56) ||
	    be32dec(sum + 56) > be32dec(sum + 52))
		goto done;
	unsigned valid = be32dec(sum + 52);
	bool drop = be32dec(sum + 56) == 1;
	if (drop && (db + 1 != pages || slot || valid != 1))
		goto done;
	uint8_t *best = sum + 64 + 2 * slot;
	if (be16dec(best) != be16dec(src + 50))
		goto done;
	unsigned target = 0;
	uint8_t *out = NULL;
	if (drop) {
		if (large_page(fs, n, FREE_DB + db / DA_BESTS - 1, &pd,
			       &prev) ||
		    !valid_crc(prev, BS, 4) || be32dec(prev) != DIR_FREE ||
		    be64dec(prev + 8) != pd * 8 ||
		    memcmp(prev + 24, fs->uuid, 16) ||
		    be64dec(prev + 40) != n->ino ||
		    be32dec(prev + 48) != db - DA_BESTS ||
		    be32dec(prev + 52) != DA_BESTS ||
		    be32dec(prev + 56) > DA_BESTS)
			goto done;
	}
	uint8_t *to = drop ? prev : sum;
	for (unsigned i = be32dec(to + 52); i;) {
		--i;
		unsigned candidate = be32dec(to + 48) + i;
		uint8_t *entry = to + 64 + 2 * i;
		if (candidate == db || be16dec(entry) == 0xffff ||
		    be16dec(entry) < roundup2(12 + r[8], 8))
			continue;
		target = candidate;
		out = entry;
		break;
	}
	if (!out || large_page(fs, n, target, &dd, &dest) ||
	    !da_valid_data(fs, n, dd, dest) ||
	    be16dec(out) != be16dec(dest + 50) ||
	    da_place(dest, &cn, be64dec(r), r[9 + r[8]], &pos))
		goto done;
	uint32_t hash = name_hash(&cn);
	if (large_page(fs, n, DA_ROOT, &rd, &root) ||
	    !valid_crc(root, BS, 12) || be64dec(root + 16) != rd * 8 ||
	    memcmp(root + 32, fs->uuid, 16) || be64dec(root + 48) != n->ino ||
	    route_find(fs, n, root, rd, hash, &path) || path.extend)
		goto done;
	uint8_t *leaf = path.node[0].p;
	for (unsigned i = 0; i < be16dec(leaf + 56); i++) {
		uint8_t *item = leaf + 64 + 8 * i;
		if (be32dec(item) != hash ||
		    be32dec(item + 4) != db * (BS / 8) + off / 8)
			continue;
		be32enc(item + 4, target * (BS / 8) + pos / 8);
		be16enc(out, be16dec(dest + 50));
		be16enc(best, 0xffff);
		while (valid && be16dec(sum + 64 + 2 * (valid - 1)) == 0xffff)
			valid--;
		be32enc(sum + 52, valid);
		be32enc(sum + 56, be32dec(sum + 56) - 1);
		struct da_reservation *a =
		    g_malloc(sizeof(*a), M_WAITOK | M_ZERO);
		a->change = (struct changes){
		    .reserve = a->page,
		    .shrink = true,
		    .punch = true,
		    .logical = db,
		    .second = drop ? FREE_DB + db / DA_BESTS : 0,
		    .newsize = BS};
		uint8_t *ip = NULL;
		uint64_t unused;
		int e = layout_prepare(fs, n, &a->change, 0, &ip, &unused);
		if (!e) {
			if (db + 1 == pages)
				be64enc(ip + 56,
					(uint64_t)(db - slot + valid) * BS);
			reserve_copy(a, &path.node[0]);
			memcpy(reserve_page(a, dd, 0x5800)->p, dest, BS);
			memcpy(reserve_page(a, drop ? pd : fd, 0x6000)->p, to,
			       BS);
		}
		(void)reserve_finish(fs, n, a, ip, e);
		break;
	}
done:
	route_drop(&path);
	if (root)
		g_free(root);
	if (src)
		g_free(src);
	if (dest)
		g_free(dest);
	if (prev)
		g_free(prev);
	if (sum)
		g_free(sum);
}
