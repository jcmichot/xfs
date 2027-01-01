/* SPDX-License-Identifier: BSD-2-Clause */
/* Construct a compact XDB3 page in private memory. Grow the data area
 * upwards and the sorted hash index downwards. Offsets are in units of
 * eight bytes in leaf records, and in bytes in the trailing data tags. */
struct block_image {
	uint8_t *page;
	uint64_t disk;
	unsigned pos, leaf;
};

static int
add_record(struct block_image *b, uint64_t ino, const uint8_t *name,
	   unsigned len, unsigned type)
{
	unsigned step = roundup2(12 + len, 8);
	if (!len || len > 255 || !ino || !type || type > 8)
		return EIO;
	if (b->pos + step + 8 > b->leaf)
		return ENOSPC;
	uint8_t *r = b->page + b->pos;
	be64enc(r, ino);
	r[8] = len;
	memcpy(r + 9, name, len);
	r[9 + len] = type;
	be16enc(r + step - 2, b->pos);
	uint32_t hash = 0;
	for (unsigned i = 0; i < len; i++)
		hash = ((hash << 7) | (hash >> 25)) ^ name[i];
	unsigned at = b->leaf;
	while (at < BS - 8 && be32dec(b->page + at) <= hash)
		at += 8;
	memmove(b->page + b->leaf - 8, b->page + b->leaf, at - b->leaf);
	be32enc(b->page + at - 8, hash);
	be32enc(b->page + at - 4, b->pos / 8);
	b->pos += step;
	b->leaf -= 8;
	return 0;
}

static void
finish_block(struct block_image *b)
{
	unsigned freebytes = b->leaf - b->pos;
	if (freebytes) {
		be16enc(b->page + 48, b->pos);
		be16enc(b->page + 50, freebytes);
		be16enc(b->page + b->pos, 0xffff);
		be16enc(b->page + b->pos + 2, freebytes);
		be16enc(b->page + b->leaf - 2, b->pos);
	}
	be32enc(b->page + BS - 8, (BS - 8 - b->leaf) / 8);
}

/* Convert a private shortform inode into an XDB3 image. The caller
 * logs both the allocation and the full directory in the same commit. */
static int
promote_dir(struct volume *fs, struct node *parent, uint8_t *dir,
	    struct changes *c, struct block_image *b, struct componentname *cn,
	    uint64_t ino, unsigned type)
{
	uint8_t *fork = dir + CORE, *updated;
	unsigned offset;
	int e = shortform_validate(dir, &offset);
	if (e)
		return e;
	unsigned width = fork[1] ? 8 : 4;
	c->directory_page = true;
	c->shrink = false;
	e = layout_prepare(fs, parent, c, 1, &updated, &b->disk);
	if (e)
		return e;
	b->page = g_malloc(BS, M_WAITOK);
	memset(b->page, 0, BS);
	b->pos = 64;
	b->leaf = BS - 8;
	be32enc(b->page, 0x58444233);
	be64enc(b->page + 8, b->disk * 8);
	memcpy(b->page + 24, fs->uuid, 16);
	be64enc(b->page + 40, parent->ino);
	if ((e = add_record(b, parent->ino, (const uint8_t *)".", 1, 2)) ||
	    (e = add_record(b, shortform_get_inode(fork + 2, width), (const uint8_t *)"..", 2, 2)))
		return e;
	unsigned at = 2 + width;
	for (unsigned i = 0; i < fork[0]; i++) {
		if (at + 4 + width > parent->size || at + 4 + width + fork[at] > parent->size)
			return EIO;
		unsigned len = fork[at];
		uint8_t *entry = fork + at;
		if (len == cn->cn_namelen &&
		    !memcmp(entry + 3, cn->cn_nameptr, len))
			return EEXIST;
		if ((e = add_record(b, shortform_get_inode(entry + 4 + len, width), entry + 3, len,
				    entry[3 + len])))
			return e;
		at += 4 + width + len;
	}
	if (at != parent->size)
		return EIO;
	if ((e = add_record(b, ino, (const uint8_t *)cn->cn_nameptr,
			    cn->cn_namelen, type)))
		return e;
	finish_block(b);
	memset(fork, 0, root_space(dir));
	memcpy(fork, updated + CORE, 16);
	dir[5] = EXTENTS;
	be64enc(dir + 24, 1);
	be64enc(dir + 56, BS);
	be64enc(dir + 64, 1);
	return 0;
}

/* Only an existing one-block directory can use this path. Never treat
 * the first data block of a leaf-format directory as a block directory. */
static int
edit_block(struct volume *fs, struct node *dir, struct block_image *b,
	   struct componentname *cn, uint64_t ino, unsigned type,
	   bool deleting, struct componentname *rename_to, uint64_t replace_ino,
	   unsigned replace_type)
{
	uint8_t *old = NULL;
	if (dir->size != BS || dir->count != 1 ||
	    map_block(fs, dir, 0, &b->disk) || !b->disk ||
	    owner_check(fs, b->disk, 1, dir->ino, 0))
		return EOPNOTSUPP;
	int e = read_block(fs, b->disk, &old);
	if (e)
		return e;
	e = EIO;
	unsigned count = be32dec(old + BS - 8), stale = be32dec(old + BS - 4);
	if (be32dec(old) != 0x58444233 || !valid_crc(old, BS, 4) ||
	    be64dec(old + 8) != b->disk * 8 || memcmp(old + 24, fs->uuid, 16) ||
	    be64dec(old + 40) != dir->ino || count > (BS - 72) / 8 ||
	    stale > count)
		goto out;
	b->page = g_malloc(BS, M_WAITOK);
	memset(b->page, 0, BS);
	memcpy(b->page, old, 48);
	b->pos = 64;
	b->leaf = BS - 8;
	unsigned end = BS - 8 - count * 8, live = 0;
	bool found = false, replaced = false;
	for (unsigned pos = 64; pos < end;) {
		uint8_t *r = old + pos;
		bool unused = be16dec(r) == 0xffff;
		if (!unused && end - pos < 16)
			goto out;
		unsigned step =
		    unused ? be16dec(r + 2) : roundup2(12 + r[8], 8);
		if (step < 8 || step % 8 || step > end - pos ||
		    be16dec(r + step - 2) != pos)
			goto out;
		if (!unused) {
			live++;
			if (r[8] == cn->cn_namelen &&
			    !memcmp(r + 9, cn->cn_nameptr, r[8])) {
				if (!deleting) {
					e = EEXIST;
					goto out;
				}
				if (found || be64dec(r) != ino ||
				    r[9 + r[8]] != (type))
					goto out;
				found = true;
			} else if (rename_to && replace_ino &&
			    r[8] == rename_to->cn_namelen &&
			    !memcmp(r + 9, rename_to->cn_nameptr, r[8])) {
				if (replaced || be64dec(r) != replace_ino ||
				    r[9 + r[8]] != replace_type)
					goto out;
				replaced = true;
			} else {
				int err = add_record(b, be64dec(r), r + 9, r[8],
						     r[9 + r[8]]);
				if (err) {
					e = err;
					goto out;
				}
			}
		}
		pos += step;
	}
	if (live != count - stale || found != deleting ||
	    replaced != (replace_ino != 0))
		goto out;
	if (rename_to) {
		cn = rename_to;
		deleting = false;
	}
	if (!deleting &&
	    (e = add_record(b, ino, (const uint8_t *)cn->cn_nameptr,
			    cn->cn_namelen, type)))
		goto out;
	finish_block(b);
	e = 0;
out:
	g_free(old);
	return e;
}
