/* SPDX-License-Identifier: BSD-2-Clause */
/* Reconstruct only operations emitted by this driver, from the unchanged
 * home image. No arbitrary log buffer is ever copied to its target.
 * finish_transaction compares the entire reconstructed record first. */
static int replay_rename(struct volume *fs, struct node *n, const uint8_t *d,
			 unsigned len)
{
	uint64_t size = le64dec(d + 120 + 56);
	if (n->data[5] != LOCAL || size < 15 || size > 512 - CORE ||
	    size + 308 > len || n->size < 15 || n->size > 512 - CORE ||
	    n->data[CORE + 1])
		return EOPNOTSUPP;
	const uint8_t *fork = d + 308;
	if (!fork[0] || fork[1] || fork[0] != n->data[CORE])
		return EIO;
	unsigned off = 6, last = 0;
	for (unsigned i = 0; i < fork[0]; i++) {
		if (off + 8 > size || !fork[off] || off + 8 + fork[off] > size)
			return EIO;
		last = off;
		off += 8 + fork[off];
	}
	if (off != size)
		return EIO;
	unsigned bytes = fork[last], kind = fork[last + 3 + bytes];
	uint32_t child = be32dec(fork + last + 4 + bytes);
	if (!namespace_inode(fs, child) || child / 8 >= fs->agsize || (kind != 1 && kind != 2))
		return EIO;
	const uint8_t *name = fork + last + 3;
	if (memchr(name, 0, bytes) || memchr(name, '/', bytes) ||
	    (bytes == 1 && name[0] == '.') ||
	    (bytes == 2 && !memcmp(name, "..", 2)))
		return EIO;
	uint64_t block;
	if (physical(fs, n->ino >> 3, &block))
		return EIO;
	uint8_t *page;
	int e = read_block(fs, block, &page);
	if (e)
		return e;
	uint8_t *ip = page + 512 * (n->ino % 8);
	const uint8_t *old = n->data + CORE;
	struct componentname from = {0}, to = {0};
	/* componentname requires writable pointers. Copy the length-prefixed
	 * names (at most 255 bytes) instead of casting away const from the
	 * inode or journal image. */
	char from_name[256], to_name[256];
	e = EIO;
	for (off = 6; off < n->size; off += 8 + old[off]) {
		if (off + 8 > n->size || off + 8 + old[off] > n->size)
			goto out;
		if (be32dec(old + off + 4 + old[off]) == child) {
			if (from.cn_namelen)
				goto out;
			from.cn_namelen = old[off];
			memcpy(from_name, old + off + 3, from.cn_namelen);
			from_name[from.cn_namelen] = '\0';
			from.cn_nameptr = from_name;
		}
	}
	memcpy(to_name, name, bytes);
	to_name[bytes] = '\0';
	to.cn_nameptr = to_name;
	to.cn_namelen = bytes;
	if (!from.cn_namelen || erase_name(ip, &from, child, kind) ||
	    insert_name(ip, &to, child, kind))
		goto out;
	be64enc(ip + 40, le64dec(d + 160));
	be64enc(ip + 48, be64dec(ip + 40));
	be64enc(ip + 104, be64dec(ip + 104) + 1);
	uint32_t tid = 0xd000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc(BS, M_WAITOK);
	memset(h, 0, BS);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	le32enc(p + 12, 3);
	p = creation_item(p + 16, tid, ip, block, be64dec(ip + 56));
	e = finish_transaction(fs, h, p, tid, 3);
	if (!e) {
		be64enc(ip + 112, lsn);
		seal_block(ip, 512, 100);
		e = g_write_data(fs->cp, block * BS, page, BS);
	}
out:
	g_free(page);
	return e;
}

#include "replayda.inc"
static int replay_layout(struct volume *fs, const uint8_t *header)
{
	unsigned len = be32dec(header + 12), pos = be32dec(header + 20),
		 ops = be32dec(header + 40);
	if (fs->chain) {
		len = fs->decoded_bytes;
		ops = fs->chain_ops;
	}
	bool candidate = ops >= 19 && ops <= 80;
	if (len < 512 || len > (fs->chain ? CHAIN_MAX : 64512U) ||
	    fs->logblocks < 17 || pos >= fs->logblocks * 8 ||
	    (!candidate && ops != 6 && ops != 15 && ops != 16 && ops != 18 &&
	     ops != 22 && ops != 24))
		return EBUSY;
	int e = 0;
	/* Reassemble the physical record before canonical replay. */
	unsigned sectors = fs->logblocks * 8;
	uint8_t *raw = NULL, *d = NULL;
	if (fs->chain) {
		raw = g_malloc(512 + len, M_WAITOK);
		memcpy(raw, header, 512);
		memcpy(raw + 512, fs->decoded, len);
		d = g_malloc(len, M_WAITOK);
		memcpy(d, fs->decoded, len);
	} else {
		unsigned headers = len > 32768 ? 1024 : 512;
		unsigned total = headers + len;
		unsigned first = MIN(total, (sectors - pos) * 512);
		raw = g_malloc(total, M_WAITOK);
		for (unsigned off = 0; off < total;) {
			unsigned bytes = off ? total - off : first;
			uint8_t *piece = g_read_data(
			    fs->cp,
			    fs->logbase * BS + (off ? 0 : (uint64_t)pos * 512),
			    bytes, &e);
			if (!piece) {
				g_free(raw);
				return e ? e : EIO;
			}
			memcpy(raw + off, piece, bytes);
			g_free(piece);
			off += bytes;
		}
		d = g_malloc(len, M_WAITOK);
		memcpy(d, raw + headers, len);
		for (unsigned j = 0; j < len / 512; j++)
			memcpy(d + j * 512,
			       j < 64 ? header + 44 + 4 * j
				      : raw + 516 + 4 * (j - 64),
			       4);
	}
	uint64_t ino = le64dec(d + 68);
	struct node *n = NULL;
	e = EIO;
	uint64_t inode_block;
	if (memcmp(raw, header, 512) || ino < 128 ||
	    physical(fs, ino >> 3, &inode_block) ||
	    (!candidate && inode_block >= fs->agsize) ||
	    owner_check(fs, inode_block, 1, (uint64_t)-7, 0) ||
	    load_inode(fs, ino, &n))
		goto out;
	if (n->data[82] || be64dec(n->data + 120) != 24 ||
	    be64dec(n->data + 112) >= be64dec(header + 16))
		goto out;
	fs->cycle = be32dec(header + 4);
	fs->next = pos;
	fs->prev = be32dec(header + 36);
	fs->replay = raw;
	if (candidate && (be16dec(n->data + 2) & S_IFMT) == S_IFDIR)
		e = replay_reservation(fs, n, d, len, ops);
	else if (inode_block >= fs->agsize || (candidate && ops != 22 && ops != 24))
		e = EOPNOTSUPP;
	else if (ops == 6 && (be16dec(n->data + 2) & S_IFMT) == S_IFDIR)
		e = replay_rename(fs, n, d, len);
	else if (ops != 6 && len >= 1024 && namespace_inode(fs, ino) &&
		 (be16dec(n->data + 2) & S_IFMT) == S_IFREG &&
		 (n->data[5] == EXTENTS || n->data[5] == BTREE) &&
		 be32dec(n->data + 16) == 1 && le64dec(d + 176) < n->size &&
		 le64dec(d + 176) <= (1ULL << 40)) {
		/* Rebuild a shrink from the original home state. The on-disk
		 * transaction must match byte for byte before any write. */
		struct changes c = {.shrink = true,
				    .newsize = le64dec(d + 176)};
		uint8_t *ip;
		uint64_t target;
		e = layout_prepare(fs, n, &c, 0, &ip, &target);
		if (!e) {
			be64enc(ip + 40, le64dec(d + 160));
			be64enc(ip + 48, be64dec(ip + 40));
			e = layout_commit(fs, &c, ip);
			if (!e)
				fs->freeblocks = be64dec(c.ag + 144);
		}
		release_changes(fs, c, e);
	} else if (ops == 16 && len >= 1024 && namespace_inode(fs, ino) &&
		   n->data[5] == EXTENTS &&
		   (be16dec(n->data + 2) & S_IFMT) == S_IFREG &&
		   be32dec(n->data + 16) == 1) {
		/* A single new extent, including insertion before earlier
		 * writes. */
		uint64_t count = le64dec(d + 144), size = le64dec(d + 176);
		if (count != n->count + 1 || count > n->forklen / 16 ||
		    size < n->size || size > (1ULL << 40))
			goto out;
		unsigned idx = 0;
		while (idx < n->count && !memcmp(d + 308 + 16 * idx,
						 n->data + CORE + 16 * idx, 16))
			idx++;
		uint8_t *ex = d + 308 + 16 * idx;
		uint64_t key = be64dec(ex), offset = key >> 9;
		unsigned add = be64dec(ex + 8) & 0x1fffff;
		if (key & 511 || !add || add > 257 ||
		    offset + add > howmany(size, BS))
			goto out;
		struct changes c = {.hole = true, .logical = offset};
		uint8_t *ip;
		uint64_t target;
		e = layout_prepare(fs, n, &c, add, &ip, &target);
		if (!e) {
			be64enc(ip + 56, size);
			be64enc(ip + 40, le64dec(d + 160));
			be64enc(ip + 48, be64dec(ip + 40));
			e = layout_commit(fs, &c, ip);
			if (!e)
				fs->freeblocks = be64dec(c.ag + 144);
		}
		release_changes(fs, c, e);
	}
	if (!e) {
		fs->replay = NULL;
		/* load_inode cached the pre-commit block. Refresh it before
		 * mount. */
		uint64_t b = inode_block;
		uint8_t *page;
		e = read_block(fs, b, &page);
		if (!e) {
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(b ^ (b >> 9)) % META_LINES], b,
			    BS, page));
			e = xw_record(fs, NULL, 0);
		}
		if (!e) {
			fs->logged = false;
			printf("xfs: recovered %s inode %ju\n",
			       ops == 6 ? "rename" : "allocation",
			       (uintmax_t)ino);
		}
	}
out:
	fs->replay = NULL;
	if (n)
		free(n, M_XRO);
	g_free(d);
	g_free(raw);
	return e;
}

#include "replaychain.inc"
