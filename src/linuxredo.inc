/* SPDX-License-Identifier: BSD-2-Clause
 * Opt-in Linux CIL recovery for trusted, offline XFS v5 image copies.
 * Parse into a bounded private overlay. Never issue home writes from the
 * parser, including when a later transaction is incomplete or unsupported.
 */
#define LR_PAGES 512
#define LR_REGIONS 33
struct lr_page {
	uint64_t disk;
	uint8_t *p;
	unsigned kind;
};
/* Each open TID owns its region stream. Nothing reaches the private
 * metadata overlay until that stream commits. Preserve the START LSN. */
struct lr_operation {
	struct lr_operation *next;
	unsigned len;
	uint8_t data[];
};
struct lr_stream {
	uint32_t tid;
	uint64_t start;
	struct lr_operation *first, *last;
};
struct lr_intent {
	uint64_t id;
	unsigned type, count;
	uint8_t *format;
};
struct lr_state {
	struct lr_stream streams[32];
	struct lr_intent pending[128];
	unsigned opened, peak, pairs, operations;
	struct volume *fs;
	struct lr_page pages[LR_PAGES];
	unsigned count, tx, inodes, chunks, buffers, skips;
	uint64_t lsn;
	uint32_t tid, remaining;
	bool active, header, split;
	uint8_t *item;
	unsigned bytes, nr, off[LR_REGIONS + 1];
};

/* A page cannot change class during supported transactions. */
static int lr_get(struct lr_state *s, uint64_t disk, unsigned kind,
		  uint8_t **out)
{
	struct volume *fs = s->fs;
	if (disk >= fs->blocks ||
	    (disk >= fs->logbase && disk - fs->logbase < fs->logblocks) ||
	    (!kind) != (disk % fs->agsize == 0))
		return EIO;
	for (unsigned i = 0; i < s->count; i++)
		if (s->pages[i].disk == disk) {
			if (s->pages[i].kind != kind)
				return EOPNOTSUPP;
			*out = s->pages[i].p;
			return 0;
		}
	if (s->count == LR_PAGES)
		return E2BIG;
	int e = read_block(fs, disk, out);
	if (e)
		return e;
	s->pages[s->count++] = (struct lr_page){disk, *out, kind};
	return 0;
}
static int lr_chunk(struct lr_state *s, const uint8_t *f)
{
	struct volume *fs = s->fs;
	if (s->bytes != 28 || s->nr != 1 || be32dec(f + 12) != 64 ||
	    be32dec(f + 16) != 512 || be32dec(f + 20) != 8)
		return EOPNOTSUPP;
	unsigned ag = be32dec(f + 4), start = be32dec(f + 8);
	if (ag >= fs->agcount || start < 8 || start % 8 ||
	    start > fs->agsize - 8)
		return EIO;
	uint64_t disk = (uint64_t)ag * fs->agsize + start;
	if (disk >= fs->blocks || fs->blocks - disk < 8)
		return EIO;
	for (unsigned i = 0; i < 8; i++) {
		uint8_t *p;
		int e = lr_get(s, disk + i, 1, &p);
		if (e)
			return e;
		for (unsigned j = 0; j < 8; j++, p += 512) {
			uint64_t ino = (encoded_fsb(fs, disk + i) << 3) | j;
			if (be16dec(p) == 0x494e && p[4] == 3 &&
			    be64dec(p + 152) == ino &&
			    !memcmp(p + 160, fs->uuid, 16) &&
			    valid_crc(p, 512, 100) &&
			    be64dec(p + 112) >= s->lsn)
				continue;
			memset(p, 0, 512);
			be16enc(p, 0x494e);
			p[4] = 3;
			memcpy(p + 92, f + 24, 4);
			be32enc(p + 96, UINT32_MAX);
			be64enc(p + 152, ino);
			memcpy(p + 160, fs->uuid, 16);
			seal_block(p, 512, 100);
		}
	}
	s->chunks++;
	return 0;
}
static int lr_inode(struct lr_state *s, const uint8_t *f)
{
	struct volume *fs = s->fs;
	if (s->off[1] != 56 || s->nr != 3 || s->off[2] != 232)
		return EOPNOTSUPP;
	unsigned flags = le32dec(f + 4), size = le16dec(f + 10);
	uint64_t ino = le64dec(f + 16), sector = le64dec(f + 40), inode_block;
	if (physical(fs, ino >> 3, &inode_block))
		return EIO;
	if ((flags != 3 && flags != 5) || le16dec(f + 8) || !size ||
	    size > 336 || s->bytes - 232 != roundup2(size, 4) || ino < 128 ||
	    sector != inode_log_sector(ino, inode_block) || le32dec(f + 48) != 32 ||
	    le32dec(f + 52) != (ino % 32) * 512)
		return EOPNOTSUPP;
	const uint8_t *core = f + 56;
	if (le16dec(core) != 0x494e || core[4] != 3 ||
	    (core[82] &&
	     (core[82] > 42 || size > 8U * core[82] || le16dec(core + 76))) ||
	    le64dec(core + 152) != ino || memcmp(core + 160, fs->uuid, 16) ||
	    le64dec(core + 120) != 24 || le32dec(core + 96) != UINT32_MAX ||
	    !le32dec(core + 16))
		return EOPNOTSUPP;
	if (flags == 5
		? (core[5] != 2 || size % 16 || le64dec(core + 24) != size / 16)
		: (core[5] != 1 || le64dec(core + 56) != size ||
		   le64dec(core + 24)))
		return EIO;
	uint8_t *p;
	int e = lr_get(s, inode_block, 1, &p);
	if (e)
		return e;
	p += (ino % 8) * 512;
	if (be16dec(p) != 0x494e || p[4] != 3 || be64dec(p + 152) != ino ||
	    memcmp(p + 160, fs->uuid, 16) || !valid_crc(p, 512, 100))
		return EIO;
	s->inodes++;
	if (be64dec(p + 112) >= s->lsn) {
		s->skips++;
		return 0;
	}
	/* The field-wise byte swap in xw_core is its own inverse on amd64. */
	xw_core(p, core);
	be64enc(p + 112, s->lsn);
	memcpy(p + 176, f + 232, size);
	seal_block(p, 512, 100);
	return 0;
}

/* Return offsets only for typed v5 metadata. A log item is not a
 * generic sector write. The target identity must agree with the item. */
static int lr_identity(struct volume *fs, uint8_t *p, unsigned type,
		       uint64_t sector, unsigned *lsn, unsigned *crc)
{
	unsigned ag = sector / 8 / fs->agsize;
	uint32_t magic = be32dec(p);
	switch (type) {
	case 0x9000:
		if (sector || magic != 0x58465342 ||
		    memcmp(p + 32, fs->log_uuid, 16) ||
		    be64dec(p + 8) != fs->blocks ||
		    be64dec(p + 48) != fs->logstart ||
		    be32dec(p + 96) != fs->logblocks ||
		    be32dec(p + 84) != fs->agsize ||
		    be32dec(p + 88) != fs->agcount)
			return EIO;
		*lsn = 240;
		*crc = 224;
		break;
	case 0x2800:
	case 0x3800:
	case 0x3000: {
		unsigned id = type == 0x2800 ? 1 : type == 0x3800 ? 2 : 3;
		if (sector != (uint64_t)ag * fs->agsize * 8 + id ||
		    magic != (id == 1	? 0x58414746
			      : id == 2 ? 0x58414749
					: 0x5841464c) ||
		    be32dec(p + (id == 3 ? 4 : 8)) != ag ||
		    memcmp(p + (id == 1	  ? 64
				: id == 2 ? 296
					  : 8),
			   fs->uuid, 16))
			return EIO;
		*lsn = id == 1 ? 208 : id == 2 ? 320 : 24;
		*crc = id == 1 ? 216 : id == 2 ? 312 : 32;
		break;
	}
	case 0x2000:
		if (magic != 0x41423342 && magic != 0x41423343 &&
		    magic != 0x49414233 && magic != 0x46494233 &&
		    magic != 0x524d4233)
			return EOPNOTSUPP;
		if (be64dec(p + 16) != sector || memcmp(p + 32, fs->uuid, 16) ||
		    be32dec(p + 48) != ag)
			return EIO;
		*lsn = 24;
		*crc = 52;
		break;
	case 0x5000:
	case 0x5800:
	case 0x6000:
		if (magic != (type == 0x5000   ? 0x58444233
			      : type == 0x5800 ? 0x58444433
					       : 0x58444633) ||
		    be64dec(p + 8) != sector || memcmp(p + 24, fs->uuid, 16) ||
		    be64dec(p + 40) < 128)
			return EIO;
		*lsn = 16;
		*crc = 4;
		break;
	case 0x6800:
	case 0x7000:
	case 0x7800:
		if (be16dec(p + 8) != (type == 0x6800	? 0x3df1
				       : type == 0x7000 ? 0x3dff
							: 0x3ebe) ||
		    be64dec(p + 16) != sector || memcmp(p + 32, fs->uuid, 16) ||
		    be64dec(p + 48) < 128)
			return EIO;
		*lsn = 24;
		*crc = 12;
		break;
	default:
		return EOPNOTSUPP;
	}
	return 0;
}
static int lr_buffer(struct lr_state *s, const uint8_t *f)
{
	if (s->off[1] != 24 || le32dec(f + 16) != 1 || s->nr < 2)
		return EOPNOTSUPP;
	uint64_t sector = le64dec(f + 8);
	unsigned type = le16dec(f + 4), len = le16dec(f + 6),
		 mask = le32dec(f + 20);
	bool header = type == 0x9000 || type == 0x2800 || type == 0x3000 ||
		      type == 0x3800;
	if (len != (header ? 1 : 8) || (!header && sector % 8) || !mask ||
	    (header && mask > 15))
		return EIO;
	uint8_t *p;
	int e = lr_get(s, sector / 8, header ? 0 : type, &p);
	if (e)
		return e;
	p += 512 * (sector % 8);
	unsigned lsn, crc;
	bool skip = !lr_identity(s->fs, p, type, sector, &lsn, &crc) &&
		    valid_crc(p, len * 512, crc) && be64dec(p + lsn) >= s->lsn;
	/* Only null quota encodings, lazy counters, CRC and LSN may change in
	 * the primary superblock. Reject feature changes and growfs. */
	uint8_t original[512];
	if (type == 0x9000 && !skip)
		memcpy(original, p, sizeof(original));
	unsigned reg = 1;
	for (unsigned j = 0; j < len * 4;) {
		if (!(mask & (1U << j))) {
			j++;
			continue;
		}
		unsigned first = j;
		do {
			j++;
		} while (j < len * 4 && (mask & (1U << j)));
		if (reg >= s->nr ||
		    s->off[reg + 1] - s->off[reg] != (j - first) * 128)
			return EIO;
		if (!skip)
			memcpy(p + 128 * first, f + s->off[reg],
			       (j - first) * 128);
		reg++;
	}
	if (reg != s->nr)
		return EIO;
	s->buffers++;
	if (skip) {
		s->skips++;
		return 0;
	}
	/* Linux can set the legacy ATTR bit at first use. */
	if (type == 0x9000 && (p[101] & 0x10))
		original[101] |= 0x10;
	if (type == 0x9000 &&
	    (memcmp(original, p, 128) || memcmp(original + 152, p + 152, 8) ||
	     memcmp(original + 176, p + 176, 48) ||
	     memcmp(original + 228, p + 228, 4) ||
	     memcmp(original + 248, p + 248, 264)))
		return EOPNOTSUPP;
	if (type == 0x9000) {
		for (unsigned i = 160; i <= 232; i += (i == 160 ? 8 : 64)) {
			uint64_t before = be64dec(original + i),
				 after = be64dec(p + i);
			if (before != after &&
			    (before != 0 || after != ~(uint64_t)0))
				return EOPNOTSUPP;
		}
	}
	if ((e = lr_identity(s->fs, p, type, sector, &lsn, &crc)))
		return e;
	be64enc(p + lsn, s->lsn);
	seal_block(p, len * 512, crc);
	return 0;
}
/* Completed deferred operations are already represented by logged
 * metadata. Do not issue a second free or reverse mapping update.
 * An outstanding intent requires Linux recovery before any home I/O. */
static int lr_deferred(struct lr_state *s, const uint8_t *f)
{
	if (s->nr != 1 || s->bytes < 16)
		return EIO;
	unsigned type = le16dec(f), family = type & ~1U, count = le32dec(f + 4);
	uint64_t id = le64dec(f + 8);
	bool done = type & 1;
	struct lr_intent *slot = NULL, *empty = NULL;
	if (!id)
		return EIO;
	for (unsigned i = 0; i < nitems(s->pending); i++) {
		struct lr_intent *p = &s->pending[i];
		if (!p->type)
			empty = p;
		if (p->type == family && p->id == id)
			slot = p;
	}
	if (family == 0x1236 || !done) {
		unsigned stride = family == 0x1236 ? 16 : 32;
		if (!count || count > (8192 - 16) / stride ||
		    s->bytes != 16 + count * stride ||
		    (family == 0x1244 && count != 1))
			return EOPNOTSUPP;
		for (unsigned i = 0; i < count; i++) {
			const uint8_t *ex = f + 16 + i * stride;
			uint64_t encoded_block = le64dec(ex + (stride == 16 ? 0 : 8)), block;
			unsigned len = le32dec(ex + (stride == 16 ? 8 : 24));
			if (!len || physical(s->fs, encoded_block, &block) ||
			    len > s->fs->blocks - block ||
			    len > s->fs->agsize - block % s->fs->agsize)
				return EIO;
			if (stride == 32) {
				unsigned flags = le32dec(ex + 28),
					 kind = flags & 255;
				if (!kind ||
				    kind > (family == 0x1244 ? 2 : 8) ||
				    (flags & ~(family == 0x1244 ? 0xc00000ffU
								: 0xe00000ffU)))
					return EOPNOTSUPP;
			}
		}
	} else if (s->bytes != 16 || count)
		return EIO;
	if (!done) {
		if (slot)
			return EIO;
		if (!empty)
			return E2BIG;
		empty->type = family;
		empty->id = id;
		empty->count = count;
		if (family == 0x1236) {
			empty->format = g_malloc(s->bytes, M_WAITOK);
			memcpy(empty->format, f, s->bytes);
		}
		return 0;
	}
	if (!slot)
		return EOPNOTSUPP;
	if (family == 0x1236) {
		if (slot->count != count)
			return EIO;
		for (unsigned i = 0; i < count; i++)
			if (memcmp(slot->format + 16 + 16 * i, f + 16 + 16 * i,
				   12))
				return EIO;
		g_free(slot->format);
	}
	memset(slot, 0, sizeof(*slot));
	s->pairs++;
	return 0;
}
/* Decode one committed stream. Linux can split any
 * individual region, including an inode format, across log records. */
static int lr_op(struct lr_state *s, uint64_t lsn, uint8_t *op, unsigned bytes)
{
	unsigned flags = op[9];
	uint32_t tid = be32dec(op);
	if (op[8] != 0x69 || be16dec(op + 10))
		return EOPNOTSUPP;
	if (flags == 1) {
		if (s->active || bytes)
			return EIO;
		s->active = true;
		s->header = true;
		s->tid = tid;
		s->lsn = lsn;
		return 0;
	}
	if (!s->active || tid != s->tid)
		return EIO;
	if (flags == 2) {
		if (bytes || s->header || s->split || s->remaining || s->nr)
			return EIO;
		s->active = false;
		s->tx++;
		return 0;
	}
	if (!bytes || bytes > 8192 - s->bytes ||
	    (s->split ? (flags != 12 && flags != 24)
		      : (flags != 0 && flags != 4)))
		return EOPNOTSUPP;
	memcpy(s->item + s->bytes, op + 12, bytes);
	s->bytes += bytes;
	s->split = (flags & 4) != 0;
	if (s->split)
		return 0;
	uint8_t *f = s->item;
	if (s->header) {
		if (s->bytes != 16 || memcmp(f, "NART", 4) ||
		    le32dec(f + 4) != 40 || le32dec(f + 8) != tid ||
		    !le32dec(f + 12))
			return EIO;
		s->remaining = le32dec(f + 12);
		s->bytes = 0;
		s->header = false;
		return 0;
	}
	if (!s->remaining || s->nr >= LR_REGIONS || s->bytes < 4)
		return EIO;
	s->remaining--;
	s->off[++s->nr] = s->bytes;
	unsigned n = le16dec(f + 2);
	if (!n || n > LR_REGIONS)
		return EOPNOTSUPP;
	if (s->nr < n)
		return 0;
	int e;
	switch (le16dec(f)) {
	case 0x1236:
	case 0x1237: /* EFI / EFD */
	case 0x1240:
	case 0x1241: /* RUI / RUD */
	case 0x1244:
	case 0x1245: /* BUI / BUD */
		e = lr_deferred(s, f);
		break;
	case 0x123b:
		e = lr_inode(s, f);
		break;
	case 0x123c:
		e = lr_buffer(s, f);
		break;
	case 0x123f:
		e = lr_chunk(s, f);
		break;
	default:
		e = EOPNOTSUPP;
	}
	s->nr = s->bytes = 0;
	return e;
}

static void lr_release_stream(struct lr_stream *stream)
{
	while (stream->first) {
		struct lr_operation *node = stream->first;
		stream->first = node->next;
		g_free(node);
	}
	memset(stream, 0, sizeof(*stream));
}
static int lr_dispatch(struct lr_state *s, uint64_t lsn, uint8_t *op,
		       unsigned bytes)
{
	struct lr_stream *stream = NULL, *empty = NULL;
	uint32_t tid = be32dec(op);
	if (bytes > 8192 || ++s->operations > 65536)
		return E2BIG;
	for (unsigned i = 0; i < nitems(s->streams); i++) {
		struct lr_stream *p = &s->streams[i];
		if (!p->first)
			empty = p;
		else if (p->tid == tid)
			stream = p;
	}
	if (op[9] == 1) {
		if (stream || bytes)
			return EIO;
		if (!empty)
			return E2BIG;
		stream = empty;
		stream->tid = tid;
		stream->start = lsn;
		s->opened++;
		if (s->opened > s->peak)
			s->peak = s->opened;
	}
	if (!stream)
		return EIO;
	struct lr_operation *node =
	    g_malloc(sizeof(*node) + 12 + bytes, M_WAITOK);
	node->next = NULL;
	node->len = bytes;
	memcpy(node->data, op, 12 + bytes);
	if (stream->last)
		stream->last->next = node;
	else
		stream->first = node;
	stream->last = node;
	if (op[9] != 2)
		return 0;
	int e = 0;
	for (node = stream->first; node && !e; node = node->next)
		e = lr_op(s, stream->start, node->data, node->len);
	lr_release_stream(stream);
	s->opened--;
	return e;
}
static int lr_scan(struct lr_state *s, const uint8_t *last)
{
	struct volume *fs = s->fs;
	uint64_t tail = be64dec(last + 24), head = be64dec(last + 16);
	unsigned sectors = fs->logblocks * 8, start = tail, cycle = tail >> 32;
	unsigned total = (fs->next + sectors - start) % sectors, prev = 0;
	if (!cycle || start >= sectors || total < 2 || total > 16384 ||
	    fs->reflink)
		return EOPNOTSUPP;
	for (unsigned off = 0; off < total;) {
		unsigned pos = (start + off) % sectors;
		uint64_t lsn = ((uint64_t)(cycle + (pos < start)) << 32) | pos;
		uint8_t *page;
		int e = read_block(fs, fs->logbase + pos / 8, &page);
		if (e)
			return e;
		uint8_t *h = page + (pos % 8) * 512;
		unsigned len = be32dec(h + 12), nr = be32dec(h + 40);
		if (be32dec(h) != 0xfeedbabe || be32dec(h + 4) != lsn >> 32 ||
		    be32dec(h + 8) != 2 || len < 512 || len > 32256 ||
		    len % 512 || 1 + len / 512 > total - off ||
		    be64dec(h + 16) != lsn || be64dec(h + 24) > tail ||
		    !be64dec(h + 24) || (off && be32dec(h + 36) != prev) ||
		    !nr || nr > len / 12 || be32dec(h + 300) != 1 ||
		    memcmp(h + 304, fs->log_uuid, 16) ||
		    be32dec(h + 320) != 32768 ||
		    (off + 1 + len / 512 == total &&
		     (lsn != head || memcmp(h, last, 512)))) {
			g_free(page);
			return EIO;
		}
		uint8_t *d = g_malloc(len, M_WAITOK);
		for (unsigned j = 0; j < len;) {
			unsigned at = (pos + 1 + j / 512) % sectors;
			unsigned part = MIN(len - j, (sectors - at) * 512);
			uint8_t *piece = g_read_data(
			    fs->cp, fs->logbase * BS + (uint64_t)at * 512, part,
			    &e);
			if (!piece) {
				e = e ? e : EIO;
				goto release;
			}
			memcpy(d + j, piece, part);
			g_free(piece);
			j += part;
		}
		uint32_t expected = le32dec(h + 32);
		le32enc(h + 32, 0);
		uint32_t crc = calculate_crc32c(~0U, h, 328);
		if (~calculate_crc32c(crc, d, len) != expected) {
			e = EIO;
			goto release;
		}
		for (unsigned j = 0; j < len / 512; j++) {
			if (be32dec(d + 512 * j) !=
			    cycle + (start + off + j + 1 >= sectors)) {
				e = EIO;
				goto release;
			}
			memcpy(d + 512 * j, h + 44 + 4 * j, 4);
		}
		unsigned at = 0;
		for (unsigned j = 0; j < nr; j++) {
			if (len - at < 12) {
				e = EIO;
				goto release;
			}
			unsigned bytes = be32dec(d + at + 4);
			if (bytes > len - at - 12) {
				e = EIO;
				goto release;
			}
			e = lr_dispatch(s, lsn, d + at, bytes);
			if (e)
				goto release;
			at += 12 + bytes;
		}
	release:
		g_free(page);
		g_free(d);
		if (e) {
			printf("xfs: Linux record %u refused, error %d, "
			       "remaining %u\n",
			       pos, e, s->remaining);
			return e;
		}
		off += 1 + len / 512;
		prev = pos;
	}
	for (unsigned i = 0; i < nitems(s->pending); i++)
		if (s->pending[i].type)
			return EOPNOTSUPP;
	return s->opened || s->active || !s->tx ? EIO : 0;
}

/* Linux uses lazy counters. Derive their final values from the staged
 * AG headers before persisting the primary superblock. */
static int lr_totals(struct lr_state *s)
{
	struct volume *fs = s->fs;
	uint64_t count = 0, freeino = 0, blocks = 0;
	uint8_t *sb = NULL;
	if (fs->agcount > 128)
		return E2BIG;
	for (unsigned ag = 0; ag < fs->agcount; ag++) {
		uint8_t *p;
		int e = lr_get(s, (uint64_t)ag * fs->agsize, 0, &p);
		if (e)
			return e;
		if (!ag)
			sb = p;
		uint8_t *a = p + 512, *i = a + 512;
		if (!valid_crc(a, 512, 216) || !valid_crc(i, 512, 312) ||
		    be32dec(a + 8) != ag || be32dec(i + 8) != ag ||
		    be32dec(i + 28) > be32dec(i + 16) ||
		    be32dec(a + 52) > fs->agsize)
			return EIO;
		for (unsigned j = 0; j < 64; j++)
			if (be32dec(i + 40 + j * 4) != UINT32_MAX)
				return EOPNOTSUPP;
		count += be32dec(i + 16);
		freeino += be32dec(i + 28);
		blocks += (uint64_t)be32dec(a + 52) + be32dec(a + 48) +
			  be32dec(a + 60);
	}
	if (!sb || blocks > fs->blocks)
		return EIO;
	be64enc(sb + 128, count);
	be64enc(sb + 136, freeino);
	be64enc(sb + 144, blocks);
	be64enc(sb + 240, ((uint64_t)fs->cycle << 32) | fs->next);
	seal_block(sb, 512, 224);
	return 0;
}
static int linux_recover(struct volume *fs, const uint8_t *last)
{
	struct lr_state *s = g_malloc(sizeof(*s), M_WAITOK | M_ZERO);
	s->fs = fs;
	s->item = g_malloc(8192, M_WAITOK);
	int e = lr_scan(s, last);
	if (!e)
		e = lr_totals(s);
	if (!e) {
		printf("xfs: peak streams %u, completed intent pairs %u\n",
		       s->peak, s->pairs);
		printf("xfs: Linux redo %u transactions, %u inodes, %u chunks, "
		       "%u buffers, %u skipped\n",
		       s->tx, s->inodes, s->chunks, s->buffers, s->skips);
		for (unsigned pass = 0; pass < 2 && !e; pass++)
			for (unsigned i = 0; i < s->count && !e; i++) {
				struct lr_page *z = &s->pages[i];
				if ((z->disk == 0) != pass)
					continue;
				e = g_write_data(fs->cp, z->disk * BS, z->p,
						 BS);
#ifdef XFS_FAULT_INJECTION
				if (!e && fs->stop_after && i >= s->count / 2) {
					g_io_flush(fs->cp);
					printf("xfs: interrupted Linux "
					       "checkpoint\n");
					e = EIO;
				}
#endif
			}
		if (!e)
			e = g_io_flush(fs->cp);
		if (!e)
			e = xw_record(fs, NULL, 0);
		if (!e) {
			fs->logged = false;
			e = superblock(fs, true);
		}
	}
	for (unsigned i = 0; i < s->count; i++)
		g_free(s->pages[i].p);
	for (unsigned i = 0; i < nitems(s->streams); i++)
		lr_release_stream(&s->streams[i]);
	for (unsigned i = 0; i < nitems(s->pending); i++)
		if (s->pending[i].format)
			g_free(s->pending[i].format);
	g_free(s->item);
	g_free(s);
	return e;
}
