/* SPDX-License-Identifier: BSD-2-Clause */
/* Namespace operations on shortform and existing XDB3 directories.
 * Keep the directory, inode and allocation changes in one log record. */
static uint8_t *creation_item(uint8_t *p, uint32_t tid, uint8_t *ip,
			      unsigned bytes)
{
	uint64_t ino = be64dec(ip + 152);
	p = xw_op(p, tid, 56, 0);
	le16enc(p, 0x123b);
	le16enc(p + 2, bytes ? 3 : 2);
	le32enc(p + 4, bytes ? (ip[5] == BTREE	   ? 9
				: ip[5] == EXTENTS ? 5
						   : 3)
			     : 1);
	le16enc(p + 10, bytes);
	le64enc(p + 16, ino);
	le64enc(p + 40, (ino / 32) * 32);
	le32enc(p + 48, 32);
	le32enc(p + 52, (ino % 32) * 512);
	p = xw_op(p + 56, tid, 176, 0);
	xw_core(p, ip);
	p += 176;
	if (bytes) {
		p = xw_op(p, tid, roundup2(bytes, 4), 0);
		if (ip[5] == BTREE) {
			/* Linux logs an expanded long-format root, unlike the
			 * compact inode root. Keys and pointers follow
			 * the v5 header. */
			be32enc(p, 0x424d4133);
			be32enc(p + 4, be32dec(ip + CORE));
			memset(p + 8, 255, 24);
			memcpy(p + 40, ip + 160, 16);
			be64enc(p + 56, ino);
			unsigned width = (bytes - 72) / 2;
			memcpy(p + 72, ip + CORE + 4, width);
			memcpy(p + 72 + width,
			       ip + CORE + 4 + 8 * ((root_space(ip) - 4) / 16),
			       width);
		} else
			memcpy(p, ip + CORE, bytes);
		p += roundup2(bytes, 4);
	}
	return p;
}

/* Shortform entries store an offset into a hypothetical block
 * directory. Preserve all existing offsets and append in order. */
static int insert_name(uint8_t *dir, struct componentname *cn, uint32_t ino,
		       bool directory)
{
	uint8_t *base = dir + CORE;
	uint64_t size = be64dec(dir + 56);
	unsigned len = cn->cn_namelen;
	if (!len || len > 255 || dir[5] != LOCAL || dir[82] || size < 6 ||
	    size > 512 - CORE || base[1])
		return EOPNOTSUPP;
	if (size + 8 + len > 512 - CORE)
		return ENOSPC;
	unsigned pos = 6, offset = 96;
	for (unsigned i = 0; i < base[0]; i++) {
		if (pos + 8 > size || pos + 8 + base[pos] > size || !base[pos])
			return EIO;
		if (len == base[pos] &&
		    !memcmp(base + pos + 3, cn->cn_nameptr, len))
			return EEXIST;
		unsigned old = be16dec(base + pos + 1);
		if (old < offset)
			return EIO;
		offset = old + roundup2(12 + base[pos], 8);
		pos += 8 + base[pos];
	}
	if (pos != size || offset + roundup2(12 + len, 8) > BS)
		return EIO;
	uint8_t *p = base + pos;
	p[0] = len;
	be16enc(p + 1, offset);
	memcpy(p + 3, cn->cn_nameptr, len);
	p[3 + len] = directory ? 2 : 1;
	be32enc(p + 4 + len, ino);
	base[0]++;
	be64enc(dir + 56, size + 8 + len);
	return 0;
}

/* Remove a shortform entry without shifting the virtual offsets. */
static int erase_name(uint8_t *dir, struct componentname *cn, uint32_t ino,
		      bool directory)
{
	uint8_t *base = dir + CORE;
	uint64_t size = be64dec(dir + 56);
	if (dir[5] != LOCAL || dir[82] || size < 6 || size > 512 - CORE ||
	    base[1])
		return EIO;
	for (unsigned pos = 6; pos < size;) {
		uint8_t *p = base + pos;
		unsigned len = p[0], entry = len + 8;
		if (!len || pos + entry > size)
			return EIO;
		if (len == cn->cn_namelen &&
		    !memcmp(p + 3, cn->cn_nameptr, len)) {
			if (!base[0] || p[3 + len] != (directory ? 2 : 1) ||
			    be32dec(p + 4 + len) != ino)
				return EIO;
			memmove(p, p + entry, size - pos - entry);
			memset(base + size - entry, 0, entry);
			base[0]--;
			be64enc(dir + 56, size - entry);
			return 0;
		}
		pos += entry;
	}
	return ENOENT;
}

#include "dirwrite.inc"
#include "leafwrite.inc"
#include "chunks.inc"
/* Log the name, inode bitmap and any returned blocks together.
 * A victim must be closed and have no other references. */
#include "inodeag.inc"
static int change_name(struct vnode *dvp, struct vnode **result,
		       struct vnode *victim, struct componentname *cn,
		       struct vattr *va, bool directory,
		       struct vop_rename_args *replace)
{
	struct volume *fs = VOL(dvp);
	struct node *parent = NODE(dvp);
	bool deleting = victim != NULL;
	bool promoted = false;
	struct leaf_image leaf = {0};
	bool external = parent->data[5] != LOCAL;
	struct block_image image = {0};
	if (external && replace)
		return EOPNOTSUPP;
	bool reclaim = false;
	struct changes c = {.shrink = true};
	if (result)
		*result = NULL;
	if (cn->cn_cred->cr_uid || (dvp->v_mount->mnt_flag & MNT_RDONLY) ||
	    parent->ino < 128 || parent->ino > UINT32_MAX ||
	    (!writable_dir(parent) && !large_dir(parent)) || parent->data[82] ||
	    be16dec(parent->data + 90) || be64dec(parent->data + 120) != 24 ||
	    (be16dec(parent->data + 2) & S_ISGID))
		return EROFS;
	if (deleting) {
		struct node *v = NODE(victim);
		if (victim == dvp || v->ino < 136 || v->ino > UINT32_MAX ||
		    (be64dec(v->data + 120) & 2) || v->data[82] ||
		    victim->v_type != (directory ? VDIR : VREG))
			return EOPNOTSUPP;
		if (vrefcnt(victim) > 1)
			return EBUSY;
		if (directory) {
			if (v->size != 6 || v->data[5] != LOCAL ||
			    v->data[CORE] ||
			    be32dec(v->data + CORE + 2) != parent->ino ||
			    be32dec(v->data + 16) != 2)
				return ENOTEMPTY;
		} else {
			if (!xw_slot(victim) ||
			    (!v->count && be64dec(v->data + 64)))
				return EOPNOTSUPP;
			int err = xw_drain(victim, true);
			if (!err)
				err = vinvalbuf(victim, 0, 0, 0);
			if (err)
				return err;
			reclaim = v->count != 0;
		}
	}
	/* Reserve a complete chunk independently of the namespace operation.
	 * An interrupted create can leave free slots, never a partial name. */
	bool reserved = false;
	unsigned splits = 0;
	sx_xlock(&fs->inode_lock);
	/* Keep ordinary files near their directory. Spread new directories
	 * over the groups addressable by four-byte shortform entries. */
	unsigned shift = fs->aglog + 3;
	unsigned preferred = 0;
	if (!deleting && !directory) {
		int pre = large_dir(parent)
			      ? choose_inode_ag(fs, shift, &preferred)
			      : 0;
		if (!pre)
			pre = large_prepare(fs, parent, cn, true);
		if (pre) {
			sx_xunlock(&fs->inode_lock);
			return pre;
		}
	}
	uint64_t parent_block;
	if (physical(fs, parent->ino >> 3, &parent_block)) {
		sx_xunlock(&fs->inode_lock);
		return EIO;
	}
	unsigned agno = (deleting ? NODE(victim)->ino : parent->ino) >> shift;
	/* Linux may have full chunks absent from FINOBT in the parent AG.
	 * Prefer a separate allocation group with paired roots for new files.
	 */
	if (large_dir(parent) && !deleting && !directory)
		agno = preferred;
	if (directory && !deleting) {
		uint64_t available =
		    MIN((uint64_t)fs->agcount, (1ULL << 32) >> MIN(shift, 32U));
		agno = fs->dir_ag++ % available;
	}
retry:;
	bool reserve = false, internal = false;
	struct inode_pair pair = {.agno = agno,
				  .base = (uint64_t)agno * fs->agsize,
				  .ino_base = (uint64_t)agno << shift};
	/* The last group can end before the nominal AG boundary. */
	pair.length = MIN((uint64_t)fs->agsize, fs->blocks - pair.base);
	uint8_t *page[6] = {0};
	uint64_t block[] = {0, pair.base + 3, pair.base + 4, parent_block,
			    0, pair.base};
	uint32_t ino = 0;
	int e = 0;
	if (fs->failed || !fs->cycle || fs->cycle >= 0xfeedbabd ||
	    fs->logblocks < 17 || fs->next >= fs->logblocks * 8) {
		e = EIO;
		goto out;
	}
	for (int j = 0; j < 4; j++)
		if ((e = read_block(fs, block[j], &page[j])))
			goto out;
	if (agno && (e = read_block(fs, pair.base, &page[5])))
		goto out;
	pair.header = agno ? page[5] : page[0];
	uint64_t wanted = deleting ? NODE(victim)->ino - pair.ino_base : 0;
	if ((e = inode_select(fs, &pair, page, block, wanted)))
		goto out;
	uint8_t *sb = page[0], *agi = pair.header + 1024, *t = page[1],
		*ft = page[2], *dir = page[3] + (parent->ino % 8) * 512;
	e = EIO;
	if (!valid_crc(sb, 512, 224) || !valid_crc(agi, 512, 312) ||
	    be32dec(agi) != 0x58414749 || be32dec(agi + 8) != agno ||
	    be32dec(agi + 12) != pair.length ||
	    be32dec(agi + 16) != 64U * (pair.other_count + be16dec(t + 6)) ||
	    be32dec(agi + 20) != 3 || be32dec(agi + 24) != 1 + pair.existing ||
	    be32dec(agi + 328) != 4 ||
	    be32dec(agi + 332) != 1 + pair.existing ||
	    memcmp(agi + 296, fs->uuid, 16) ||
	    (!pair.existing && (!leaf_ok(fs, t, pair.base + 3, 0x49414233) ||
				!leaf_ok(fs, ft, pair.base + 4, 0x46494233))) ||
	    (!be16dec(t + 6) && (!agno || pair.existing)) ||
	    be16dec(t + 6) > MAX_CHUNKS || be16dec(t + 6) != be16dec(ft + 6) ||
	    memcmp(t + 56, ft + 56, 16 * be16dec(t + 6)) ||
	    (!agno && !pair.existing && be32dec(t + 56) != 128) ||
	    memcmp(parent->data, dir, 512) ||
	    owner_check(fs, block[3], 1, (uint64_t)-7, 0))
		goto out;
	unsigned chunks = be16dec(t + 6), choice = chunks,
		 freecount = pair.other_free;
	for (unsigned j = 0; j < chunks; j++) {
		uint8_t *r = t + 56 + 16 * j;
		uint64_t bits = be64dec(r + 8);
		unsigned start = be32dec(r);
		if (start % 64 || start / 8 + 8 > pair.length ||
		    be16dec(r + 4) || r[6] != 64 || !r[7] ||
		    r[7] != __builtin_popcountll(bits) ||
		    (j && start <= be32dec(r - 16)))
			goto out;
		freecount += r[7];
		if (deleting) {
			if (wanted >= start && wanted - start < 64)
				choice = j;
		} else if (choice == chunks && r[7] > 1 &&
			   (bits & (j ? UINT64_MAX : ~255ULL)))
			choice = j;
	}
	if (be32dec(agi + 28) != freecount || be64dec(sb + 136) < freecount)
		goto out;
	bool growing = choice == chunks;
	/* Split top-down before creating in a full leaf under a full
	 * root. This keeps root allocation independent of name growth.
	 * A reusable slot still works when four blocks are unavailable. */
	bool promote_pair =
	    !deleting && !reserved && !splits && pair.existing == 1 &&
	    chunks == MAX_CHUNKS && be16dec(pair.extra[0] + 6) == IB_FAN &&
	    be32dec(pair.header + 512 + 56) > 4 && be64dec(sb + 144) >= 4;
	if (growing || promote_pair) {
		if (deleting || reserved)
			goto out;
		if (chunks == MAX_CHUNKS && pair.existing &&
		    be16dec(pair.extra[0] + 6) == IB_FAN) {
			if (++splits > 16) {
				e = EFBIG;
				goto out;
			}
			if ((e = inode_make_room(fs, &pair, &c, page, block)))
				goto out;
			t = page[1];
			ft = page[2];
			internal = true;
		} else if ((e = grow_chunk(fs, &c, sb, t, ft, &pair, page,
					   block)))
			goto out;
		if ((e = rm_finish(fs, &c, (c.base ? c.other : c.ag) + 512)))
			goto out;
		reserve = reclaim = true;
		external = false;
		goto commit;
	}
	uint8_t *record = t + 56 + 16 * choice;
	uint64_t mask = be64dec(record + 8);
	unsigned bit =
	    deleting ? wanted - be32dec(record)
		     : __builtin_ctzll(mask & (choice ? UINT64_MAX : ~255ULL));
	e = EIO;
	if (!!(mask & (1ULL << bit)) == deleting)
		goto out;
	uint64_t full = pair.ino_base + be32dec(record) + bit;
	if (full > UINT32_MAX || physical(fs, full >> 3, &block[4]))
		goto out;
	ino = full;
	if (ino < 136 ||
	    (!growing && owner_check(fs, block[4], 1, (uint64_t)-7, 0)))
		goto out;
	if ((e = read_block(fs, block[4], &page[4])))
		goto out;
	uint8_t *ip = page[4] + (ino % 8) * 512;
	e = EIO;
	if (!valid_crc(ip, 512, 100) || be16dec(ip) != 0x494e || ip[4] != 3 ||
	    (deleting ? memcmp(ip, NODE(victim)->data, 512)
		      : be16dec(ip + 2)) ||
	    be64dec(ip + 152) != ino || memcmp(ip + 160, fs->uuid, 16))
		goto out;
	if (reclaim && !growing) {
		uint8_t *unused;
		uint64_t target;
		e = layout_prepare(fs, NODE(victim), &c, 0, &unused, &target);
		if (e)
			goto out;
		/* Use the updated AGF and free count in the shared superblock
		 * page. */
		memcpy(sb, c.ag, 1024);
	}
	if (external && parent->count >= 2)
		e = leaf_edit(fs, parent, dir, &image, &leaf, &c, cn, ino,
			      directory, deleting);
	else if (external)
		e = edit_block(fs, parent, &image, cn, ino, directory, deleting,
			       NULL);
	else
		e = deleting ? erase_name(dir, cn, ino, directory)
			     : insert_name(dir, cn, ino, directory);
	if (!e && leaf.page && be64dec(dir + 64) > be64dec(parent->data + 64)) {
		promoted = reclaim = true;
		memcpy(sb, c.ag, 1024);
	}
	if (e == ENOSPC && external && parent->count == 1 && !deleting &&
	    !growing) {
		if (image.page)
			g_free(image.page);
		memset(&image, 0, sizeof image);
		e = leaf_edit(fs, parent, dir, &image, &leaf, &c, cn, ino,
			      directory, false);
		if (!e) {
			promoted = reclaim = true;
			memcpy(sb, c.ag, 1024);
		}
	}
	if (e == ENOSPC && !external && !deleting && !growing) {
		e = promote_dir(fs, parent, dir, &c, &image, cn, ino,
				directory);
		if (!e) {
			promoted = external = reclaim = true;
			memcpy(sb, c.ag, 1024);
		}
	}
	if (e)
		goto out;
	/* Replace the target and retire its inode and data in the
	 * same record as the directory change. No intermediate unlink. */
	if (replace) {
		uint64_t source = NODE(replace->a_fvp)->ino;
		if ((e = erase_name(dir, replace->a_fcnp, source, false)) ||
		    (e = insert_name(dir, cn, source, false)))
			goto out;
	}
	if (directory)
		be32enc(dir + 16, be32dec(dir + 16) + (deleting ? -1 : 1));
	be64enc(record + 8, mask ^ (1ULL << bit));
	record[7] += deleting ? 1 : -1;
	memcpy(ft + 56 + 16 * choice, record, 16);
	be32enc(agi + 28, be32dec(agi + 28) + (deleting ? 1 : -1));
	be64enc(sb + 136, be64dec(sb + 136) + (deleting ? 1 : -1));
	uint32_t gen = be32dec(ip + 92);
	memset(ip, 0, 512);
	be16enc(ip, 0x494e);
	be16enc(ip + 2, deleting ? 0
				 : (directory ? S_IFDIR : S_IFREG) |
				       (va->va_mode & 0777));
	ip[4] = 3;
	ip[5] = EXTENTS;
	be32enc(ip + 12, cn->cn_cred->cr_gid);
	be32enc(ip + 16, deleting ? 0 : (directory ? 2 : 1));
	if (directory && !deleting) {
		ip[5] = LOCAL;
		be64enc(ip + 56, 6);
		be32enc(ip + CORE + 2, parent->ino);
	}
	ip[83] = EXTENTS;
	be32enc(ip + 92, gen + deleting);
	be32enc(ip + 96, UINT32_MAX);
	be64enc(ip + 104, 1);
	be64enc(ip + 120, 24);
	be64enc(ip + 152, ino);
	memcpy(ip + 160, fs->uuid, 16);
	struct timespec ts;
	nanotime(&ts);
	uint64_t stamp =
	    ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 + ts.tv_nsec;
	be64enc(ip + 32, stamp);
	be64enc(ip + 40, stamp);
	be64enc(ip + 48, stamp);
	be64enc(ip + 144, stamp);
	be64enc(dir + 40, stamp);
	be64enc(dir + 48, stamp);
	be64enc(dir + 104, be64dec(dir + 104) + 1);
commit:;
	uint32_t tid = 0xc000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc((26 + 2 * c.changed) * BS, M_WAITOK);
	memset(h, 0, (26 + 2 * c.changed) * BS);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	unsigned regions = 13 + 2 * c.fl_dirty + (pair.extra[2] ? 8 : 0) +
			   2 * c.changed + (c.bm ? 2 : 0) + 2 * leaf.used +
			   (leaf.page ? 2 : 0) + external + promoted +
			   (reclaim ? 8 : 0) + (directory && !deleting);
	if (reserve)
		regions = 16 + 2 * c.fl_dirty + 2 * c.changed +
			  (pair.extra[2] ? 8 : 0);
	le32enc(p + 12, regions);
	p += 16;
	if (!reserve) {
		p = creation_item(
		    p, tid, dir,
		    promoted ? (dir[5] == BTREE ? 88 : 16 * be64dec(dir + 24))
			     : (external ? 0 : be64dec(dir + 56)));
		p = creation_item(p, tid, ip, directory && !deleting ? 6 : 0);
	}
	if (reclaim)
		p = log_trees(p, tid, &c);
	p = log_prefix(p, tid, pair.base * 8 + 2, 1, 0x3800, agi, 384);
	if (pair.extra[2])
		for (unsigned i = 0; i < 4; i++)
			p = log_prefix(p, tid, pair.disk[i] * 8, 8, 0x2000,
				       pair.extra[i], ib_bytes(pair.extra[i]));
	p = log_prefix(p, tid, block[1] * 8, 8, 0x2000, t, ib_bytes(t));
	p = log_prefix(p, tid, block[2] * 8, 8, 0x2000, ft, ib_bytes(ft));
	p = log_prefix(p, tid, 0, 1, 0x9000, sb, 384);
	if (external)
		p = log_prefix(p, tid, image.disk * 8, 8,
			       leaf.page ? 0x5800 : 0x5000, image.page, BS);
	if (leaf.page)
		p = log_prefix(
		    p, tid, leaf.disk * 8, 8, leaf.node ? 0x7800 : 0x6800,
		    leaf.page,
		    leaf.node ? roundup2(64 + 8 * be16dec(leaf.page + 56), 128)
			      : BS);
	for (unsigned k = 0; k < leaf.used; k++) {
		struct da_buffer *z = &leaf.extra[k];
		p = log_prefix(p, tid, z->disk * 8, 8, z->type, z->p, z->bytes);
	}
	if (c.bm)
		p = log_prefix(p, tid, c.bm_disk * 8, 8, 0x2000, c.bm,
			       roundup2(72 + 16 * be16dec(c.bm + 6), 128));
	if (p + 12 > h + 512 + CHAIN_MAX) {
		g_free(h);
		e = ENOSPC;
		goto out;
	}
	e = finish_transaction(fs, h, p, tid, regions);
	if (e)
		goto failed;
	if (pair.extra[2])
		for (unsigned i = 0; i < 4; i++) {
			uint8_t *p = pair.extra[i];
			be64enc(p + 24, lsn);
			seal_block(p, BS, 52);
			if ((e = g_write_data(fs->cp, pair.disk[i] * BS, p,
					      BS)))
				goto failed;
		}
	if (c.bm) {
		be64enc(c.bm + 32, lsn);
		seal_block(c.bm, BS, 64);
		if ((e = g_write_data(fs->cp, c.bm_disk * BS, c.bm, BS)))
			goto failed;
	}
	if (reclaim) {
		if ((e = write_trees(fs, &c, lsn)))
			goto failed;
		if (!c.base)
			memcpy(sb + 512, c.ag + 512, 512);
		if (c.fl_dirty && !c.base)
			memcpy(sb + 1536, c.ag + 1536, 512);
	}
	for (unsigned k = 0; k < leaf.used; k++) {
		struct da_buffer *z = &leaf.extra[k];
		bool space = z->type == 0x6000 || z->type == 0x5800;
		be64enc(z->p + (space ? 16 : 24), lsn);
		seal_block(z->p, BS, space ? 4 : 12);
		if ((e = g_write_data(fs->cp, z->disk * BS, z->p, BS)))
			goto failed;
	}
	if (leaf.page) {
		be64enc(leaf.page + 24, lsn);
		seal_block(leaf.page, BS, 12);
		if ((e = g_write_data(fs->cp, leaf.disk * BS, leaf.page, BS)))
			goto failed;
	}
	if (external) {
		be64enc(image.page + 16, lsn);
		seal_block(image.page, BS, 4);
		if ((e = g_write_data(fs->cp, image.disk * BS, image.page, BS)))
			goto failed;
	}
	if (!reserve) {
		be64enc(ip + 112, lsn);
		seal_block(ip, 512, 100);
		be64enc(dir + 112, lsn);
		seal_block(dir, 512, 100);
	}
	be64enc(agi + 320, lsn);
	seal_block(agi, 512, 312);
	be64enc(sb + 240, lsn);
	seal_block(sb, 512, 224);
	for (int j = 1; j <= 2; j++) {
		be64enc(page[j] + 24, lsn);
		seal_block(page[j], BS, 52);
	}
	/* Parent and child may share a block. Publish only one final image. */
	if (!reserve && block[3] == block[4]) {
		memcpy(page[3] + (ino % 8) * 512, ip, 512);
		g_free(page[4]);
		page[4] = NULL;
	}
	/* Only the selected AGI sector belongs to the inode update.
	 * Merge staged AGF/AGFL changes into the cached header. */
	if (agno) {
		if (c.base == pair.base && c.other) {
			memcpy(pair.header + 512, c.other + 512, 512);
			memcpy(pair.header + 1536, c.other + 1536, 512);
			g_free(c.other);
			c.other = NULL;
		}
		if ((e = g_write_data(fs->cp, pair.base * BS + 1024, agi, 512)))
			goto failed;
	}
	for (int j = 0; j < 5; j++)
		if (page[j] &&
		    (e = g_write_data(fs->cp, block[j] * BS, page[j], BS)))
			goto failed;
	if ((e = g_io_flush(fs->cp)))
		goto failed;
	if (external) {
		uint64_t b = image.disk;
		drop_line(publish(fs->cache,
				  &fs->cache->meta[(b ^ (b >> 9)) % META_LINES],
				  b, BS, image.page));
		image.page = NULL;
	}
	if (leaf.page) {
		uint64_t b = leaf.disk;
		drop_line(publish(fs->cache,
				  &fs->cache->meta[(b ^ (b >> 9)) % META_LINES],
				  b, BS, leaf.page));
		leaf.page = NULL;
	}
	fs->freeblocks = be64dec(sb + 144);
	if (!reserve) {
		if (promoted)
			parent->count = be64dec(dir + 24);
		parent->size = be64dec(dir + 56);
		memcpy(parent->data, dir, 512);
	}
	for (int j = 0; j < 6; j++) {
		if (!page[j])
			continue;
		uint64_t b = block[j];
		drop_line(publish(fs->cache,
				  &fs->cache->meta[(b ^ (b >> 9)) % META_LINES],
				  b, BS, page[j]));
		page[j] = NULL;
	}
	goto out;
failed:
	fs->failed = true;
out:
	for (unsigned i = 0; i < 4; i++)
		if (pair.extra[i]) {
			if (e || pair.existing)
				g_free(pair.extra[i]);
			else {
				uint64_t b = pair.disk[i];
				drop_line(publish(
				    fs->cache,
				    &fs->cache
					 ->meta[(b ^ (b >> 9)) % META_LINES],
				    b, BS, pair.extra[i]));
			}
		}
	for (unsigned k = 0; k < leaf.used; k++) {
		struct da_buffer *z = &leaf.extra[k];
		if (!z->p)
			continue;
		if (e)
			g_free(z->p);
		else
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(z->disk ^ (z->disk >> 9)) %
					     META_LINES],
			    z->disk, BS, z->p));
	}
	if (leaf.page)
		g_free(leaf.page);
	if (image.page)
		g_free(image.page);
	/* The shared pages above already contain the final child and AG0. */
	if (c.ag) {
		g_free(c.ag);
		c.ag = NULL;
	}
	if (c.page) {
		g_free(c.page);
		c.page = NULL;
	}
	release_changes(fs, c, e);
	for (int j = 0; j < 6; j++)
		if (page[j])
			g_free(page[j]);
	if (!e && reserve) {
		reserved = !internal;
		c = (struct changes){.shrink = true};
		external = parent->data[5] != LOCAL;
		reclaim = false;
		goto retry;
	}
	if (!e && deleting && !directory && large_dir(parent)) {
		unsigned last = parent->size / BS - 1;
		if (leaf.compact_db && leaf.compact_db != last)
			compact_page(fs, parent, leaf.compact_db);
		compact_page(fs, parent, last);
		join_directory(fs, parent, name_hash(cn));
	}
	sx_xunlock(&fs->inode_lock);
	if (e)
		return e;
	cache_purge_negative(dvp);
	if (deleting) {
		cache_purge(victim);
		vfs_hash_remove(victim);
		NODE(victim)->removed = true;
		return 0;
	}
	return VFS_VGET(dvp->v_mount, ino, LK_EXCLUSIVE, result);
}

static int xw_create(struct vop_create_args *ap)
{
	if (ap->a_vap->va_type != VREG)
		return EOPNOTSUPP;
	return change_name(ap->a_dvp, ap->a_vpp, NULL, ap->a_cnp, ap->a_vap,
			   false, NULL);
}
static int xw_mkdir(struct vop_mkdir_args *ap)
{
	return change_name(ap->a_dvp, ap->a_vpp, NULL, ap->a_cnp, ap->a_vap,
			   true, NULL);
}
static int xw_remove(struct vop_remove_args *ap)
{
	return change_name(ap->a_dvp, NULL, ap->a_vp, ap->a_cnp, NULL, false,
			   NULL);
}
static int xw_rmdir(struct vop_rmdir_args *ap)
{
	return change_name(ap->a_dvp, NULL, ap->a_vp, ap->a_cnp, NULL, true,
			   NULL);
}

#include "sparse.inc"
static int xw_setattr(struct vop_setattr_args *ap)
{
	struct vattr *va = ap->a_vap;
	struct vnode *vp = ap->a_vp;

	if (!write_slot(vp) || ap->a_cred->cr_uid != 0 ||
	    (vp->v_mount->mnt_flag & MNT_RDONLY))
		return EROFS;
	if (va->va_size > (1ULL << 40) || va->va_mode != (u_short)VNOVAL ||
	    va->va_flags != VNOVAL || va->va_uid != (uid_t)VNOVAL ||
	    va->va_gid != (gid_t)VNOVAL || va->va_atime.tv_sec != VNOVAL ||
	    va->va_mtime.tv_sec != VNOVAL || va->va_birthtime.tv_sec != VNOVAL)
		return EOPNOTSUPP;
	struct node *n = NODE(vp);

	if (be64dec(n->data + 120) & 2)
		return EOPNOTSUPP;
	if (va->va_size == n->size)
		return 0;
	if (n->ino < 136 || n->ino / 8 >= VOL(vp)->agsize ||
	    (n->data[82] &&
	     !(n->data[5] == BTREE && be16dec(n->data + CORE) > 1 &&
	       n->data[83] == LOCAL)) ||
	    (be16dec(n->data + 90) & 2))
		return EOPNOTSUPP;
	int e = xw_drain(vp, true);
	if (!e)
		e = vinvalbuf(vp, 0, 0, 0);
	if (e)
		return e;
	struct volume *fs = VOL(vp);
	if (n->data[5] == BTREE ? va->va_size >= n->size
				: va->va_size >= mapped_end(n)) {
		sx_xlock(&fs->inode_lock);
		e = fs->failed ? EIO : resize_hole(fs, n, va->va_size);
		if (e)
			fs->failed = true;
		sx_xunlock(&fs->inode_lock);
		if (!e)
			vnode_pager_setsize(vp, n->size);
		return e;
	}
	struct changes c = {.shrink = true, .newsize = va->va_size};
	uint8_t *ip;
	uint64_t target;
	sx_xlock(&fs->inode_lock);
	e = fs->failed ? EIO : layout_prepare(fs, n, &c, 0, &ip, &target);
	if (!e) {
		e = layout_commit(fs, &c, ip);
		if (e)
			fs->failed = true;
		else {
			memcpy(n->data, ip, 512);
			n->size = va->va_size;
			n->count = be64dec(ip + 24);
			fs->freeblocks = be64dec(c.ag + 144);
		}
	}
	release_changes(fs, c, e);
	sx_xunlock(&fs->inode_lock);
	if (!e)
		vnode_pager_setsize(vp, n->size);
	return e;
}

/* Rename within one shortform directory. The destination directory is
 * already locked. Check the source entry against the supplied inode before
 * committing the modified directory fork in one log item. */
static int rename_local(struct vop_rename_args *ap)
{
	struct vnode *dvp = ap->a_tdvp;
	struct volume *fs = VOL(dvp);
	struct node *dir = NODE(dvp), *src = NODE(ap->a_fvp);
	if (dvp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;
	if (ap->a_tcnp->cn_cred->cr_uid)
		return EPERM;
	if (dir->ino < 128 || (dir->ino / 8 >= fs->agsize && !large_dir(dir)) ||
	    (!writable_dir(dir) && !large_dir(dir)) || dir->data[82] ||
	    be16dec(dir->data + 90) || be64dec(dir->data + 120) != 24 ||
	    be16dec(src->data + 90) || src->ino < 136 ||
	    (src->ino / 8 >= fs->agsize && !large_dir(dir)))
		return EOPNOTSUPP;
	bool directory = ap->a_fvp->v_type == VDIR;
	if (!directory && ap->a_fvp->v_type != VREG)
		return EOPNOTSUPP;
	uint64_t block = dir->ino / 8;
	struct block_image image = {0};
	struct leaf_image leaf = {0};
	bool external = dir->data[5] != LOCAL;
	uint8_t *page = NULL;
	sx_xlock(&fs->inode_lock);
	int e = EIO;
	if (fs->failed || !fs->cycle || fs->cycle >= 0xfeedbabd ||
	    fs->logblocks < 17 || fs->next >= fs->logblocks * 8 ||
	    owner_check(fs, block, 1, (uint64_t)-7, 0))
		goto done;
	if ((e = large_prepare(fs, dir, ap->a_tcnp,
			       ap->a_tcnp->cn_namelen >
				   ap->a_fcnp->cn_namelen)))
		goto done;
	if ((e = read_block(fs, block, &page)))
		goto done;
	uint8_t *ip = page + 512 * (dir->ino % 8);
	if (memcmp(ip, dir->data, 512) || !valid_crc(ip, 512, 100)) {
		e = EIO;
		goto done;
	}
	if (external && dir->count >= 2) {
		if (directory || map_block(fs, dir, DA_ROOT, &leaf.disk) ||
		    !leaf.disk ||
		    owner_check(fs, leaf.disk, 1, dir->ino, DA_ROOT)) {
			e = EOPNOTSUPP;
			goto done;
		}
		if ((e = read_block(fs, leaf.disk, &leaf.page)))
			goto done;
		uint8_t *r = leaf.page;
		if (be16dec(r + 8) != DA_NODE || !valid_crc(r, BS, 12) ||
		    be64dec(r + 16) != leaf.disk * 8 ||
		    memcmp(r + 32, fs->uuid, 16) ||
		    be64dec(r + 48) != dir->ino) {
			e = EOPNOTSUPP;
			goto done;
		}
		if (large_dir(dir)) {
			if ((e = large_edit(fs, dir, &image, &leaf, ap->a_fcnp,
					    ap->a_tcnp, src->ino, true)))
				goto done;
		} else if ((e = da_modify(fs, dir, &image, &leaf, ap->a_fcnp,
					  ap->a_tcnp, src->ino, false)))
			goto done;
	} else if (external) {
		if ((e = edit_block(fs, dir, &image, ap->a_fcnp, src->ino,
				    directory, true, ap->a_tcnp)))
			goto done;
	} else if ((e = erase_name(ip, ap->a_fcnp, src->ino, directory)) ||
		   (e = insert_name(ip, ap->a_tcnp, src->ino, directory)))
		goto done;
	struct timespec ts;
	nanotime(&ts);
	uint64_t stamp =
	    ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 + ts.tv_nsec;
	be64enc(ip + 40, stamp);
	be64enc(ip + 48, stamp);
	be64enc(ip + 104, be64dec(ip + 104) + 1);
	uint32_t tid = 0xd000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	uint8_t *h = g_malloc(18 * BS, M_WAITOK);
	memset(h, 0, 18 * BS);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	unsigned regions = 3 + external + 2 * (leaf.used + leaf.node);
	le32enc(p + 12, regions);
	p = creation_item(p + 16, tid, ip, external ? 0 : be64dec(ip + 56));
	if (external)
		p = log_prefix(p, tid, image.disk * 8, 8,
			       leaf.node ? 0x5800 : 0x5000, image.page, BS);
	if (leaf.node)
		p = log_prefix(p, tid, leaf.disk * 8, 8, 0x7800, leaf.page,
			       roundup2(64 + 8 * be16dec(leaf.page + 56), 128));
	for (unsigned k = 0; k < leaf.used; k++) {
		struct da_buffer *z = &leaf.extra[k];
		p = log_prefix(p, tid, z->disk * 8, 8, z->type, z->p, z->bytes);
	}
	e = finish_transaction(fs, h, p, tid, regions);
	for (unsigned k = 0; !e && k < leaf.used; k++) {
		struct da_buffer *z = &leaf.extra[k];
		bool data = z->type == 0x6000 || z->type == 0x5800;
		be64enc(z->p + (data ? 16 : 24), lsn);
		seal_block(z->p, BS, data ? 4 : 12);
		e = g_write_data(fs->cp, z->disk * BS, z->p, BS);
	}
	if (!e && leaf.node) {
		be64enc(leaf.page + 24, lsn);
		seal_block(leaf.page, BS, 12);
		e = g_write_data(fs->cp, leaf.disk * BS, leaf.page, BS);
	}

	if (!e && external) {
		be64enc(image.page + 16, lsn);
		seal_block(image.page, BS, 4);
		e = g_write_data(fs->cp, image.disk * BS, image.page, BS);
	}
	if (!e) {
		be64enc(ip + 112, lsn);
		seal_block(ip, 512, 100);
		e = g_write_data(fs->cp, block * BS, page, BS);
		if (!e)
			e = g_io_flush(fs->cp);
	}
	if (e) {
		fs->failed = true;
		goto done;
	}
	if (external) {
		uint64_t b = image.disk;
		drop_line(publish(fs->cache,
				  &fs->cache->meta[(b ^ (b >> 9)) % META_LINES],
				  b, BS, image.page));
		image.page = NULL;
	}
	memcpy(dir->data, ip, 512);
	dir->size = be64dec(ip + 56);
	drop_line(publish(fs->cache,
			  &fs->cache->meta[(block ^ (block >> 9)) % META_LINES],
			  block, BS, page));
	page = NULL;
done:
	for (unsigned k = 0; k <= leaf.used; k++) {
		uint8_t *data = k == leaf.used ? leaf.page : leaf.extra[k].p;
		uint64_t d = k == leaf.used ? leaf.disk : leaf.extra[k].disk;
		if (!data)
			continue;
		if (e)
			g_free(data);
		else
			drop_line(publish(
			    fs->cache,
			    &fs->cache->meta[(d ^ (d >> 9)) % META_LINES], d,
			    BS, data));
	}
	if (image.page)
		g_free(image.page);
	if (page)
		g_free(page);
	sx_xunlock(&fs->inode_lock);
	if (!e) {
		cache_purge(ap->a_fvp);
		cache_purge_negative(dvp);
	}
	return e;
}

#include "move.inc"
static int xrename(struct vop_rename_args *ap)
{
	int e = EOPNOTSUPP;
	if (ap->a_fdvp == ap->a_tdvp && !ap->a_tvp)
		e = rename_local(ap);
	else if (ap->a_tvp == ap->a_fvp)
		e = 0;
	else if (!ap->a_tvp && ap->a_fvp->v_type == VDIR &&
		 ap->a_fvp != ap->a_tdvp && ap->a_fvp != ap->a_fdvp)
		e = move_file(ap);
	else if (ap->a_fvp->v_type == VREG && NODE(ap->a_fvp)->ino >= 136 &&
		 (NODE(ap->a_fvp)->ino / 8 < VOL(ap->a_fvp)->agsize ||
		  (!ap->a_tvp && large_dir(NODE(ap->a_fdvp)) &&
		   large_dir(NODE(ap->a_tdvp)))) &&
		 xw_slot(ap->a_fvp)) {
		if (!ap->a_tvp)
			e = move_file(ap);
		else if (ap->a_fdvp == ap->a_tdvp &&
			 ap->a_tvp->v_type == VREG) {
			e = change_name(ap->a_tdvp, NULL, ap->a_tvp, ap->a_tcnp,
					NULL, false, ap);
			if (!e)
				cache_purge(ap->a_fvp);
		}
	}
	if (ap->a_tvp == ap->a_tdvp)
		vrele(ap->a_tdvp);
	else
		vput(ap->a_tdvp);
	if (ap->a_tvp)
		vput(ap->a_tvp);
	vrele(ap->a_fdvp);
	vrele(ap->a_fvp);
	return e;
}
