/* SPDX-License-Identifier: BSD-2-Clause
 * V5 same-directory rename in a leaf-format directory.
 * The caller owns the directory lock, inode lock and transaction buffers.
 * The source removal and destination insertion/retargeting are committed
 * together. Never remove the destination as a separate transaction.
 */

/* Insert the new name into a staged Leaf1 after removing the old name.
 * Prefer the original data page, then an existing page with free space.
 * No allocation or index conversion is needed for rsync's shorter names.
 */
static int
leaf1_rename(struct volume *fs, struct node *n, uint8_t *ip,
	struct block_image *b, struct leaf_image *l,
	struct componentname *from, struct componentname *to, uint64_t ino,
	unsigned type)
{
	l->defer_leaf1_refill = true;
	int e = leaf_edit(fs, n, ip, b, l, NULL, from, ino, type, true);
	if (e)
		return e;
	uint8_t *index = l->page;
	if (l->node || be16dec(index + 8) != DA_LEAF1 ||
	    !l->pages || l->db >= l->pages)
		return EIO;
	unsigned count = be16dec(index + 56), pages = l->pages;
	if (64 + 8 * (count + 1) > BS - 4 - 2 * pages)
		return ENOSPC;
	uint8_t *best = index + BS - 4 - 2 * pages;
	unsigned db = l->db, need = roundup2(12 + to->cn_namelen, 8);
	uint8_t *data = b->page;
	if (be16dec(data + 50) < need) {
		for (db = 0; db < pages; db++)
			if (be16dec(best + 2 * db) >= need)
				break;
		if (db == pages)
			return ENOSPC;
		if (l->used >= nitems(l->extra))
			return ENOSPC;
		struct da_buffer *z = &l->extra[l->used++];
		z->type = 0x5800;
		z->bytes = BS;
		if ((e = large_page(fs, n, db, &z->disk, &z->p)))
			return e;
		data = z->p;
		if (!da_valid_data(fs, n, z->disk, data) ||
		    be16dec(data + 50) != be16dec(best + 2 * db))
			return EIO;
	}
	unsigned pos;
	if ((e = da_place(data, to, ino, type, &pos)))
		return e;
	be16enc(best + 2 * db, be16dec(data + 50));
	uint32_t hash = name_hash(to);
	unsigned j = count;
	while (j && be32dec(index + 64 + 8 * (j - 1)) > hash) {
		memcpy(index + 64 + 8 * j, index + 64 + 8 * (j - 1), 8);
		j--;
	}
	be32enc(index + 64 + 8 * j, hash);
	be32enc(index + 68 + 8 * j, (db * BS + pos) / 8);
	be16enc(index + 56, count + 1);
	l->count = count + 1;
	return 0;
}

/* Retarget an existing ordinary-file entry without changing its name or
 * hash. The index may have compacted the source page, so find the full
 * name and old inode again in the staged data page before modifying it.
 */
static int
retarget_data(uint8_t *data, unsigned end, struct componentname *name,
	uint64_t old, uint64_t replacement, unsigned old_type, unsigned new_type)
{
	unsigned found = 0;
	for (unsigned off = 64; off < end;) {
		uint8_t *r = data + off;
		bool unused = be16dec(r) == 0xffff;
		if (!unused && end - off < 16)
			return EIO;
		unsigned step = unused ? be16dec(r + 2) :
		    roundup2(12 + r[8], 8);
		if (step < 8 || step % 8 || step > end - off ||
		    be16dec(r + step - 2) != off)
			return EIO;
		if (!unused && r[8] == name->cn_namelen &&
		    !memcmp(r + 9, name->cn_nameptr, r[8])) {
			if (found || be64dec(r) != old || r[9 + r[8]] != old_type)
				return EIO;
			found = off;
		}
		off += step;
	}
	if (!found)
		return EIO;
	be64enc(data + found, replacement);
	data[found + 9 + data[found + 8]] = new_type;
	return 0;
}

/* Lookup the destination in the unchanged tree. Remove the source, then
 * update the destination's inode number in the resulting private pages.
 * Refilling an emptied source page may move a different donor name.
 * Exclude the actual rename destination so its address remains stable.
 */
static int
rename_replace_indexed(struct volume *fs, struct node *n, uint8_t *ip,
	struct block_image *b, struct leaf_image *l, struct changes *c,
	struct vop_rename_args *ap, uint64_t victim)
{
	l->avoid_name = ap->a_tcnp;
	uint64_t source = NODE(ap->a_fvp)->ino;
	struct walk w = {.name = ap->a_tcnp};
	int e = block_dir(fs, n, &w);
	if (e)
		return e;
	if (w.found != victim || w.index < 64 ||
	    (uint64_t)w.index >= n->size)
		return EIO;
	unsigned db = w.index / BS;
	uint64_t disk;
	if (map_block(fs, n, db, &disk) || !disk ||
	    owner_check(fs, disk, 1, n->ino, db))
		return EIO;
	e = leaf_edit(fs, n, ip, b, l, c, ap->a_fcnp, source, namespace_type(ap->a_fvp->v_type), true);
	if (e)
		return e;
	uint8_t *data = b->disk == disk ? b->page : NULL;
	for (unsigned j = 0; j < l->used; j++)
		if (l->extra[j].disk == disk) {
			if (data || l->extra[j].type != 0x5800)
				return EIO;
			data = l->extra[j].p;
		}
	if (!data) {
		if (l->used >= nitems(l->extra))
			return ENOSPC;
		struct da_buffer *z = &l->extra[l->used++];
		z->disk = disk;
		z->type = 0x5800;
		z->bytes = BS;
		if ((e = read_block(fs, disk, &z->p)))
			return e;
		data = z->p;
		if (!da_valid_data(fs, n, disk, data))
			return EIO;
	}
	return retarget_data(data, BS, ap->a_tcnp, victim, source,
	    namespace_type(ap->a_tvp->v_type), namespace_type(ap->a_fvp->v_type));
}

/* Replace the destination pointer in a different directory without
 * changing its hash, index, or free space. For shortform, repack the
 * inode fork because replacing a low inode number can change its width.
 */
static int
retarget_parent(struct volume *fs, struct node *n, uint8_t *ip,
	struct block_image *b, struct componentname *cn, uint64_t victim,
	uint64_t source, unsigned old_type, unsigned new_type)
{
	if (ip[5] == LOCAL) {
		int e = erase_name(ip, cn, victim, old_type);
		return e ? e : insert_name(ip, cn, source, new_type);
	}
	struct walk w = {.name = cn};
	int e = block_dir(fs, n, &w);
	if (e)
		return e;
	if (w.found != victim || w.index < 64 || (uint64_t)w.index >= n->size)
		return EIO;
	unsigned db = w.index / BS;
	if (map_block(fs, n, db, &b->disk) || !b->disk ||
		owner_check(fs, b->disk, 1, n->ino, db))
		return EIO;
	if ((e = read_block(fs, b->disk, &b->page)))
		return e;
	uint8_t *data = b->page;
	unsigned end = BS;
	if (be32dec(data) == 0x58444233) {
		unsigned count = be32dec(data + BS - 8);
		if (n->count != 1 || n->size != BS ||
			count > (BS - 72) / 8 || be32dec(data + BS - 4) > count)
			return EIO;
		end -= 8 + count * 8;
	} else if (be32dec(data) != 0x58444433)
		return EIO;
	if (!valid_crc(data, BS, 4) || be64dec(data + 8) != b->disk * 8 ||
		memcmp(data + 24, fs->uuid, 16) || be64dec(data + 40) != n->ino)
		return EIO;
	return retarget_data(data, end, cn, victim, source, old_type, new_type);
}

/* Extra source-parent buffers for an atomic cross-parent replacement.
 * No source-directory allocation is necessary when removing a name.
 */
struct rename_source {
	struct node *dir;
	uint64_t disk;
	uint8_t *page, *ip;
	struct block_image image;
	struct leaf_image leaf;
};

static int
stage_rename_source(struct volume *fs, struct rename_source *s,
	struct vop_rename_args *ap)
{
	struct node *n = s->dir = NODE(ap->a_fdvp);
	if (n->ino < 128 || (!writable_dir(n) && !large_dir(n)) ||
		!empty_attribute_fork(n->data) || be16dec(n->data + 90) ||
		be64dec(n->data + 120) != 24)
		return EOPNOTSUPP;
	if (physical(fs, n->ino >> 3, &s->disk) ||
		owner_check(fs, s->disk, 1, (uint64_t)-7, 0))
		return EIO;
	int e = read_block(fs, s->disk, &s->page);
	if (e)
		return e;
	s->ip = s->page + (n->ino % 8) * 512;
	if (memcmp(s->ip, n->data, 512) || !valid_crc(s->ip, 512, 100))
		return EIO;
	struct componentname *cn = ap->a_fcnp;
	uint64_t ino = NODE(ap->a_fvp)->ino;
	unsigned type = namespace_type(ap->a_fvp->v_type);
	if (s->ip[5] == LOCAL)
		return erase_name(s->ip, cn, ino, type);
	if (n->count == 1)
		return edit_block(fs, n, &s->image, cn, ino, type, true, NULL, 0, 0);
	/* Refill a last-entry page in the namespace transaction, but
	 * defer optional mapping reclamation until after commitment. */
	return leaf_edit(fs, n, s->ip, &s->image, &s->leaf, NULL,
		cn, ino, type, true);
}

static unsigned
source_regions(const struct rename_source *s)
{
	return (s->ip[5] == LOCAL ? 3 : 2) + 2 * (s->image.page != NULL) +
		2 * (s->leaf.page != NULL) + 2 * s->leaf.used;
}

static uint8_t *
log_source(uint8_t *p, uint32_t tid, struct rename_source *s)
{
	p = creation_item(p, tid, s->ip, s->disk,
		s->ip[5] == LOCAL ? be64dec(s->ip + 56) : 0);
	if (s->image.page)
		p = log_prefix(p, tid, s->image.disk * 8, 8,
			s->leaf.page ? 0x5800 : 0x5000, s->image.page, BS);
	struct leaf_image *l = &s->leaf;
	if (l->page)
		p = log_prefix(p, tid, l->disk * 8, 8,
			l->node ? 0x7800 : 0x6800, l->page,
			l->node ? roundup2(64 + 8 * be16dec(l->page + 56), 128) : BS);
	for (unsigned j = 0; j < l->used; j++) {
		struct da_buffer *z = &l->extra[j];
		p = log_prefix(p, tid, z->disk * 8, 8, z->type, z->p, z->bytes);
	}
	return p;
}

static int
write_source_buffers(struct volume *fs, struct rename_source *s, uint64_t lsn)
{
	struct leaf_image *l = &s->leaf;
	for (unsigned j = 0; j < l->used; j++) {
		struct da_buffer *z = &l->extra[j];
		bool data = z->type == 0x6000 || z->type == 0x5800;
		be64enc(z->p + (data ? 16 : 24), lsn);
		seal_block(z->p, BS, data ? 4 : 12);
		int e = g_write_data(fs->cp, z->disk * BS, z->p, BS);
		if (e)
			return e;
	}
	if (l->page) {
		be64enc(l->page + 24, lsn);
		seal_block(l->page, BS, 12);
		int e = g_write_data(fs->cp, l->disk * BS, l->page, BS);
		if (e)
			return e;
	}
	if (s->image.page) {
		be64enc(s->image.page + 16, lsn);
		seal_block(s->image.page, BS, 4);
		int e = g_write_data(fs->cp, s->image.disk * BS, s->image.page, BS);
		if (e)
			return e;
	}
	be64enc(s->ip + 112, lsn);
	seal_block(s->ip, 512, 100);
	return 0;
}

/* Publish only committed buffers; for a shared inode block the main
 * transaction owns its final page, so free this duplicate snapshot.
 */
static void
drop_source(struct volume *fs, struct rename_source *s, bool committed,
	bool shared)
{
	struct leaf_image *l = &s->leaf;
	if (committed) {
		memcpy(s->dir->data, s->ip, 512);
		s->dir->size = be64dec(s->ip + 56);
	}
	for (unsigned j = 0; j < l->used + 3; j++) {
		uint8_t *p;
		uint64_t disk;
		if (j < l->used) {
			p = l->extra[j].p;
			disk = l->extra[j].disk;
		} else if (j == l->used) {
			p = l->page;
			disk = l->disk;
		} else if (j == l->used + 1) {
			p = s->image.page;
			disk = s->image.disk;
		} else {
			p = s->page;
			disk = s->disk;
			if (shared) {
				if (p)
					g_free(p);
				continue;
			}
		}
		if (!p)
			continue;
		if (committed)
			drop_line(publish(fs->cache,
				&fs->cache->meta[(disk ^ (disk >> 9)) % META_LINES],
				disk, BS, p));
		else
			g_free(p);
	}
}

/* These helpers are also used by a cross-parent move without a victim. */
static int indexed_parent_page(struct volume *, const uint8_t *, uint64_t,
    uint64_t *, struct block_image *);
static int check_ancestry(struct volume *, uint64_t, uint64_t);

/*
 * Directory replacement has one additional participant: the moving
 * child. Its ctime and, across parents, its dotdot belong to the same
 * transaction as the victim inode retirement. No change to its hash
 * tree, data extents, or mtime is needed.
 */
struct rename_child {
	struct node *node;
	uint64_t disk;
	uint8_t *page, *inode;
	struct block_image parent_page;
	bool fork_changed, shared;
};

static int
stage_rename_child(struct volume *fs, struct rename_child *child,
    struct vop_rename_args *ap)
{
	struct node *node = child->node = NODE(ap->a_fvp);
	uint64_t previous_parent = NODE(ap->a_fdvp)->ino;
	uint64_t new_parent = NODE(ap->a_tdvp)->ino;
	bool cross = previous_parent != new_parent;
	if (!namespace_inode(fs, node->ino) || !empty_attribute_fork(node->data) ||
	    be16dec(node->data + 90) || be64dec(node->data + 120) != 24 ||
	    be32dec(node->data + 16) < 2)
		return EOPNOTSUPP;
	if (cross) {
		int error = check_ancestry(fs, new_parent, node->ino);
		if (error)
			return error;
	}
	if (physical(fs, node->ino >> 3, &child->disk) ||
	    owner_check(fs, child->disk, 1, (uint64_t)-7, 0))
		return EIO;
	int error = read_block(fs, child->disk, &child->page);
	if (error)
		return error;
	child->inode = child->page + (node->ino % 8) * 512;
	if (memcmp(child->inode, node->data, 512) ||
	    !valid_crc(child->inode, 512, 100))
		return EIO;
	uint64_t actual_parent;
	if (child->inode[5] == LOCAL) {
		error = shortform_parent(child->inode, &actual_parent);
		if (!error && actual_parent != previous_parent)
			error = EIO;
		if (!error && cross) {
			error = shortform_edit(child->inode, NULL, new_parent,
			    XFT_DIR, false, true);
			child->fork_changed = !error;
		}
	} else {
		error = indexed_parent_page(fs, child->inode, node->ino,
		    &actual_parent, cross ? &child->parent_page : NULL);
		if (!error && actual_parent != previous_parent)
			error = EIO;
		if (!error && cross)
			be64enc(child->parent_page.page + 80, new_parent);
	}
	return error;
}

static unsigned
child_regions(const struct rename_child *child)
{
	return 2 + child->fork_changed + 2 * (child->parent_page.page != NULL);
}

static uint8_t *
log_child(uint8_t *p, uint32_t tid, struct rename_child *child)
{
	p = creation_item(p, tid, child->inode, child->disk,
	    child->fork_changed ? be64dec(child->inode + 56) : 0);
	struct block_image *image = &child->parent_page;
	if (image->page)
		p = log_prefix(p, tid, image->disk * 8, 8,
		    be32dec(image->page) == 0x58444433 ? 0x5800 : 0x5000,
		    image->page, BS);
	return p;
}

static int
write_child_parent(struct volume *fs, struct rename_child *child, uint64_t lsn)
{
	struct block_image *image = &child->parent_page;
	if (!image->page)
		return 0;
	be64enc(image->page + 16, lsn);
	seal_block(image->page, BS, 4);
	return g_write_data(fs->cp, image->disk * BS, image->page, BS);
}

static void
drop_child(struct volume *fs, struct rename_child *child, bool committed)
{
	if (committed) {
		memcpy(child->node->data, child->inode, 512);
		child->node->size = be64dec(child->inode + 56);
	}
	if (child->page) {
		if (!committed || child->shared)
			g_free(child->page);
		else
			drop_line(publish(fs->cache, &fs->cache->meta[
			    (child->disk ^ (child->disk >> 9)) % META_LINES],
			    child->disk, BS, child->page));
	}
	struct block_image *image = &child->parent_page;
	if (image->page) {
		if (!committed)
			g_free(image->page);
		else
			drop_line(publish(fs->cache, &fs->cache->meta[
			    (image->disk ^ (image->disk >> 9)) % META_LINES],
			    image->disk, BS, image->page));
	}
}
