/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Read the first mapped data page of an indexed V5 directory. The dot
 * entries have identical offsets in XDB3 and XDD3; the index has no
 * dependency on the parent inode number. Keep the validated page when
 * a rename needs to change dotdot, otherwise release it immediately.
 * The caller holds inode_lock and supplies a validated v3 inode.
 */
static int
indexed_parent_page(struct volume *fs, const uint8_t *inode,
    uint64_t child_number, uint64_t *parent_number, struct block_image *image)
{
	unsigned fork_end = inode[82] ? CORE + 8U * inode[82] : 512;
	uint64_t extent_count = be64dec(inode + 120) & 16 ?
	    be64dec(inode + 24) : be32dec(inode + 76);
	uint64_t size = be64dec(inode + 56);
	uint64_t disk;
	uint8_t *data = NULL;
	int error;

	if (fork_end > 512 || fork_end <= CORE || !extent_count ||
	    !size || size % BS ||
	    (inode[5] != EXTENTS && inode[5] != BTREE) ||
	    (inode[5] == EXTENTS && extent_count > (fork_end - CORE) / 16) ||
	    (inode[5] == BTREE && fork_end - CORE < 20))
		return EIO;
	struct node *directory = malloc(sizeof(*directory) + 512, M_XRO,
	    M_WAITOK | M_ZERO);
	directory->ino = child_number;
	directory->size = size;
	directory->count = extent_count;
	directory->forklen = fork_end - CORE;
	memcpy(directory->data, inode, 512);
	error = map_block(fs, directory, 0, &disk);
	if (!error && (!disk || owner_check(fs, disk, 1, child_number, 0)))
		error = EIO;
	if (!error)
		error = read_block(fs, disk, &data);
	if (!error) {
		uint32_t magic = be32dec(data);
		if ((magic != 0x58444433 && magic != 0x58444233) ||
		    !valid_crc(data, BS, 4) || be64dec(data + 8) != disk * 8 ||
		    memcmp(data + 24, fs->uuid, 16) ||
		    be64dec(data + 40) != child_number ||
		    be64dec(data + 64) != child_number ||
		    data[72] != 1 || data[73] != '.' || data[74] != XFT_DIR ||
		    be16dec(data + 78) != 64 || data[88] != 2 ||
		    data[89] != '.' || data[90] != '.' || data[91] != XFT_DIR ||
		    be16dec(data + 94) != 80 || !be64dec(data + 80))
			error = EIO;
		else {
			*parent_number = be64dec(data + 80);
			if (image) {
				image->disk = disk;
				image->page = data;
				data = NULL;
			}
		}
	}
	if (data)
		g_free(data);
	free(directory, M_XRO);
	return error;
}

/* Read an on-disk parent without acquiring ancestor vnodes in reverse
 * order. The caller holds inode_lock and no ancestry has changed yet. */
static int
read_parent_number(struct volume *fs, uint64_t number, uint64_t *parent)
{
	uint8_t *page;
	uint64_t inode_block;
	if (number < 128 || physical(fs, number >> 3, &inode_block) ||
	    owner_check(fs, inode_block, 1, (uint64_t)-7, 0))
		return EIO;
	int error = read_block(fs, inode_block, &page);
	if (error)
		return error;
	uint8_t *inode = page + 512 * (number % 8);
	if (be16dec(inode) != 0x494e || inode[4] != 3 ||
	    !valid_crc(inode, 512, 100) || be64dec(inode + 152) != number ||
	    memcmp(inode + 160, fs->uuid, 16) ||
	    (be16dec(inode + 2) & S_IFMT) != S_IFDIR ||
	    !be32dec(inode + 16))
		error = EIO;
	else if (inode[5] == EXTENTS || inode[5] == BTREE)
		error = indexed_parent_page(fs, inode, number, parent, NULL);
	else if (inode[5] == LOCAL)
		error = shortform_parent(inode, parent);
	else
		error = EOPNOTSUPP;
	g_free(page);
	return error;
}

/* Follow every fast-path ancestor (including the skipped hop) to
 * reject a move into its own subtree. The slower walker detects a
 * malformed on-disk cycle without imposing an arbitrary depth limit. */
static int
check_ancestry(struct volume *fs, uint64_t destination, uint64_t child)
{
	uint64_t slow = destination, fast = destination;
	for (;;) {
		for (unsigned hop = 0; hop < 2; hop++) {
			if (fast == child)
				return EINVAL;
			if (fast == fs->root)
				return 0;
			int error = read_parent_number(fs, fast, &fast);
			if (error)
				return error;
		}
		int error = read_parent_number(fs, slow, &slow);
		if (error)
			return error;
		if (slow == fast && fast != fs->root)
			return ELOOP;
	}
}

/* The VFS supplies a locked target parent. Lock the source without
 * waiting to avoid lock-order reversal between concurrent moves. */
static int move_file(struct vop_rename_args *ap)
{
	struct vnode *from = ap->a_fdvp, *to = ap->a_tdvp;
	struct volume *fs = VOL(to);
	if (from->v_mount != to->v_mount)
		return EXDEV;
	if (to->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;
	if (ap->a_tcnp->cn_cred->cr_uid)
		return EPERM;
	if (vn_lock(from, LK_EXCLUSIVE | LK_NOWAIT))
		return EBUSY;
	bool directory = ap->a_fvp->v_type == VDIR;
	unsigned type = namespace_type(ap->a_fvp->v_type);
	if (directory && vn_lock(ap->a_fvp, LK_EXCLUSIVE | LK_NOWAIT)) {
		VOP_UNLOCK(from);
		return EBUSY;
	}
	unsigned count = directory ? 3 : 2;
	struct node *dirs[] = {NODE(from), NODE(to), NODE(ap->a_fvp)};
	uint64_t blocks[3];
	uint8_t *pages[3] = {0}, *ip[3];
	struct block_image images[3] = {0};
	struct leaf_image indexes[2] = {0};
	struct changes changes = {0};
	int e = EIO;
	sx_xlock(&fs->inode_lock);
	compact_leaf1_tail(fs, dirs[0]);
	for (unsigned i = 0; i < count; i++)
		if (physical(fs, dirs[i]->ino >> 3, &blocks[i]))
			goto out;
	if (fs->failed || !fs->cycle || fs->cycle >= 0xfeedbabd ||
	    fs->logblocks < 17 || fs->next >= fs->logblocks * 8)
		goto out;
	if (large_dir(dirs[1])) {
		if ((e = large_prepare(fs, dirs[1], ap->a_tcnp, true)))
			goto out;
	}
	for (unsigned i = 0; i < count; i++) {
		struct node *d = dirs[i];
		/* The moving child needs only its first data block, not
		 * the writable DA/BMAP allocator used for the two parents. */
		bool supported = i < 2 ? writable_dir(d) || large_dir(d) :
		    d->data[5] == LOCAL || d->data[5] == EXTENTS || d->data[5] == BTREE;
		if (d->ino < 128 || !supported ||
		    !empty_attribute_fork(d->data) || be16dec(d->data + 90) ||
		    be64dec(d->data + 120) != 24) {
			e = EOPNOTSUPP;
			goto out;
		}
		/* Two shortform parents frequently occupy the same inode block.
		 */
		unsigned slot = 0;
		while (slot < i && blocks[slot] != blocks[i])
			slot++;
		if (!pages[slot] &&
		    ((e = owner_check(fs, blocks[i], 1, (uint64_t)-7, 0)) ||
		     (e = read_block(fs, blocks[i], &pages[slot]))))
			goto out;
		ip[i] = pages[slot] + (d->ino % 8) * 512;
		if (memcmp(ip[i], d->data, 512) ||
		    !valid_crc(ip[i], 512, 100)) {
			e = EIO;
			goto out;
		}
	}
	uint64_t ino = NODE(ap->a_fvp)->ino;
	if (directory) {
		bool block = ip[2][5] != LOCAL;
		if (block) {
			uint64_t parent;
			e = indexed_parent_page(fs, ip[2], ino, &parent, &images[2]);
			if (e)
				goto out;
			if (parent != dirs[0]->ino) {
				e = EIO;
				goto out;
			}
			be64enc(images[2].page + 80, dirs[1]->ino);
		}
		uint64_t old_parent;
		if ((!block && (shortform_parent(ip[2], &old_parent) ||
				old_parent != dirs[0]->ino)) ||
		    be32dec(ip[0] + 16) < 3 ||
		    be32dec(ip[1] + 16) == UINT32_MAX) {
			e = EOPNOTSUPP;
			goto out;
		}
		if ((e = check_ancestry(fs, dirs[1]->ino, ino)))
			goto out;
		if (!block && (e = shortform_edit(ip[2], NULL, dirs[1]->ino,
		    XFT_DIR, false, true)))
			goto out;
		be32enc(ip[0] + 16, be32dec(ip[0] + 16) - 1);
		be32enc(ip[1] + 16, be32dec(ip[1] + 16) + 1);
	}
	unsigned regions = count * 3 + (images[2].page != NULL);
	for (unsigned i = 0; i < 2; i++) {
		struct componentname *cn = i ? ap->a_tcnp : ap->a_fcnp;
		if (ip[i][5] != LOCAL && dirs[i]->count >= 2) {
			/* Both parents are locked. Stage the source removal and
			 * the target insertion together without allocating a
			 * new destination page. */
			struct leaf_image *l = &indexes[i];
			/* Leaf1, bounded DA_NODE and large DA_NODE all share this
			 * editor. Only the destination may allocate a page. */
			e = leaf_edit(fs, dirs[i], ip[i], &images[i], l,
			    &changes, cn, ino, type, !i);
			regions += 3 + 2 * l->used;
		} else if (ip[i][5] == EXTENTS) {
			e = edit_block(fs, dirs[i], &images[i], cn, ino,
				       type, !i, NULL, 0, 0);
			regions++;
		} else
			e = i ? insert_name(ip[i], cn, ino, type)
			      : erase_name(ip[i], cn, ino, type);
		if (i && e == ENOSPC && ip[i][5] == LOCAL) {
			e = promote_dir(fs, dirs[i], ip[i], &changes,
			    &images[i], cn, ino, type);
			if (!e)
				regions++;
		} else if (i && e == ENOSPC && dirs[i]->count == 1) {
			if (images[i].page)
				g_free(images[i].page);
			memset(&images[i], 0, sizeof(images[i]));
			e = leaf_edit(fs, dirs[i], ip[i], &images[i], &indexes[i],
			    &changes, cn, ino, type, false);
			if (!e)
				regions += 2 + 2 * indexes[i].used;
		}
		if (e)
			goto out;
	}
	/* Ten regions cover AGF, three trees and the superblock.
	 * Include the changed destination fork and optional BMA3 leaf. */
	if (changes.ag)
		regions += 11 + 2 * changes.fl_dirty + 2 * changes.changed +
		    (changes.bm ? 2 : 0);
	struct timespec ts;
	nanotime(&ts);
	uint64_t stamp =
	    ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 + ts.tv_nsec;
	uint32_t tid = 0xe000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc(CHAIN_MAX + 512 + 4 * BS, M_WAITOK);
	memset(h, 0, CHAIN_MAX + 512 + 4 * BS);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	le32enc(p + 12, regions);
	p += 16;
	for (unsigned i = 0; i < count; i++) {
		if (i != 2)
			be64enc(ip[i] + 40, stamp);
		be64enc(ip[i] + 48, stamp);
		be64enc(ip[i] + 104, be64dec(ip[i] + 104) + 1);
		p = creation_item(
		    p, tid, ip[i], blocks[i],
		    i == 1 && changes.ag
			? (changes.bm ? 88 : 16 * be64dec(ip[i] + 24))
		    : images[i].page ? 0
				     : be64dec(ip[i] + 56));
		if (images[i].page)
			p = log_prefix(p, tid, images[i].disk * 8, 8,
				       be32dec(images[i].page) == 0x58444433 ? 0x5800
								: 0x5000,
				       images[i].page, BS);
		be64enc(ip[i] + 112, lsn);
		seal_block(ip[i], 512, 100);
	}
	for (unsigned i = 0; i < 2; i++) {
		struct leaf_image *l = &indexes[i];
		if (!l->page)
			continue;
		p = log_prefix(p, tid, l->disk * 8, 8,
		    l->node ? 0x7800 : 0x6800, l->page,
		    l->node ? roundup2(64 + 8 * be16dec(l->page + 56), 128) : BS);
		for (unsigned j = 0; j < l->used; j++) {
			struct da_buffer *z = &l->extra[j];
			p = log_prefix(p, tid, z->disk * 8, 8, z->type, z->p,
				       z->bytes);
		}
	}
	if (changes.ag)
		p = log_growth(p, tid, &changes);
	if (p + 12 > h + 512 + CHAIN_MAX) {
		g_free(h);
		e = ENOSPC;
		goto out;
	}
	e = finish_transaction(fs, h, p, tid, regions);
	if (!e && changes.ag)
		e = write_growth(fs, &changes, lsn);
	for (unsigned i = 0; !e && i < 2; i++) {
		struct leaf_image *l = &indexes[i];
		if (!l->page)
			continue;
		for (unsigned j = 0; !e && j < l->used; j++) {
			struct da_buffer *z = &l->extra[j];
			bool space = z->type == 0x6000 || z->type == 0x5800;
			be64enc(z->p + (space ? 16 : 24), lsn);
			seal_block(z->p, BS, space ? 4 : 12);
			e = g_write_data(fs->cp, z->disk * BS, z->p, BS);
		}
		be64enc(l->page + 24, lsn);
		seal_block(l->page, BS, 12);
		if (!e)
			e = g_write_data(fs->cp, l->disk * BS, l->page, BS);
	}
	for (unsigned i = 0; !e && i < count; i++)
		if (images[i].page) {
			be64enc(images[i].page + 16, lsn);
			seal_block(images[i].page, BS, 4);
			e = g_write_data(fs->cp, images[i].disk * BS,
					 images[i].page, BS);
		}
	for (unsigned i = 0; !e && i < count; i++)
		if (pages[i])
			e = g_write_data(fs->cp, blocks[i] * BS, pages[i], BS);
	if (!e)
		e = g_io_flush(fs->cp);
	if (e) {
		fs->failed = true;
		goto out;
	}
	if (changes.ag) {
		fs->freeblocks = be64dec(changes.ag + 144);
		dirs[1]->count = be64dec(ip[1] + 24);
	}
	for (unsigned i = 0; i < count; i++) {
		memcpy(dirs[i]->data, ip[i], 512);
		dirs[i]->size = be64dec(ip[i] + 56);
	}
	for (unsigned i = 0; i < count; i++)
		if (pages[i]) {
			uint64_t b = blocks[i];
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(b ^ (b >> 9)) % META_LINES], b,
			    BS, pages[i]));
			pages[i] = NULL;
		}
	for (unsigned i = 0; i < count; i++)
		if (images[i].page) {
			uint64_t b = images[i].disk;
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(b ^ (b >> 9)) % META_LINES], b,
			    BS, images[i].page));
			images[i].page = NULL;
		}
out:
	/* The allocator read a separate snapshot. Only publish the page
	 * containing both final parent inodes. */
	if (changes.page) {
		g_free(changes.page);
		changes.page = NULL;
	}
	release_changes(fs, changes, e);
	for (unsigned i = 0; i < 2; i++) {
		struct leaf_image *l = &indexes[i];
		for (unsigned j = 0; j <= l->used; j++) {
			uint8_t *p = j == l->used ? l->page : l->extra[j].p;
			uint64_t disk =
			    j == l->used ? l->disk : l->extra[j].disk;
			if (!p)
				continue;
			if (e)
				g_free(p);
			else
				drop_line(publish(
				    fs->cache,
				    &fs->cache->meta[(disk ^ (disk >> 9)) %
						     META_LINES],
				    disk, BS, p));
		}
	}
	for (unsigned i = 0; i < count; i++)
		if (images[i].page)
			g_free(images[i].page);
	for (unsigned i = 0; i < count; i++)
		if (pages[i])
			g_free(pages[i]);
	if (!e)
		compact_leaf1_tail(fs, dirs[0]);
	sx_xunlock(&fs->inode_lock);
	if (!e) {
		cache_purge(ap->a_fvp);
		cache_purge_negative(to);
	}
	if (directory)
		VOP_UNLOCK(ap->a_fvp);
	VOP_UNLOCK(from);
	return e;
}
