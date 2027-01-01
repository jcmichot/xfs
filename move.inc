/* SPDX-License-Identifier: BSD-2-Clause */
/* XDB3 places dot and dotdot at offsets 64 and 80. Check the
 * mapping, owner, names and tags before following the parent. */
static int block_parent(struct volume *fs, uint8_t *ip, uint64_t *ino)
{
	if (be64dec(ip + 56) != BS || be64dec(ip + 24) != 1 ||
	    be64dec(ip + CORE) || (be64dec(ip + CORE + 8) & 0x1fffff) != 1)
		return EOPNOTSUPP;
	uint64_t disk;
	if (physical(fs, be64dec(ip + CORE + 8) >> 21, &disk) || !disk ||
	    owner_check(fs, disk, 1, *ino, 0))
		return EIO;
	uint8_t *p;
	int e = read_block(fs, disk, &p);
	if (e)
		return e;
	if (be32dec(p) != 0x58444233 || !valid_crc(p, BS, 4) ||
	    be64dec(p + 8) != disk * 8 || memcmp(p + 24, fs->uuid, 16) ||
	    be64dec(p + 40) != *ino || be64dec(p + 64) != *ino || p[72] != 1 ||
	    p[73] != '.' || p[74] != 2 || be16dec(p + 78) != 64 || p[88] != 2 ||
	    p[89] != '.' || p[90] != '.' || p[91] != 2 || be16dec(p + 94) != 80)
		e = EIO;
	else
		*ino = be64dec(p + 80);
	g_free(p);
	return e;
}

/* Walk on-disk parents under the volume update lock, without
 * acquiring ancestor vnodes in reverse order. Stop at the root. */
static int check_ancestry(struct volume *fs, uint64_t ino, uint64_t child)
{
	for (unsigned depth = 0; depth < 256; depth++) {
		if (ino == child)
			return EINVAL;
		if (ino == fs->root)
			return 0;
		if (ino < 128 || ino / 8 >= fs->agsize)
			return EOPNOTSUPP;
		uint8_t *page;
		int e = read_block(fs, ino / 8, &page);
		if (e)
			return e;
		uint8_t *ip = page + 512 * (ino % 8);
		if (!valid_crc(ip, 512, 100) || be64dec(ip + 152) != ino ||
		    memcmp(ip + 160, fs->uuid, 16) ||
		    (be16dec(ip + 2) & S_IFMT) != S_IFDIR)
			e = EIO;
		else if (ip[5] == EXTENTS)
			e = block_parent(fs, ip, &ino);
		else if (ip[5] != LOCAL || ip[CORE + 1] || be64dec(ip + 56) < 6)
			e = EOPNOTSUPP;
		else
			ino = be32dec(ip + CORE + 2);
		g_free(page);
		if (e)
			return e;
	}
	return ELOOP;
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
	if (directory && vn_lock(ap->a_fvp, LK_EXCLUSIVE | LK_NOWAIT)) {
		VOP_UNLOCK(from);
		return EBUSY;
	}
	unsigned count = directory ? 3 : 2;
	struct node *dirs[] = {NODE(from), NODE(to), NODE(ap->a_fvp)};
	uint64_t blocks[] = {dirs[0]->ino / 8, dirs[1]->ino / 8,
			     dirs[2]->ino / 8};
	uint8_t *pages[3] = {0}, *ip[3];
	struct block_image images[3] = {0};
	struct leaf_image indexes[2] = {0};
	struct changes changes = {0};
	int e = EIO;
	sx_xlock(&fs->inode_lock);
	if (fs->failed || !fs->cycle || fs->cycle >= 0xfeedbabd ||
	    fs->logblocks < 17 || fs->next >= fs->logblocks * 8)
		goto out;
	if (!directory && large_dir(dirs[0]) && large_dir(dirs[1])) {
		if ((e = large_prepare(fs, dirs[1], ap->a_tcnp, true)))
			goto out;
	}
	for (unsigned i = 0; i < count; i++) {
		struct node *d = dirs[i];
		bool big = !directory && large_dir(d);
		if (d->ino < 128 ||
		    (!big && (d->ino / 8 >= fs->agsize || !writable_dir(d))) ||
		    d->data[82] || be16dec(d->data + 90) ||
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
	if (directory && ip[2][5] == BTREE) {
		e = EOPNOTSUPP;
		goto out;
	}
	if (directory) {
		bool block = ip[2][5] == EXTENTS;
		if (block) {
			uint64_t parent = ino;
			if ((e = block_parent(fs, ip[2], &parent)))
				goto out;
			if (parent != dirs[0]->ino) {
				e = EIO;
				goto out;
			}
			if ((e = map_block(fs, dirs[2], 0, &images[2].disk)) ||
			    (e = read_block(fs, images[2].disk,
					    &images[2].page)))
				goto out;
			be64enc(images[2].page + 80, dirs[1]->ino);
		}
		if ((!block && (ip[2][CORE + 1] || be64dec(ip[2] + 56) < 6 ||
				be32dec(ip[2] + CORE + 2) != dirs[0]->ino)) ||
		    be32dec(ip[0] + 16) < 3 ||
		    be32dec(ip[1] + 16) == UINT32_MAX) {
			e = EOPNOTSUPP;
			goto out;
		}
		if ((e = check_ancestry(fs, dirs[1]->ino, ino)))
			goto out;
		if (!block)
			be32enc(ip[2] + CORE + 2, dirs[1]->ino);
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

			struct node *n = dirs[i];
			if (directory || map_block(fs, n, DA_ROOT, &l->disk) ||
			    !l->disk ||
			    owner_check(fs, l->disk, 1, n->ino, DA_ROOT)) {
				e = EOPNOTSUPP;
				goto out;
			}
			if ((e = read_block(fs, l->disk, &l->page)))
				goto out;
			uint8_t *r = l->page;
			if (be16dec(r + 8) != DA_NODE ||
			    !valid_crc(r, BS, 12) ||
			    be64dec(r + 16) != l->disk * 8 ||
			    memcmp(r + 32, fs->uuid, 16) ||
			    be64dec(r + 48) != n->ino) {
				e = EOPNOTSUPP;
				goto out;
			}
			if (large_dir(n))
				e = large_edit(fs, n, &images[i], l, cn, NULL,
					       ino, !i);
			else if (!i)
				e = da_modify(fs, n, &images[i], l, cn, NULL,
					      ino, false);
			else
				e = da_insert(fs, n, ip[i], &changes,
					      &images[i], l, cn, ino, false);
			regions += 3 + 2 * l->used;
		} else if (ip[i][5] == EXTENTS) {
			e = edit_block(fs, dirs[i], &images[i], cn, ino,
				       directory, !i, NULL);
			regions++;
		} else
			e = i ? insert_name(ip[i], cn, ino, directory)
			      : erase_name(ip[i], cn, ino, directory);
		if (e)
			goto out;
	}
	/* Ten regions cover AGF, three trees and the superblock.
	 * Include the changed destination fork and optional BMA3 leaf. */
	if (changes.ag)
		regions += 11 + (changes.bm ? 2 : 0);
	struct timespec ts;
	nanotime(&ts);
	uint64_t stamp =
	    ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 + ts.tv_nsec;
	uint32_t tid = 0xe000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc(36 * BS, M_WAITOK);
	memset(h, 0, 36 * BS);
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
		    p, tid, ip[i],
		    i == 1 && changes.ag
			? (changes.bm ? 88 : 16 * be64dec(ip[i] + 24))
		    : images[i].page ? 0
				     : be64dec(ip[i] + 56));
		if (images[i].page)
			p = log_prefix(p, tid, images[i].disk * 8, 8,
				       i < 2 && indexes[i].node ? 0x5800
								: 0x5000,
				       images[i].page, BS);
		be64enc(ip[i] + 112, lsn);
		seal_block(ip[i], 512, 100);
	}
	for (unsigned i = 0; i < 2; i++) {
		struct leaf_image *l = &indexes[i];
		if (!l->node)
			continue;
		p = log_prefix(p, tid, l->disk * 8, 8, 0x7800, l->page,
			       roundup2(64 + 8 * be16dec(l->page + 56), 128));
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
		if (!l->node)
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
