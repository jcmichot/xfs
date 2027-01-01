/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * XFS V4 update path. All changes are serialized by inode_lock. Never
 * reinterpret a v2 inode, AG header or btree as a checksummed V5 object.
 * The log uses buffer items, with one full block per inode cluster slice.
 */
#define V4_LEAF ((BS - 16) / 8)

struct v4_item {
	uint64_t sector;
	unsigned bytes, type;
	uint8_t *data;
};
struct v4_tx {
	struct volume *fs;
	unsigned count;
	bool directory_mappings_changed;
	struct v4_item item[V4_MAX_ITEMS];
	uint64_t chunk; /* New V4 inode chunk, zero when not allocated. */
};
struct v4_extent {
	uint64_t off, disk;
	unsigned len;
	bool unwritten;
};

static void
v4_discard(struct v4_tx *tx)
{
	while (tx->count)
		g_free(tx->item[--tx->count].data);
}

/*
 * A retry may have modified an already-staged AG header or tree node.
 * Preserve existing buffer addresses (callers may hold pointers into
 * them), and restore their bytes before trying a different AG.
 */
struct v4_savepoint {
	unsigned count;
	uint64_t chunk;
	uint8_t *copy;
};

static void
v4_save(struct v4_tx *tx, struct v4_savepoint *sp)
{
	sp->count = tx->count;
	sp->chunk = tx->chunk;
	sp->copy = sp->count ? g_malloc(sp->count * BS, M_WAITOK) : NULL;
	for (unsigned i = 0; i < sp->count; i++)
		memcpy(sp->copy + i * BS, tx->item[i].data, tx->item[i].bytes);
}

static void
v4_restore(struct v4_tx *tx, const struct v4_savepoint *sp)
{
	while (tx->count > sp->count)
		g_free(tx->item[--tx->count].data);
	for (unsigned i = 0; i < sp->count; i++)
		memcpy(tx->item[i].data, sp->copy + i * BS, tx->item[i].bytes);
	tx->chunk = sp->chunk;
}

static void
v4_unsave(struct v4_savepoint *sp)
{
	if (sp->copy)
		g_free(sp->copy);
}

/* Sector granularity for the three AG headers. Never alias them with
 * a full block or let an invalid pointer address the internal log. */
static bool
v4_range(struct volume *fs, uint64_t disk, unsigned len)
{
	return len && disk < fs->blocks && len <= fs->blocks - disk &&
	       disk % fs->agsize >= 4 && len <= fs->agsize - disk % fs->agsize &&
	       (disk + len <= fs->logbase || disk >= fs->logbase + fs->logblocks);
}

static int
v4_get(struct v4_tx *tx, uint64_t sector, unsigned type, uint8_t **out)
{
	struct volume *fs = tx->fs;
	unsigned bytes = type == 0x2000 || type == 0x4000 || type == 0x5000 ||
				 type == 0x5800 || type == 0x6800 || type == 0x6000 ||
				 type == 0x7000 || type == 0x7800
			     ? BS
			     : 512;
	if (sector / 8 >= fs->blocks ||
	    (bytes == BS && (sector % 8 || !(sector / 8 % fs->agsize))) ||
	    (bytes == 512 && sector / 8 % fs->agsize) ||
	    (sector / 8 >= fs->logbase && sector / 8 < fs->logbase + fs->logblocks))
		return EIO;
	for (unsigned i = 0; i < tx->count; i++) {
		struct v4_item *b = &tx->item[i];
		if (b->sector == sector) {
			if (type != b->type)
				return EIO;
			*out = b->data;
			return 0;
		}
	}
	if (tx->count == V4_MAX_ITEMS)
		return EOPNOTSUPP;
	int error = 0;
	uint8_t *p = g_read_data(fs->cp, sector * 512, bytes, &error);
	if (!p)
		return error ? error : EIO;
	tx->item[tx->count++] = (struct v4_item){sector, bytes, type, p};
	*out = p;
	return 0;
}

/* A retired metadata block must not be written as a live buffer after
 * it is returned to the free-space trees. Drop the private transaction
 * image, if present, before the allocator can reuse that address. */
static int
v4_forget_page(struct v4_tx *tx, uint64_t disk, unsigned type, bool required)
{
	for (unsigned slot = 0; slot < tx->count; slot++) {
		struct v4_item *item = &tx->item[slot];
		if (item->sector != disk * 8)
			continue;
		if (item->type != type || item->bytes != BS)
			return EIO;
		g_free(item->data);
		memmove(item, item + 1, (tx->count - slot - 1) * sizeof(*item));
		tx->count--;
		return 0;
	}
	return required ? EIO : 0;
}

/* Return a private copy of a staged page, or read the home location.
 * This is needed when two edits in one rename use the same BMAP. */
static int
v4_read_staged(struct v4_tx *tx, uint64_t disk, unsigned type, uint8_t **out)
{
	for (unsigned slot = 0; slot < tx->count; slot++) {
		const struct v4_item *item = &tx->item[slot];
		if (item->sector != disk * 8)
			continue;
		if (item->type != type || item->bytes != BS)
			return EIO;
		*out = g_malloc(BS, M_WAITOK);
		memcpy(*out, item->data, BS);
		return 0;
	}
	return read_block(tx->fs, disk, out);
}

static int v4_prepare_chunk(struct v4_tx *);

static int
v4_commit(struct v4_tx *tx)
{
	struct volume *fs = tx->fs;
	if (tx->chunk) {
		int error = v4_prepare_chunk(tx);
		if (error)
			return error;
	}
	uint32_t tid = fs->next ^ 0x58465334;
	/* Allow a full block plus both item headers. The emitter splits
	 * oversized transactions at operation boundaries. */
	unsigned staging = MAX(16 * BS, 1024 + tx->count * (BS + 48));
	uint8_t *h = g_malloc(staging, M_WAITOK | M_ZERO);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	le32enc(p + 12, tx->count);
	p += 16;
	for (unsigned i = 0; i < tx->count; i++) {
		struct v4_item *b = &tx->item[i];
		p = log_prefix(p, tid, b->sector, b->bytes / 512, b->type, b->data,
			       b->bytes);
	}
	int e = finish_transaction(fs, h, p, tid, tx->count * 2);
	for (unsigned i = 0; !e && i < tx->count; i++) {
		struct v4_item *b = &tx->item[i];
		e = g_write_data(fs->cp, b->sector * 512, b->data, b->bytes);
		if (!b->sector && !e)
			fs->freeblocks = be64dec(b->data + 144);
	}
	if (!e)
		e = g_io_flush(fs->cp);
	if (e) {
		fs->failed = true;
		return e;
	}
	/* Invalidate cached metadata without transferring buffer ownership. */
	struct cache *c = fs->cache;
	for (unsigned i = 0; i < tx->count; i++) {
		uint64_t block = tx->item[i].sector / 8;
		struct line **slot = &c->meta[(block ^ (block >> 9)) % META_LINES];
		mtx_lock(&c->lock);
		struct line *old = *slot;
		*slot = NULL;
		mtx_unlock(&c->lock);
		drop_line(old);
	}
	return 0;
}

static int
v4_inode(struct v4_tx *tx, uint64_t ino, struct node *old, uint8_t **ip)
{
	struct volume *fs = tx->fs;
	uint64_t block;
	if (physical(fs, ino >> fs->inoplog, &block) || !v4_range(fs, block, 1))
		return EIO;
	uint8_t *p;
	int e = v4_get(tx, block * 8, 0x4000, &p);
	if (e)
		return e;
	p += (ino & ((1U << fs->inoplog) - 1)) * fs->isize;
	if (be16dec(p) != 0x494e || p[4] != 2 ||
	    (old ? memcmp(old->data, p, fs->isize) : be16dec(p + 2)))
		return EIO;
	*ip = p;
	return 0;
}

static int
v4_stamp(uint8_t *ip, bool create)
{
	struct timespec t;
	nanotime(&t);
	if (t.tv_sec > INT32_MAX || t.tv_sec < INT32_MIN)
		return EOVERFLOW;
	for (int k = create ? 32 : 40; k <= 48; k += 8) {
		be32enc(ip + k, t.tv_sec);
		be32enc(ip + k + 4, t.tv_nsec);
	}
	return 0;
}

static int
v4_header(struct v4_tx *tx, unsigned ag, bool inode, uint8_t **out)
{
	struct volume *fs = tx->fs;
	uint64_t base = (uint64_t)ag * fs->agsize;
	if (ag >= fs->agcount || base >= fs->blocks)
		return EIO;
	int e = v4_get(tx, base * 8 + (inode ? 2 : 1), inode ? 0x3800 : 0x2800, out);
	if (e)
		return e;
	uint8_t *p = *out;
	if (be32dec(p) != (inode ? 0x58414749 : 0x58414746) || be32dec(p + 4) != 1 ||
	    be32dec(p + 8) != ag ||
	    be32dec(p + 12) != MIN(fs->agsize, fs->blocks - base))
		return EIO;
	return 0;
}

#include "v4space.inc"

static int
v4_alloc(struct v4_tx *tx, unsigned home, unsigned len, uint64_t *disk)
{
	struct volume *fs = tx->fs;
	int result = ENOSPC;
	struct v4_savepoint sp;
	v4_save(tx, &sp);
	for (unsigned k = 0; k < fs->agcount; k++) {

		unsigned ag = ((uint64_t)home + k) % fs->agcount;
		int e = v4_space(tx, ag, len, disk, false);
		if (e != ENOSPC && e != EOPNOTSUPP) {
			v4_unsave(&sp);
			return e;
		}
		if (e == EOPNOTSUPP)
			result = e;
		v4_restore(tx, &sp);
	}
	v4_unsave(&sp);
	return result;
}

#include "v4bmap.inc"

/* Never expose stale bytes after truncate followed by sparse growth. */
static int
v4_zero_tail(struct volume *fs, struct node *n)
{
	if (!(n->size % BS))
		return 0;
	unsigned run = 1;
	uint64_t disk;
	int e = map_run(fs, n, n->size / BS, &disk, &run);
	if (e || !disk)
		return e;
	uint8_t *p;
	if ((e = read_block(fs, disk, &p)))
		return e;
	memset(p + n->size % BS, 0, BS - n->size % BS);
	e = g_write_data(fs->cp, disk * BS, p, BS);
	g_free(p);
	return e;
}

#include "v4trim.inc"

/* Data is staged before taking the mount lock. A request spans either
 * one initialized run or a hole. xw_write splits at those boundaries. */
static int
v4_change(struct vnode *vp, struct uio *u, uint64_t size)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	struct v4_tx tx = {.fs = fs};
	struct v4_tree tree = {0};
	struct v4_branch branch = {0};
	/* Use the path-based writer before the bounded small-tree rebuild
	 * would exhaust its leaf array or the inode's root capacity. */
	unsigned root_entries = be16dec(n->data + V4_CORE + 2);
	unsigned root_capacity = n->forklen >= 4 ? (n->forklen - 4) / 16 : 0;
	bool deep = n->data[5] == BTREE &&
	    (be16dec(n->data + V4_CORE) > 1 || root_entries > V4_MAX_LEAVES ||
	     (u && (root_entries == V4_MAX_LEAVES || root_entries == root_capacity)));
	if (!deep && n->count > V4_MAX_RECS)
		return EOPNOTSUPP;
	unsigned nr = deep ? V4_BMAP_CAP : n->count;
	struct v4_extent *v = malloc((nr + 2) * sizeof(*v), M_XRO, M_WAITOK);
	uint8_t *ip, *src = NULL;
	uint64_t pos = u ? u->uio_offset : 0;
	unsigned bytes = u ? u->uio_resid : 0;
	int e;
	if (u) {
		src = g_malloc(bytes, M_WAITOK);
		e = uiomove(src, bytes, u);
		if (e)
			goto done;
		size = MAX(n->size, pos + bytes);
	}
	if ((e = vinvalbuf(vp, 0, 0, 0)))
		goto done;
	sx_xlock(&fs->inode_lock);
	if (fs->failed) {
		e = EIO;
		goto out;
	}
	if ((e = v4_inode(&tx, n->ino, n, &ip)))
		goto out;
	if (deep) {
		tree.branch = &branch;
		e = v4_branch_read(&tx, n, ip, &branch, u ? pos / BS : UINT64_MAX, v);
		if (e)
			goto out;
		nr = branch.old_record_count;
	} else if ((e = v4_decode(fs, n, &tree, v)))
		goto out;
	if (u) {
		uint64_t first = pos / BS, disk;
		unsigned len = howmany(pos % BS + bytes, BS), i = 0;
		while (i < nr && v[i].off + v[i].len <= first)
			i++;
		bool hole = i == nr || first < v[i].off;
		if (hole) {
			if (i < nr && first + len > v[i].off) {
				e = EIO;
				goto out;
			}
			unsigned home = n->ino >> (fs->aglog + fs->inoplog);
			if ((e = v4_alloc(&tx, home, len, &disk)))
				goto out;
			memmove(v + i + 1, v + i, (nr - i) * sizeof(*v));
			v[i] = (struct v4_extent){first, disk, len, false};
			nr++;
		} else {
			if (first + len > v[i].off + v[i].len) {
				e = EIO;
				goto out;
			}
			disk = v[i].disk + first - v[i].off;
			if (v[i].unwritten) {
				v4_initialize(v, &nr, i, first, len);
				hole = true;
			}
		}
		if ((e = v4_encode(&tx, &tree, n, ip, v, nr, size)))
			goto out;
		if (pos > n->size && (e = v4_zero_tail(fs, n)))
			goto out;
		unsigned copied = 0;
		for (unsigned j = 0; j < len; j++) {
			unsigned skip = j ? 0 : pos % BS;
			unsigned take = MIN(bytes - copied, BS - skip);
			/* Batch whole blocks within the provider transfer limit. */
			if (take == BS) {
				unsigned limit =
				    MIN(maxphys, vp->v_mount->mnt_iosize_max) / BS;
				unsigned run =
				    MIN(MAX(limit, 1U), (bytes - copied) / BS);
				e = g_write_data(fs->cp, (disk + j) * BS,
						 src + copied, run * BS);
				if (e)
					goto out;
				copied += run * BS;
				j += run - 1;
				continue;
			}
			uint8_t *p;
			if (hole)
				p = g_malloc(BS, M_WAITOK | M_ZERO);
			else if ((e = read_block(fs, disk + j, &p)))
				goto out;
			memcpy(p + skip, src + copied, take);
			e = g_write_data(fs->cp, (disk + j) * BS, p, BS);
			g_free(p);
			if (e)
				goto out;
			copied += take;
		}
	} else {
		uint64_t keep = howmany(size, BS);
		while (nr && v[nr - 1].off + v[nr - 1].len > keep) {
			struct v4_extent *r = &v[nr - 1];
			unsigned left = keep > r->off ? keep - r->off : 0;
			uint64_t disk = r->disk + left;
			if ((e = v4_space(&tx, disk / fs->agsize, r->len - left,
					  &disk, true)))
				goto out;
			r->len = left;
			if (!left)
				nr--;
		}
		if ((e = v4_encode(&tx, &tree, n, ip, v, nr, size)))
			goto out;
		if (size > n->size && (e = v4_zero_tail(fs, n)))
			goto out;
	}
	if (!(e = v4_commit(&tx))) {
		memcpy(n->data, ip, fs->isize);
		n->size = size;
		n->count = be32dec(ip + 76);
	}
out:
	v4_discard(&tx);
	sx_xunlock(&fs->inode_lock);
	if (!e)
		vnode_pager_setsize(vp, n->size);
done:
	free(v, M_XRO);
	if (src)
		g_free(src);
	return e;
}

#include "v4inobt.inc"

#include "v4chunk.inc"

/* Allocate an initialized, unused v2 inode from the parent AG. V4 has
 * neither sparse inode chunks nor a free-inode secondary index. */
static int
v4_claim(struct v4_tx *tx, unsigned ag, uint64_t *ino, uint8_t **ip)
{
	struct volume *fs = tx->fs;
	uint8_t *a, *sb;
	int e = v4_header(tx, ag, true, &a);
	if (e)
		return e;
	unsigned height = be32dec(a + 24), total = be32dec(a + 28);
	if (!height || height > V4_IB_HEIGHT)
		return EOPNOTSUPP;
	if ((e = v4_get(tx, 0, 0x9000, &sb)))
		return e;
	uint64_t available = be64dec(sb + 136);
	if (total > be32dec(a + 16) || (be32dec(a + 16) % 64) ||
	    be32dec(sb) != XROOT || available < total ||
	    available > be64dec(sb + 128))
		return EIO;
	uint8_t *pick = NULL;
	unsigned hint_slot = ag % nitems(fs->v4_inode_hints);
	if (total) {
		/* V4 has no FINOBT. For a large AG with only a few available
		 * inodes, a left-to-right scan per allocation is wasteful.
		 * The mount-local hint and AGI newino are advisory only. */
		uint32_t hint = fs->v4_inode_hints[hint_slot].allocation_group_plus_one ==
		    ag + 1 ? fs->v4_inode_hints[hint_slot].chunk_start_inode :
		    be32dec(a + 32);
		e = v4_ib_hint_record(tx, ag, a, hint, &pick);
		if (e == ENOENT)
			e = v4_ib_free_record(tx, ag, a, &pick);
		if (e)
			return e;
	} else {
		if ((e = v4_add_chunk(tx, ag, a, sb, &pick)))
			return e;
		total = 64;
		available += 64;
	}
	if (!pick || !be64dec(pick + 8))
		return EIO;
	uint64_t mask = be64dec(pick + 8);
	unsigned bit = __builtin_ctzll(mask);
	*ino = ((uint64_t)ag << (fs->aglog + fs->inoplog)) |
	       ((uint64_t)be32dec(pick) + bit);
	if ((e = v4_inode(tx, *ino, NULL, ip)))
		return e;
	be64enc(pick + 8, mask & (mask - 1));
	be32enc(pick + 4, be32dec(pick + 4) - 1);
	be32enc(a + 28, total - 1);
	be64enc(sb + 136, available - 1);
	/* A rollback can invalidate this advisory key, but it cannot
	 * publish incorrect metadata: a subsequent lookup revalidates it. */
	fs->v4_inode_hints[hint_slot].allocation_group_plus_one = ag + 1;
	fs->v4_inode_hints[hint_slot].chunk_start_inode = be32dec(pick);
	return 0;
}

/* A directory can outlive the free inode supply of its AG. Do not
 * consume transaction slots for the skipped allocation groups. */
static int
v4_find_inode(struct v4_tx *tx, unsigned home, uint64_t *ino, uint8_t **ip)
{
	struct volume *fs = tx->fs;
	int result = ENOSPC;
	struct v4_savepoint sp;
	v4_save(tx, &sp);
	for (unsigned i = 0; i < fs->agcount; i++) {

		unsigned ag = ((uint64_t)home + i) % fs->agcount;
		int e = v4_claim(tx, ag, ino, ip);
		if (e != ENOSPC && e != EOPNOTSUPP) {
			v4_unsave(&sp);
			return e;
		}
		if (e == EOPNOTSUPP)
			result = e;
		v4_restore(tx, &sp);
	}
	v4_unsave(&sp);
	return result;
}

/* Repack the parent and all existing inode numbers when inserting the
 * first large inode. Source and destination live in separate snapshots. */
static int
v4_insert(struct volume *fs, struct node *n, struct componentname *cn, uint8_t *dir,
	  uint64_t ino, unsigned entry_type)
{
	const uint8_t *old = n->data + V4_CORE;
	uint8_t *sf = dir + V4_CORE;
	if (n->size < 6 || old[0] == 255)
		return EIO;
	unsigned before = old[1] ? 8 : 4;
	unsigned width = old[1] || ino > UINT32_MAX ? 8 : 4;
	unsigned extra =
	    (width - before) * (1 + old[0]) + 3 + cn->cn_namelen + fs->ftype + width;
	if (n->size < 2 + before || n->size + extra > n->forklen)
		return EOPNOTSUPP;
	unsigned src = 2, dst = 2, offset = 48, large = 0;
	for (unsigned i = 0; i <= old[0]; i++) {
		if (i) {
			if (src + 3 > n->size || !old[src] ||
			    be16dec(old + src + 1) < offset)
				return EIO;
			unsigned len = 3 + old[src] + fs->ftype;
			if (src + len > n->size)
				return EIO;
			offset = be16dec(old + src + 1) + roundup2(len + 8, 8);
			memcpy(sf + dst, old + src, len);
			dst += len;
			src += len;
		}
		if (src + before > n->size)
			return EIO;
		uint64_t id = before == 8 ? be64dec(old + src) : be32dec(old + src);
		large += id > UINT32_MAX;
		if (width == 8)
			be64enc(sf + dst, id);
		else
			be32enc(sf + dst, id);
		src += before;
		dst += width;
	}
	if (src != n->size || large != old[1])
		return EIO;
	if (offset + roundup2(11 + cn->cn_namelen + fs->ftype, 8) + 8 * (sf[0] + 4) +
		8 >
	    BS)
		return EOPNOTSUPP;
	sf[0]++;
	sf[1] += ino > UINT32_MAX;
	sf[dst] = cn->cn_namelen;
	be16enc(sf + dst + 1, offset);
	memcpy(sf + dst + 3, cn->cn_nameptr, cn->cn_namelen);
	dst += 3 + cn->cn_namelen;
	if (fs->ftype)
		sf[dst++] = entry_type;
	if (width == 8)
		be64enc(sf + dst, ino);
	else
		be32enc(sf + dst, ino);
	be64enc(dir + 56, dst + width);
	return 0;
}

#include "v4dir.inc"

/* Only the supported ordinary namespace profile is writable.  Directory
 * and inode forks are checked again by the transaction-specific editors. */
static bool
v4_mutable_inode(struct volume *fs, struct node *inode)
{
	const uint8_t *bytes = inode->data;
	return fs->v4write && (be32dec(bytes + 16) || inode->orphan) &&
	    !be16dec(bytes + 90) && !be32dec(bytes + 20) &&
	    (!bytes[82] || (bytes[83] == EXTENTS && !be16dec(bytes + 80)));
}

static bool
v4_namespace_inode(struct volume *fs, struct node *inode)
{
	return be32dec(inode->data + 16) && v4_mutable_inode(fs, inode);
}

static bool
v4_name_valid(const struct componentname *name)
{
	return name->cn_namelen && name->cn_namelen <= 255 &&
	    !(name->cn_namelen == 1 && name->cn_nameptr[0] == '.') &&
	    !(name->cn_namelen == 2 && !memcmp(name->cn_nameptr, "..", 2));
}

static void
v4_refresh_inode(struct volume *fs, struct node *inode, const uint8_t *bytes)
{
	inode->size = be64dec(bytes + 56);
	inode->count = be32dec(bytes + 76);
	memcpy(inode->data, bytes, fs->isize);
}

/*
 * Regular files, empty shortform directories and symbolic links share
 * the same v2 inode claim and DIR2 insertion transaction. A remote
 * symlink has one raw data block (V4 has no XSLM header); flush its
 * bytes before publishing the allocation and name in the journal.
 */
static int
v4_create_name(struct vnode *dvp, struct vnode **result,
    struct componentname *cn, struct vattr *attributes, unsigned entry_type,
    const char *target)
{
	struct node *parent = NODE(dvp);
	struct volume *fs = VOL(dvp);
	struct v4_tx tx = {.fs = fs};
	unsigned home = parent->ino >> (fs->aglog + fs->inoplog);
	uint8_t *directory, *inode;
	uint64_t inode_number, remote_block = 0;
	uint8_t *remote_data = NULL;
	int error;

	if ((dvp->v_mount->mnt_flag & MNT_RDONLY) || cn->cn_cred->cr_uid)
		return EROFS;
	if (!v4_namespace_inode(fs, parent) || !v4_name_valid(cn))
		return EOPNOTSUPP;
	bool is_directory = entry_type == XFT_DIR;
	bool is_link = entry_type == XFT_SYMLINK;
	size_t target_length = is_link && target ? strlen(target) : 0;
	if (is_link && (!target_length || target_length >= MAXPATHLEN))
		return target_length ? ENAMETOOLONG : EINVAL;
	if (is_directory && be32dec(parent->data + 16) == UINT32_MAX)
		return EMLINK;

	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&tx, parent->ino, parent, &directory);
	if (error || (error = v4_find_inode(&tx, home, &inode_number, &inode)) ||
	    (error = v4_dir_insert(&tx, parent, directory, cn, inode_number,
	    entry_type)))
		goto out;

	uint32_t generation = be32dec(inode + 92);
	memset(inode, 0, fs->isize);
	be16enc(inode, 0x494e);
	be16enc(inode + 2, (is_directory ? S_IFDIR : is_link ? S_IFLNK : S_IFREG) |
	    (attributes->va_mode & 0777));
	inode[4] = 2;
	inode[5] = inode[83] = EXTENTS;
	be32enc(inode + 12, (be16dec(directory + 2) & S_ISGID) ?
	    be32dec(directory + 12) : cn->cn_cred->cr_gid);
	be32enc(inode + 16, is_directory ? 2 : 1);
	be32enc(inode + 92, generation);
	be32enc(inode + 96, UINT32_MAX);

	if (is_directory) {
		unsigned parent_width = parent->ino > UINT32_MAX ? 8 : 4;
		inode[5] = LOCAL;
		inode[V4_CORE + 1] = parent_width == 8;
		if (parent_width == 8)
			be64enc(inode + V4_CORE + 2, parent->ino);
		else
			be32enc(inode + V4_CORE + 2, parent->ino);
		be64enc(inode + 56, 2 + parent_width);
		be32enc(directory + 16, be32dec(directory + 16) + 1);
	} else if (is_link) {
		be64enc(inode + 56, target_length);
		if (target_length <= fs->isize - V4_CORE) {
			inode[5] = LOCAL;
			memcpy(inode + V4_CORE, target, target_length);
		} else {
			unsigned inode_ag = inode_number >> (fs->aglog + fs->inoplog);
			if ((error = v4_alloc(&tx, inode_ag, 1, &remote_block)))
				goto out;
			struct v4_extent extent = {0, remote_block, 1, false};
			if ((error = v4_pack(fs, inode + V4_CORE, &extent)))
				goto out;
			be32enc(inode + 76, 1);
			be64enc(inode + 64, 1);
			remote_data = g_malloc(BS, M_WAITOK | M_ZERO);
			memcpy(remote_data, target, target_length);
		}
	}
	if ((error = v4_stamp(inode, true)) ||
	    (error = v4_stamp(directory, false)))
		goto out;
	if (remote_data) {
		error = g_write_data(fs->cp, remote_block * BS, remote_data, BS);
		if (!error)
			error = g_io_flush(fs->cp);
		if (error)
			goto out;
	}
	if (!(error = v4_commit(&tx)))
		v4_refresh_inode(fs, parent, directory);
out:
	if (remote_data)
		g_free(remote_data);
	v4_discard(&tx);
	sx_xunlock(&fs->inode_lock);
	if (error)
		return error;
	cache_purge_negative(dvp);
	return VFS_VGET(dvp->v_mount, inode_number, LK_EXCLUSIVE, result);
}

/* Link count changes do not allocate another inode, and preserve the
 * source data fork in the shared inode. */
static int
v4_hardlink(struct vnode *dvp, struct vnode *source, struct componentname *cn)
{
	struct volume *fs = VOL(dvp);
	struct node *parent = NODE(dvp), *file = NODE(source);
	unsigned entry_type = source->v_type == VREG ? XFT_REG :
	    source->v_type == VLNK ? XFT_SYMLINK : 0;
	struct v4_tx tx = {.fs = fs};
	uint8_t *directory, *inode;
	int error;

	if (dvp->v_mount != source->v_mount)
		return EXDEV;
	if ((dvp->v_mount->mnt_flag & MNT_RDONLY) || cn->cn_cred->cr_uid)
		return EROFS;
	if (!entry_type || !v4_namespace_inode(fs, parent) ||
	    !v4_namespace_inode(fs, file) || !v4_name_valid(cn))
		return EOPNOTSUPP;
	if (be32dec(file->data + 16) >= 0x7fffffff)
		return EMLINK;
	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&tx, parent->ino, parent, &directory);
	if (!error)
		error = v4_inode(&tx, file->ino, file, &inode);
	if (!error)
		error = v4_dir_insert(&tx, parent, directory, cn, file->ino, entry_type);
	if (!error) {
		be32enc(inode + 16, be32dec(inode + 16) + 1);
		struct timespec now;
		nanotime(&now);
		if (now.tv_sec < INT32_MIN || now.tv_sec > INT32_MAX)
			error = EOVERFLOW;
		else {
			be32enc(inode + 48, now.tv_sec);
			be32enc(inode + 52, now.tv_nsec);
			error = v4_stamp(directory, false);
		}
	}
	if (!error && !(error = v4_commit(&tx))) {
		v4_refresh_inode(fs, parent, directory);
		v4_refresh_inode(fs, file, inode);
	}
	v4_discard(&tx);
	sx_xunlock(&fs->inode_lock);
	if (!error)
		cache_purge_negative(dvp);
	return error;
}

static int
v4_set_metadata(struct vnode *vp, const struct vattr *attributes)
{
	struct volume *fs = VOL(vp);
	struct node *node = NODE(vp);
	struct v4_tx tx = {.fs = fs};
	uint8_t *inode;
	int error;

	if (!v4_mutable_inode(fs, node) ||
	    (attributes->va_mode != (u_short)VNOVAL &&
	     (attributes->va_mode & ~01777U)) ||
	    attributes->va_birthtime.tv_sec != VNOVAL)
		return EOPNOTSUPP;
	struct timespec now;
	nanotime(&now);
	const struct timespec *times[] = {
	    &attributes->va_atime, &attributes->va_mtime, &now};
	for (unsigned i = 0; i < nitems(times); i++)
		if (times[i]->tv_sec != VNOVAL &&
		    (times[i]->tv_sec < INT32_MIN || times[i]->tv_sec > INT32_MAX ||
		     times[i]->tv_nsec < 0 || times[i]->tv_nsec >= 1000000000))
			return EOVERFLOW;
	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&tx, node->ino, node, &inode);
	if (!error) {
		if (attributes->va_mode != (u_short)VNOVAL)
			be16enc(inode + 2, (be16dec(inode + 2) & S_IFMT) |
			    attributes->va_mode);
		if (attributes->va_uid != (uid_t)VNOVAL)
			be32enc(inode + 8, attributes->va_uid);
		if (attributes->va_gid != (gid_t)VNOVAL)
			be32enc(inode + 12, attributes->va_gid);
		for (unsigned i = 0; i < nitems(times); i++)
			if (times[i]->tv_sec != VNOVAL) {
				be32enc(inode + 32 + 8 * i, times[i]->tv_sec);
				be32enc(inode + 36 + 8 * i, times[i]->tv_nsec);
			}
		error = v4_commit(&tx);
		if (!error)
			v4_refresh_inode(fs, node, inode);
	}
	v4_discard(&tx);
	sx_xunlock(&fs->inode_lock);
	return error;
}

#include "v4namespace.inc"
