/* SPDX-License-Identifier: BSD-2-Clause */
/* Namespace operations on shortform and existing XDB3 directories.
 * Keep the directory, inode and allocation changes in one log record. */
static uint8_t *creation_item(uint8_t *p, uint32_t tid, uint8_t *ip,
			      uint64_t inode_block, unsigned bytes)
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
	le64enc(p + 40, inode_log_sector(ino, inode_block));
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

#include "shortform.inc"

#include "dirwrite.inc"
#include "leafwrite.inc"
#include "rename.inc"
#include "retiredir.inc"
#include "chunks.inc"
/* Log the name, inode bitmap and any returned blocks together.
 * A victim must be closed and have no other references. */
#include "inodeag.inc"
#include "v5orphan.inc"
static int change_name(struct vnode *dvp, struct vnode **result,
		       struct vnode *victim, struct componentname *cn,
		       struct vattr *va, unsigned type,
		       struct vop_rename_args *replace, bool linking,
		       const char *target)
{
	struct volume *fs = VOL(dvp);
	struct node *parent = NODE(dvp);
	bool deleting = victim != NULL && !linking;
	bool directory = type == XFT_DIR;
	bool symlink = type == XFT_SYMLINK;
	bool last_link = deleting && (directory || be32dec(NODE(victim)->data + 16) == 1);
	bool defer_retirement = last_link && vrefcnt(victim) > 1;
	bool retire = last_link && !defer_retirement;
	/* A link-count-only change never touches INOBT/FINOBT. In particular,
	 * a Linux-created inode can live in a full chunk absent from FINOBT. */
	bool count_only = linking || (deleting && !retire);
	unsigned target_len = target ? strlen(target) : 0;
	if (!type || (linking && directory))
		return EOPNOTSUPP;
	if (target && (!target_len || target_len >= MAXPATHLEN))
		return target_len ? ENAMETOOLONG : ENOENT;
	bool promoted = false;
	bool cross = replace && replace->a_fdvp != replace->a_tdvp;
	struct rename_source origin = {0};
	struct rename_child moving = {0};
	struct retire_directory retired_directory = {0};
	bool directory_replacement = directory && replace;
	bool retire_mapped_fork = false;
	bool origin_shared = false;
	struct leaf_image leaf = {0};
	bool external = parent->data[5] != LOCAL;
	struct block_image image = {0};
	bool reclaim = false;
	struct changes c = {.shrink = true};
	struct changes *remote = NULL;
	uint8_t *remote_page = NULL;
	uint64_t remote_disk = 0;
	uint64_t remote_cost = 0;
	bool remote_link = target_len > 512 - CORE;
	if (result)
		*result = NULL;
	if (cn->cn_cred->cr_uid || (dvp->v_mount->mnt_flag & MNT_RDONLY) ||
	    parent->ino < 128 ||
	    (!writable_dir(parent) && !large_dir(parent)) ||
	    !empty_attribute_fork(parent->data) ||
	    be16dec(parent->data + 90) || be64dec(parent->data + 120) != 24 ||
	    (be16dec(parent->data + 2) & S_ISGID))
		return EROFS;
	if (victim) {
		struct node *v = NODE(victim);
		if (victim == dvp || !namespace_inode(fs, v->ino) ||
		    (be64dec(v->data + 120) & 2) || !empty_attribute_fork(v->data) ||
		    namespace_type(victim->v_type) != type ||
		    !be32dec(v->data + 16) || (linking && be32dec(v->data + 16) >= 0x7fffffff))
			return EOPNOTSUPP;
		if (defer_retirement && (type != XFT_REG || !write_slot(victim)))
			return EBUSY;
		if (directory) {
			if (be32dec(v->data + 16) != 2)
				return ENOTEMPTY;
			if (v->data[5] == LOCAL) {
				uint64_t parent_number;
				if (shortform_parent(v->data, &parent_number) ||
				    v->data[CORE] || parent_number != parent->ino ||
				    v->count || be64dec(v->data + 64))
					return ENOTEMPTY;
			} else if ((v->data[5] == EXTENTS || v->data[5] == BTREE) &&
			    !be16dec(v->data + 90) && be64dec(v->data + 120) == 24)
				retire_mapped_fork = true;
			else
				return EOPNOTSUPP;
		} else if (symlink) {
			/* Free the single initialized remote block together with
			 * the last name. Reject other layouts before changing it. */
			if (retire) {
				if (v->data[5] == LOCAL) {
					if (v->count || be64dec(v->data + 64))
						return EIO;
				} else if (v->data[5] == EXTENTS && v->count == 1 &&
				    be64dec(v->data + 64) == 1 &&
				    be64dec(v->data + CORE) == 0 &&
				    (be64dec(v->data + CORE + 8) & 0x1fffff) == 1) {
					reclaim = true;
				} else
					return EOPNOTSUPP;
			}
		} else {
			/* A closed, non-shared BMAP file can be retired even
			 * when its tree is outside the ordinary truncate editor. */
			bool mapped = v->data[5] == BTREE && v->count &&
			    !(be16dec(v->data + 90) & ~XFS_INODE_PREALLOC) &&
			    be64dec(v->data + 120) == 24 && !(be16dec(v->data + 2) & 06000);
			if ((!xw_slot(victim) && !mapped) ||
			    (!v->count && be64dec(v->data + 64)))
				return EOPNOTSUPP;
			int err = xw_drain(victim, true);
			if (!err && retire)
				err = vinvalbuf(victim, 0, 0, 0);
			if (err)
				return err;
			retire_mapped_fork = retire && mapped;
			reclaim = retire && v->count != 0 && !retire_mapped_fork;
		}
	}
	/* Reserve a complete chunk independently of the namespace operation.
	 * An interrupted create can leave free slots, never a partial name. */
	bool reserved = false;
	unsigned splits = 0;
	sx_xlock(&fs->inode_lock);
	if (deleting)
		compact_leaf1_tail(fs, cross ? NODE(replace->a_fdvp) : parent);
	if (deleting && !replace && parent->count >= 2 &&
	    parent->data[5] != LOCAL) {
		uint64_t root_disk;
		uint8_t *root;
		if (!large_page(fs, parent, DA_ROOT, &root_disk, &root)) {
			bool indexed = be16dec(root + 8) == DA_NODE &&
			    valid_crc(root, BS, 12);
			g_free(root);
			if (indexed) {
				struct walk w = {.name = cn};
				if (!index_lookup(fs, parent, &w) &&
				    w.found == NODE(victim)->ino && w.found_db)
					compact_page(fs, parent, w.found_db);
			}
		}
	}
	/* Keep ordinary files near their directory. New directories rotate
	 * across all AGs; shortform directories can encode 64-bit inodes. */
	unsigned shift = fs->aglog + 3;
	unsigned preferred = parent->ino >> shift;
	if (!deleting) {
		int pre = !linking && !directory && large_dir(parent)
			      ? choose_inode_ag(fs, shift, &preferred)
			      : 0;
		/* The paired-tree selector is advisory. If no preferred AG
		 * fits its fast-path profile, try the actual allocator. */
		if (pre == EOPNOTSUPP) {
			preferred = parent->ino >> shift;
			pre = 0;
		}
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
	unsigned agno = (victim ? NODE(victim)->ino : parent->ino) >> shift;
	/* Linux may have full chunks absent from FINOBT in the parent AG.
	 * Prefer a separate allocation group with paired roots for new files.
	 */
	if (large_dir(parent) && !victim && !directory)
		agno = preferred;
	if (directory && !victim) {
		agno = fs->dir_ag++ % fs->agcount;
	}
	unsigned attempted_groups = 0;
	int allocation_error = ENOSPC;
retry:;
	bool reserve = false, internal = false, retry_group = false;
	struct inode_pair pair = {.agno = agno,
				  .base = (uint64_t)agno * fs->agsize,
				  .ino_base = (uint64_t)agno << shift};
	/* The last group can end before the nominal AG boundary. */
	pair.length = MIN((uint64_t)fs->agsize, fs->blocks - pair.base);
	uint8_t *page[6] = {0};
	uint64_t block[] = {0, pair.base + 3, pair.base + 4, parent_block,
			    0, pair.base};
	uint64_t ino = 0;
	int e = 0;
	if (fs->failed || !fs->cycle || fs->cycle >= 0xfeedbabd ||
	    fs->logblocks < 17 || fs->next >= fs->logblocks * 8) {
		e = EIO;
		goto out;
	}
	for (int j = 0; j < 4; j++)
		if ((!count_only || j == 0 || j == 3) && (e = read_block(fs, block[j], &page[j])))
			goto out;
	if ((!count_only || defer_retirement) && agno && (e = read_block(fs, pair.base, &page[5])))
		goto out;
	pair.header = agno ? page[5] : page[0];
	uint8_t *sb = page[0], *agi = NULL, *t = NULL, *ft = NULL;
	uint8_t *dir = page[3] + (parent->ino % 8) * 512;
	uint8_t *record = NULL;
	unsigned choice = 0, bit = 0;
	uint64_t mask = 0;
	bool growing = false, leaf_roots = false;
	if (count_only) {
		ino = NODE(victim)->ino;
		e = EIO;
		if (!valid_crc(sb, 512, 224) || memcmp(parent->data, dir, 512) ||
		    owner_check(fs, block[3], 1, (uint64_t)-7, 0) ||
		    physical(fs, ino >> 3, &block[4]))
			goto out;
	} else {
		uint64_t wanted = deleting ? NODE(victim)->ino - pair.ino_base : 0;
		if ((e = inode_select(fs, &pair, page, block, wanted))) {
			retry_group = true;
			goto out;
		}
		agi = pair.header + 1024;
		t = page[1];
		ft = page[2];
		e = EIO;
		leaf_roots = !pair.existing;
		bool independent = false;
		unsigned leaf_free = 0;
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
		    be16dec(t + 6) > MAX_CHUNKS ||
		    (leaf_roots ? inode_leaf_validate(t, ft, &leaf_free, &independent) :
		    (be16dec(t + 6) != be16dec(ft + 6) ||
		    memcmp(t + 56, ft + 56, 16 * be16dec(t + 6)))) ||
		    (!agno && !pair.existing && be32dec(t + 56) != 128) ||
		    memcmp(parent->data, dir, 512) ||
		    owner_check(fs, block[3], 1, (uint64_t)-7, 0))
			goto out;
		unsigned chunks = be16dec(t + 6), freecount = pair.other_free;
		choice = chunks;
		for (unsigned j = 0; j < chunks; j++) {
			uint8_t *r = t + 56 + 16 * j;
			uint64_t bits = be64dec(r + 8);
			unsigned start = be32dec(r);
			if (start % 64 || start / 8 + 8 > pair.length ||
			    be16dec(r + 4) || r[6] != 64 || (!leaf_roots && !r[7]) ||
			    r[7] != __builtin_popcountll(bits) ||
			    (j && start <= be32dec(r - 16)))
				goto out;
			freecount += r[7];
			if (deleting) {
				if (wanted >= start && wanted - start < 64)
					choice = j;
			} else if (choice == chunks && r[7] > (independent ? 0 : 1) &&
				   (bits & ((j || (independent && agno)) ? UINT64_MAX : ~255ULL)))
				choice = j;
		}
		if ((leaf_roots && freecount != leaf_free) ||
		    be32dec(agi + 28) != freecount || be64dec(sb + 136) < freecount)
			goto out;
		growing = choice == chunks;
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
			if (independent && chunks == MAX_CHUNKS) {
				e = EOPNOTSUPP;
				retry_group = true;
				goto out;
			}
			if (chunks == MAX_CHUNKS && pair.existing &&
			    be16dec(pair.extra[0] + 6) == IB_FAN) {
				if (++splits > 16) {
					e = EFBIG;
					goto out;
				}
				if ((e = inode_make_room(fs, &pair, &c, page, block))) {
					retry_group = true;
					goto out;
				}
				t = page[1];
				ft = page[2];
				internal = true;
			} else if ((e = grow_chunk(fs, &c, sb, t, ft, &pair, page,
						   block))) {
				retry_group = true;
				goto out;
			}
			if ((e = rm_finish(fs, &c, (c.base ? c.other : c.ag) + 512))) {
				retry_group = true;
				goto out;
			}
			reserve = reclaim = true;
			external = false;
			goto commit;
		}
		record = t + 56 + 16 * choice;
		mask = be64dec(record + 8);
		bit =
		    deleting ? wanted - be32dec(record)
			     : __builtin_ctzll(mask & ((choice || (independent && agno)) ?
				 UINT64_MAX : ~255ULL));
		e = EIO;
		if (!!(mask & (1ULL << bit)) == deleting)
			goto out;
		uint64_t full = pair.ino_base + be32dec(record) + bit;
		if (physical(fs, full >> 3, &block[4]))
			goto out;
		ino = full;
	}
	if (!namespace_inode(fs, ino) ||
	    (!growing && owner_check(fs, block[4], 1, (uint64_t)-7, 0)))
		goto out;
	if ((e = read_block(fs, block[4], &page[4])))
		goto out;
	uint8_t *ip = page[4] + (ino % 8) * 512;
	e = EIO;
	if (!valid_crc(ip, 512, 100) || be16dec(ip) != 0x494e || ip[4] != 3 ||
	    (victim ? memcmp(ip, NODE(victim)->data, 512)
		      : be16dec(ip + 2)) ||
	    be64dec(ip + 152) != ino || memcmp(ip + 160, fs->uuid, 16))
		goto out;
	if (defer_retirement) {
		/* No allocation bit is freed until the last vnode reference.
		 * Stage the AGI head and next pointer with name removal. */
		agi = pair.header + 1024;
		if (!v5_orphan_agi(fs, agi, agno)) {
			e = EIO;
			goto out;
		}
		e = v5_orphan_preflight(fs, ino);
		if (!e)
			e = orphan_insert_link(fs, NODE(victim), ip, agi);
		if (e)
			goto out;
	}
	if (reclaim && !growing) {
		uint8_t *unused;
		uint64_t target;
		e = layout_prepare(fs, NODE(victim), &c, 0, &unused, &target);
		if (e)
			goto out;
		if (replace && (be64dec(unused + 24) ||
		    be64dec(unused + 56) || be64dec(unused + 64))) {
			e = EOPNOTSUPP;
			goto out;
		}
		/* Use the updated AGF and free count in the shared superblock
		 * page. */
		memcpy(sb, c.ag, 1024);
	}
	if (retire_mapped_fork) {
		e = prepare_fork_retirement(fs, NODE(victim), parent->ino,
		    directory, &retired_directory);
		if (e)
			goto out;
		if (retired_directory.released > fs->blocks - be64dec(sb + 144)) {
			e = EIO;
			goto out;
		}
		be64enc(sb + 144, be64dec(sb + 144) + retired_directory.released);
	}
	if (directory_replacement) {
		e = stage_rename_child(fs, &moving, replace);
		if (e)
			goto out;
	}
	if (cross) {
		e = stage_rename_source(fs, &origin, replace);
		if (!e)
			e = retarget_parent(fs, parent, dir, &image, cn, ino,
				NODE(replace->a_fvp)->ino, type,
				namespace_type(replace->a_fvp->v_type));
	} else if (external && replace && parent->count >= 2)
		e = rename_replace_indexed(fs, parent, dir, &image, &leaf, &c,
		    replace, ino);
	else if (external && replace)
		e = edit_block(fs, parent, &image, replace->a_fcnp,
		    NODE(replace->a_fvp)->ino, namespace_type(replace->a_fvp->v_type),
		    true, cn, ino, type);
	else if (external && parent->count >= 2)
		e = leaf_edit(fs, parent, dir, &image, &leaf, &c, cn, ino,
			      type, deleting);
	else if (external)
		e = edit_block(fs, parent, &image, cn, ino, type, deleting,
			       NULL, 0, 0);
	else
		e = deleting ? erase_name(dir, cn, ino, type)
			     : insert_name(dir, cn, ino, type);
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
			      type, false);
		if (!e) {
			promoted = reclaim = true;
			memcpy(sb, c.ag, 1024);
		}
	}
	if (e == ENOSPC && !external && !deleting && !growing && !replace) {
		e = promote_dir(fs, parent, dir, &c, &image, cn, ino,
				type);
		if (!e) {
			promoted = external = reclaim = true;
			memcpy(sb, c.ag, 1024);
		}
	}
	if (e)
		goto out;
	/* Replace the target and retire its inode and data in the
	 * same record as the directory change. No intermediate unlink. */
	if (replace && !cross && !external) {
		uint64_t source = NODE(replace->a_fvp)->ino;
		if ((e = erase_name(dir, replace->a_fcnp, source, namespace_type(replace->a_fvp->v_type))) ||
		    (e = insert_name(dir, cn, source, namespace_type(replace->a_fvp->v_type))))
			goto out;
	}
	if (directory) {
		/* In a cross-parent replacement the new parent's directory
		 * link is retained; the old parent loses one link. Within
		 * one parent two directory names become one. */
		uint8_t *link_parent = directory_replacement && cross ?
		    origin.ip : dir;
		unsigned links = be32dec(link_parent + 16);
		if (deleting ? links < 3 : links == UINT32_MAX) {
			e = EIO;
			goto out;
		}
		be32enc(link_parent + 16, links + (deleting ? -1 : 1));
	}
	if (!count_only) {
		be64enc(record + 8, mask ^ (1ULL << bit));
		record[7] += deleting ? 1 : -1;
		if (leaf_roots) {
			if ((e = inode_leaf_update_free(ft, record)))
				goto out;
		} else
			memcpy(ft + 56 + 16 * choice, record, 16);
		be32enc(agi + 28, be32dec(agi + 28) + (deleting ? 1 : -1));
		be64enc(sb + 136, be64dec(sb + 136) + (deleting ? 1 : -1));
		uint32_t gen = be32dec(ip + 92);
		memset(ip, 0, 512);
		be16enc(ip, 0x494e);
		be16enc(ip + 2, deleting ? 0
					 : (directory ? S_IFDIR : symlink ? S_IFLNK : S_IFREG) |
					       (va->va_mode & 0777));
		ip[4] = 3;
		ip[5] = EXTENTS;
		be32enc(ip + 12, cn->cn_cred->cr_gid);
		be32enc(ip + 16, deleting ? 0 : (directory ? 2 : 1));
		if (directory && !deleting) {
			ip[5] = LOCAL;
			unsigned parent_width = parent->ino > UINT32_MAX ? 8 : 4;
			ip[CORE + 1] = parent_width == 8;
			be64enc(ip + 56, 2 + parent_width);
			shortform_put_inode(ip + CORE + 2, parent_width, parent->ino);
		}
		if (target && !remote_link) {
			ip[5] = LOCAL;
			be64enc(ip + 56, target_len);
			memcpy(ip + CORE, target, target_len);
		}
		ip[83] = EXTENTS;
		be32enc(ip + 92, gen + deleting);
		be32enc(ip + 96, UINT32_MAX);
		be64enc(ip + 104, 1);
		be64enc(ip + 120, 24);
		be64enc(ip + 152, ino);
		memcpy(ip + 160, fs->uuid, 16);
	} else {
		/* Preserve the entire existing inode and both forks. */
		be32enc(ip + 16, be32dec(ip + 16) + (linking ? 1 : -1));
		be64enc(ip + 104, be64dec(ip + 104) + 1);
	}
	struct timespec ts;
	nanotime(&ts);
	uint64_t stamp =
	    ((uint64_t)ts.tv_sec + 2147483648ULL) * 1000000000 + ts.tv_nsec;
	if (!count_only) {
		be64enc(ip + 32, stamp);
		be64enc(ip + 40, stamp);
		be64enc(ip + 144, stamp);
	}
	be64enc(ip + 48, stamp);
	be64enc(dir + 40, stamp);
	be64enc(dir + 48, stamp);
	be64enc(dir + 104, be64dec(dir + 104) + 1);
	if (directory_replacement) {
		be64enc(moving.inode + 48, stamp);
		be64enc(moving.inode + 104, be64dec(moving.inode + 104) + 1);
	}
	if (cross) {
		be64enc(origin.ip + 40, stamp);
		be64enc(origin.ip + 48, stamp);
		be64enc(origin.ip + 104, be64dec(origin.ip + 104) + 1);
	}
	/* A remote link owns one XSLM block. Stage its allocation before
	 * committing the inode and name. If the parent also grew, use a
	 * different AG so the two private free-space trees cannot overlap. */
	if (remote_link) {
		struct node *new = g_malloc(sizeof(*new) + 512, M_WAITOK | M_ZERO);
		new->ino = ino;
		new->forklen = 512 - CORE;
		memcpy(new->data, ip, 512);
		remote = g_malloc(sizeof(*remote), M_WAITOK | M_ZERO);
		remote->new_inode = true;
		remote->avoid_base = c.ag ? c.base : UINT64_MAX;
		uint8_t *updated;
		uint64_t before = be64dec(sb + 144);
		e = layout_prepare(fs, new, remote, 1, &updated, &remote_disk);
		g_free(new);
		if (e)
			goto out;
		/* The second allocator saw the original superblock. Merge its
		 * free-block delta, never copy its old inode or AGI counters. */
		uint64_t free_after = be64dec(remote->ag + 144);
		uint8_t *original = NULL;
		if ((e = read_block(fs, 0, &original)))
			goto out;
		uint64_t free_before = be64dec(original + 144);
		g_free(original);
		if (free_after > free_before || free_before - free_after > before) {
			e = EIO;
			goto out;
		}
		remote_cost = free_before - free_after;
		be64enc(sb + 144, before - remote_cost);
		be64enc(ip + 24, 1);
		be64enc(ip + 56, target_len);
		be64enc(ip + 64, 1);
		memcpy(ip + CORE, updated + CORE, 16);
		/* Ordered payload: it is still unreachable before COMMIT.
		 * finish_transaction flushes it before publishing the name. */
		remote_page = g_malloc(BS, M_WAITOK | M_ZERO);
		be32enc(remote_page, 0x58534c4d);
		be32enc(remote_page + 8, target_len);
		memcpy(remote_page + 16, fs->uuid, 16);
		be64enc(remote_page + 32, ino);
		be64enc(remote_page + 40, remote_disk * 8);
		be64enc(remote_page + 48, ((uint64_t)fs->cycle << 32) | fs->next);
		memcpy(remote_page + 56, target, target_len);
		seal_block(remote_page, BS, 12);
		if ((e = g_write_data(fs->cp, remote_disk * BS, remote_page, BS)))
			goto out;
	}

commit:;
	uint32_t tid = 0xc000000 + fs->next;
	uint64_t lsn = ((uint64_t)fs->cycle << 32) | fs->next;
	unsigned directory_regions = retired_regions(&retired_directory);
	if (directory_regions > 512) {
		e = EOPNOTSUPP;
		goto out;
	}
	/* Individual log regions are no larger than a block plus their
	 * operation header. Bound the scratch allocation before emitting
	 * potentially many allocation-group updates; the actual journal
	 * length is checked again after encoding. */
	size_t staging = (cross || remote || directory_regions) ?
	    2 * CHAIN_MAX + (size_t)directory_regions * (BS + 64) :
	    (26 + 2 * c.changed) * BS;
	uint8_t *h = g_malloc(staging, M_WAITOK | M_ZERO);
	uint8_t *p = xw_op(h + 512, tid, 0, 1);
	p = xw_op(p, tid, 16, 0);
	memcpy(p, "NART", 4);
	le32enc(p + 4, 40);
	le32enc(p + 8, tid);
	unsigned regions = (count_only ? 7 : 13) + 2 * c.fl_dirty + (pair.extra[2] ? 8 : 0) +
			   2 * c.changed + (c.bm ? 2 : 0) + 2 * leaf.used +
			   (leaf.page ? 2 : 0) + external + promoted +
			   (reclaim ? 8 : 0) + (!victim && (directory || symlink));
	if (cross)
		regions += source_regions(&origin);
	if (directory_replacement)
		regions += child_regions(&moving);
	regions += directory_regions;
	if (defer_retirement)
		regions += 4; /* AGI + inode-buffer next pointer. */
	if (remote)
		regions += 8 + 2 * remote->fl_dirty + 2 * remote->changed;
	if (reserve)
		regions = 16 + 2 * c.fl_dirty + 2 * c.changed +
			  (pair.extra[2] ? 8 : 0);
	le32enc(p + 12, regions);
	p += 16;
	if (!reserve) {
		if (defer_retirement)
			p = log_iunlink(p, tid, ip, block[4], ino);
		p = creation_item(
		    p, tid, dir, block[3],
		    promoted ? (dir[5] == BTREE ? 88 : 16 * be64dec(dir + 24))
			     : (external ? 0 : be64dec(dir + 56)));
		p = creation_item(p, tid, ip, block[4], !victim &&
		    (directory || symlink) ? (remote ? 16 : be64dec(ip + 56)) : 0);
	}
	if (cross)
		p = log_source(p, tid, &origin);
	if (directory_replacement)
		p = log_child(p, tid, &moving);
	for (unsigned group = 0; group < retired_directory.count; group++)
		p = log_trees(p, tid, &retired_directory.groups[group]);
	if (reclaim)
		p = log_trees(p, tid, &c);
	if (remote)
		p = log_trees(p, tid, remote);
	if (defer_retirement)
		p = log_prefix(p, tid, pair.base * 8 + 2, 1, 0x3800, agi, 384);
	if (!count_only) {
		p = log_prefix(p, tid, pair.base * 8 + 2, 1, 0x3800, agi, 384);
		if (pair.extra[2])
			for (unsigned i = 0; i < 4; i++)
				p = log_prefix(p, tid, pair.disk[i] * 8, 8, 0x2000,
					       pair.extra[i], ib_bytes(pair.extra[i]));
		p = log_prefix(p, tid, block[1] * 8, 8, 0x2000, t, ib_bytes(t));
		p = log_prefix(p, tid, block[2] * 8, 8, 0x2000, ft, ib_bytes(ft));
	}
	p = log_prefix(p, tid, 0, 1, 0x9000, sb, 384);
	if (external)
		p = log_prefix(p, tid, image.disk * 8, 8,
			       (leaf.page || (cross && be32dec(image.page) == 0x58444433))
			       ? 0x5800 : 0x5000, image.page, BS);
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
	if (remote) {
		if ((e = write_trees(fs, remote, lsn)))
			goto failed;
		if (!remote->base) {
			memcpy(sb + 512, remote->ag + 512, 512);
			if (remote->fl_dirty)
				memcpy(sb + 1536, remote->ag + 1536, 512);
		}
	}

	for (unsigned i = 0; i < retired_directory.count; i++) {
		struct changes *group = &retired_directory.groups[i];
		if ((e = write_trees(fs, group, lsn)))
			goto failed;
		if (!group->base) {
			memcpy(sb + 512, group->ag + 512, 512);
			if (group->fl_dirty)
				memcpy(sb + 1536, group->ag + 1536, 512);
		} else if (agno && group->base == pair.base) {
			/* The common inode-AG buffer owns the final AGI. Retain
			 * the allocator's newly sealed AGF/AGFL in that image. */
			memcpy(pair.header + 512, group->other + 512, 512);
			if (group->fl_dirty)
				memcpy(pair.header + 1536, group->other + 1536, 512);
			g_free(group->other);
			group->other = NULL;
		}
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
	if (!count_only || defer_retirement) {
		be64enc(agi + 320, lsn);
		seal_block(agi, 512, 312);
	}
	be64enc(sb + 240, lsn);
	seal_block(sb, 512, 224);
	for (int j = 1; !count_only && j <= 2; j++) {
		be64enc(page[j] + 24, lsn);
		seal_block(page[j], BS, 52);
	}
	if (directory_replacement) {
		if ((e = write_child_parent(fs, &moving, lsn)))
			goto failed;
		be64enc(moving.inode + 112, lsn);
		seal_block(moving.inode, 512, 100);
		/* If the moved child shares an inode cluster with either
		 * parent or the victim, combine the final inode images
		 * before any home write. The later parent/victim merge
		 * updates only their own inode slots. */
		for (unsigned j = 3; j <= 4; j++)
			if (moving.disk == block[j]) {
				memcpy(page[j] + (moving.node->ino % 8) * 512,
				    moving.inode, 512);
				moving.shared = true;
				break;
			}
		if (!moving.shared && cross && moving.disk == origin.disk) {
			memcpy(origin.page + (moving.node->ino % 8) * 512,
			    moving.inode, 512);
			moving.shared = true;
		}
		if (!moving.shared &&
		    (e = g_write_data(fs->cp, moving.disk * BS, moving.page, BS)))
			goto failed;
	}
	/* Merge the source parent into the final shared inode-block image
	 * before the home-write loop. Source removal and victim retirement
	 * have already been committed in one journal transaction. */
	if (cross) {
		if ((e = write_source_buffers(fs, &origin, lsn)))
			goto failed;
		for (unsigned j = 3; j <= 4; j++)
			if (origin.disk == block[j]) {
				memcpy(page[j] + (origin.dir->ino % 8) * 512,
					origin.ip, 512);
				origin_shared = true;
				break;
			}
		if (!origin_shared &&
			(e = g_write_data(fs->cp, origin.disk * BS, origin.page, BS)))
			goto failed;
	}
	/* Parent and child may share a block. Publish only one final image. */
	if (!reserve && block[3] == block[4]) {
		memcpy(page[3] + (ino % 8) * 512, ip, 512);
		g_free(page[4]);
		page[4] = NULL;
		ip = page[3] + (ino % 8) * 512;
	}
	/* Only the selected AGI sector belongs to the inode update.
	 * Merge staged AGF/AGFL changes into the cached header. */
	if (agno && (!count_only || defer_retirement)) {
		if (remote && remote->base == pair.base && remote->other) {
			memcpy(pair.header + 512, remote->other + 512, 512);
			memcpy(pair.header + 1536, remote->other + 1536, 512);
			g_free(remote->other);
			remote->other = NULL;
		}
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
		if (count_only) {
			memcpy(NODE(victim)->data, ip, 512);
			if (defer_retirement)
				orphan_track(fs, NODE(victim));
		}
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
	if (remote_page) {
		if (e)
			g_free(remote_page);
		else
			drop_line(publish(fs->cache, &fs->cache->meta[
			    (remote_disk ^ (remote_disk >> 9)) % META_LINES],
			    remote_disk, BS, remote_page));
	}
	if (remote) {
		/* Only the merged superblock and inode buffers may be cached. */
		if (remote->ag)
			g_free(remote->ag);
		if (remote->page)
			g_free(remote->page);
		remote->ag = remote->page = NULL;
		release_changes(fs, *remote, e);
		g_free(remote);
	}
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
	/* Retry only allocation-phase capacity/profile failures, before a
	 * namespace transaction is committed. Never hide checksum errors,
	 * I/O errors or a failed commit by attempting another AG. All
	 * private staging buffers were discarded above. */
	if (!deleting && !linking && retry_group && !fs->failed &&
	    (e == ENOSPC || e == EOPNOTSUPP)) {
		if (e == EOPNOTSUPP)
			allocation_error = e;
		if (++attempted_groups < fs->agcount) {
			agno = (agno + 1U) % fs->agcount;
			reserved = false;
			splits = 0;
			c = (struct changes){.shrink = true};
			goto retry;
		}
		e = allocation_error;
	}
	if (cross)
		drop_source(fs, &origin, !e, origin_shared);
	if (directory_replacement)
		drop_child(fs, &moving, !e);
	drop_retired_directory(fs, &retired_directory, e);
	if (!e && deleting)
		compact_leaf1_tail(fs, cross ? NODE(replace->a_fdvp) : parent);
	if (!e && deleting && !cross && leaf.node &&
	    (large_dir(parent) || leaf.compact_db)) {
		unsigned last = parent->size / BS - 1;
		if (leaf.compact_db && leaf.compact_db != last)
			compact_page(fs, parent, leaf.compact_db);
		compact_page(fs, parent, last);
	}
	if (!e && deleting && !cross && leaf.node)
		join_directory(fs, parent, name_hash(replace ? replace->a_fcnp : cn));
	sx_xunlock(&fs->inode_lock);
	if (e)
		return e;
	cache_purge_negative(dvp);
	if (victim) {
		if (deleting)
			cache_purge(victim);
		if (retire) {
			vfs_hash_remove(victim);
			NODE(victim)->removed = true;
		}
		return 0;
	}
	return VFS_VGET(dvp->v_mount, ino, LK_EXCLUSIVE, result);
}

static int xw_create(struct vop_create_args *ap)
{
	if (ap->a_vap->va_type != VREG)
		return EOPNOTSUPP;
	if (VOL(ap->a_dvp)->v4)
		return v4_create_name(ap->a_dvp, ap->a_vpp, ap->a_cnp,
		    ap->a_vap, XFT_REG, NULL);
	return change_name(ap->a_dvp, ap->a_vpp, NULL, ap->a_cnp, ap->a_vap,
			   XFT_REG, NULL, false, NULL);
}
static int xw_mkdir(struct vop_mkdir_args *ap)
{
	if (VOL(ap->a_dvp)->v4)
		return v4_create_name(ap->a_dvp, ap->a_vpp, ap->a_cnp,
		    ap->a_vap, XFT_DIR, NULL);
	return change_name(ap->a_dvp, ap->a_vpp, NULL, ap->a_cnp, ap->a_vap,
			   XFT_DIR, NULL, false, NULL);
}
static int xw_remove(struct vop_remove_args *ap)
{
	if (VOL(ap->a_dvp)->v4)
		return v4_remove_name(ap->a_dvp, ap->a_vp, ap->a_cnp);
	return change_name(ap->a_dvp, NULL, ap->a_vp, ap->a_cnp, NULL,
		    namespace_type(ap->a_vp->v_type), NULL, false, NULL);
}
static int xw_rmdir(struct vop_rmdir_args *ap)
{
	if (VOL(ap->a_dvp)->v4)
		return v4_remove_name(ap->a_dvp, ap->a_vp, ap->a_cnp);
	return change_name(ap->a_dvp, NULL, ap->a_vp, ap->a_cnp, NULL, XFT_DIR, NULL, false, NULL);
}

static int xw_symlink(struct vop_symlink_args *ap)
{
	if (VOL(ap->a_dvp)->v4)
		return v4_create_name(ap->a_dvp, ap->a_vpp, ap->a_cnp,
		    ap->a_vap, XFT_SYMLINK, ap->a_target);
	return change_name(ap->a_dvp, ap->a_vpp, NULL, ap->a_cnp, ap->a_vap,
	    XFT_SYMLINK, NULL, false, ap->a_target);
}

static int xw_link(struct vop_link_args *ap)
{
	if (ap->a_tdvp->v_mount != ap->a_vp->v_mount)
		return EXDEV;
	if (VOL(ap->a_tdvp)->v4)
		return v4_hardlink(ap->a_tdvp, ap->a_vp, ap->a_cnp);
	return change_name(ap->a_tdvp, NULL, ap->a_vp, ap->a_cnp, NULL,
	    namespace_type(ap->a_vp->v_type), NULL, true, NULL);
}

#include "sparse.inc"
/* Journal chmod/chown/utimes without rewriting either fork. Drain any
 * buffered data/timestamps first so a later writeback cannot overwrite
 * the explicitly requested modification time. */
static int
xw_set_metadata(struct vnode *vp, const struct vattr *va)
{
	struct volume *fs = VOL(vp);
	struct node *n = NODE(vp);
	if (fs->v4 || !metadata_inode(fs, n->data, n->ino, n->orphan) ||
	    (va->va_mode != (u_short)VNOVAL && (va->va_mode & ~01777U)))
		return EOPNOTSUPP;
	struct timespec now;
	vfs_timestamp(&now);
	const struct timespec *times[] = {
	    &va->va_atime, &va->va_mtime, &now, &va->va_birthtime};
	const unsigned offsets[] = {32, 40, 48, 144};
	uint64_t stamps[nitems(times)];
	for (unsigned i = 0; i < nitems(times); i++) {
		if (times[i]->tv_sec == VNOVAL)
			continue;
		int e = metadata_time(times[i], &stamps[i]);
		if (e)
			return e;
	}
	int e = vp->v_type == VREG ? xw_drain(vp, true) : 0;
	if (e)
		return e;
	uint64_t block;
	if (physical(fs, n->ino >> 3, &block))
		return EIO;
	uint8_t *page = NULL;
	sx_xlock(&fs->inode_lock);
	if (fs->failed || (e = owner_check(fs, block, 1, (uint64_t)-7, 0))) {
		if (fs->failed)
			e = EIO;
		goto out;
	}
	if ((e = read_block(fs, block, &page)))
		goto out;
	uint8_t *ip = page + 512 * (n->ino % 8);
	if (memcmp(ip, n->data, 512) || !valid_crc(ip, 512, 100)) {
		e = EIO;
		goto out;
	}
	if (be64dec(ip + 104) == UINT64_MAX) {
		e = EOVERFLOW;
		goto out;
	}
	if (va->va_mode != (u_short)VNOVAL)
		be16enc(ip + 2, (be16dec(ip + 2) & S_IFMT) | va->va_mode);
	if (va->va_uid != (uid_t)VNOVAL)
		be32enc(ip + 8, va->va_uid);
	if (va->va_gid != (gid_t)VNOVAL)
		be32enc(ip + 12, va->va_gid);
	for (unsigned i = 0; i < nitems(times); i++)
		if (times[i]->tv_sec != VNOVAL)
			be64enc(ip + offsets[i], stamps[i]);
	be64enc(ip + 104, be64dec(ip + 104) + 1);
	e = xw_record_kind(fs, ip, block, true);
	if (!e) {
		seal_block(ip, 512, 100);
		e = g_write_data(fs->cp, block * BS, page, BS);
	}
	if (!e)
		e = g_io_flush(fs->cp);
	if (e) {
		fs->failed = true;
		goto out;
	}
	memcpy(n->data, ip, 512);
	drop_line(publish(fs->cache,
	    &fs->cache->meta[(block ^ (block >> 9)) % META_LINES],
	    block, BS, page));
	page = NULL;
out:
	if (page)
		g_free(page);
	sx_xunlock(&fs->inode_lock);
	return e;
}

static int xw_setattr(struct vop_setattr_args *ap)
{
	struct vattr *va = ap->a_vap;
	struct vnode *vp = ap->a_vp;

	if (vp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;
	if (!ap->a_cred || ap->a_cred->cr_uid != 0)
		return EPERM;
	bool metadata = va->va_mode != (u_short)VNOVAL ||
	    va->va_uid != (uid_t)VNOVAL || va->va_gid != (gid_t)VNOVAL ||
	    va->va_atime.tv_sec != VNOVAL || va->va_mtime.tv_sec != VNOVAL ||
	    va->va_birthtime.tv_sec != VNOVAL;
	if (va->va_flags != VNOVAL)
		return EOPNOTSUPP;
	if (va->va_size == VNOVAL)
		return metadata ? (VOL(vp)->v4 ? v4_set_metadata(vp, va) :
		    xw_set_metadata(vp, va)) : 0;
	/* Truncate and metadata each have their own journal transaction.
	 * Reject combined requests rather than silently dropping fields. */
	if (metadata || (uint64_t)va->va_size > INT64_MAX)
		return EOPNOTSUPP;
	if (!write_slot(vp))
		return EOPNOTSUPP;
	struct node *n = NODE(vp);

	if (VOL(vp)->v4)
		return va->va_size == n->size ? 0 : v4_resize(vp, va->va_size);
	if (be64dec(n->data + 120) & 2)
		return EOPNOTSUPP;
	if (va->va_size == n->size)
		return 0;
	uint64_t inode_block;
	if (!namespace_inode(VOL(vp), n->ino) || physical(VOL(vp), n->ino >> 3, &inode_block) ||
	    (n->data[82] &&
	     !(n->data[83] == EXTENTS && !be32dec(n->data + 76)) &&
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
	/* Each suffix transaction installs a valid intermediate EOF. A
	 * failure after a previous commit can leave a partially truncated
	 * file; report the error and keep the pager consistent with disk. */
	sx_xlock(&fs->inode_lock);
	while (!e && n->size > (uint64_t)va->va_size) {
		uint64_t previous_size = n->size;
		struct changes changes = {.shrink = true, .newsize = va->va_size};
		uint8_t *updated_inode;
		uint64_t unused_target;
		e = fs->failed ? EIO : layout_prepare(fs, n, &changes, 0,
		    &updated_inode, &unused_target);
		if (!e) {
			uint64_t next_size = be64dec(updated_inode + 56);
			if (next_size >= previous_size ||
			    next_size < (uint64_t)va->va_size)
				e = EOPNOTSUPP;
			else {
				e = layout_commit(fs, &changes, updated_inode);
				if (e)
					fs->failed = true;
				else {
					memcpy(n->data, updated_inode, 512);
					n->size = next_size;
					n->count = be64dec(updated_inode + 24);
					fs->freeblocks = be64dec(changes.ag + 144);
				}
			}
		}
		release_changes(fs, changes, e);
	}
	sx_xunlock(&fs->inode_lock);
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
	if (dir->ino < 128 ||
	    (!writable_dir(dir) && !large_dir(dir)) ||
	    !empty_attribute_fork(dir->data) ||
	    be16dec(dir->data + 90) || be64dec(dir->data + 120) != 24 ||
	    be16dec(src->data + 90) || !namespace_inode(fs, src->ino))
		return EOPNOTSUPP;
	unsigned type = namespace_type(ap->a_fvp->v_type);
	if (!type)
		return EOPNOTSUPP;
	uint64_t block;
	if (physical(fs, dir->ino >> 3, &block))
		return EIO;
	struct block_image image = {0};
	struct leaf_image leaf = {0};
	bool external = dir->data[5] != LOCAL;
	uint8_t *page = NULL;
	sx_xlock(&fs->inode_lock);
	compact_leaf1_tail(fs, dir);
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
		if (map_block(fs, dir, DA_ROOT, &leaf.disk) ||
		    !leaf.disk ||
		    owner_check(fs, leaf.disk, 1, dir->ino, DA_ROOT)) {
			e = EOPNOTSUPP;
			goto done;
		}
		if ((e = read_block(fs, leaf.disk, &leaf.page)))
			goto done;
		uint8_t *r = leaf.page;
		if ((be16dec(r + 8) != DA_NODE && be16dec(r + 8) != DA_LEAF1) ||
		    !valid_crc(r, BS, 12) ||
		    be64dec(r + 16) != leaf.disk * 8 ||
		    memcmp(r + 32, fs->uuid, 16) ||
		    be64dec(r + 48) != dir->ino) {
			e = EOPNOTSUPP;
			goto done;
		}
		if (be16dec(r + 8) == DA_LEAF1) {
			g_free(leaf.page);
			memset(&leaf, 0, sizeof(leaf));
			if ((e = leaf1_rename(fs, dir, ip, &image, &leaf,
			    ap->a_fcnp, ap->a_tcnp, src->ino, type)))
				goto done;
		} else if (sparse_node_dir(dir, r)) {
			if ((e = large_edit(fs, dir, &image, &leaf, ap->a_fcnp,
					    ap->a_tcnp, src->ino, type, true)))
				goto done;
		} else if ((e = da_modify(fs, dir, &image, &leaf, ap->a_fcnp,
					  ap->a_tcnp, src->ino, type)))
			goto done;
	} else if (external) {
		if ((e = edit_block(fs, dir, &image, ap->a_fcnp, src->ino,
				    type, true, ap->a_tcnp, 0, 0)))
			goto done;
	} else if ((e = erase_name(ip, ap->a_fcnp, src->ino, type)) ||
		   (e = insert_name(ip, ap->a_tcnp, src->ino, type)))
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
	unsigned regions = 3 + external + 2 * (leaf.used + (leaf.page != NULL));
	le32enc(p + 12, regions);
	p = creation_item(p + 16, tid, ip, block, external ? 0 : be64dec(ip + 56));
	if (external)
		p = log_prefix(p, tid, image.disk * 8, 8,
			       leaf.page ? 0x5800 : 0x5000, image.page, BS);
	if (leaf.page)
		p = log_prefix(p, tid, leaf.disk * 8, 8,
		    leaf.node ? 0x7800 : 0x6800, leaf.page,
		    leaf.node ? roundup2(64 + 8 * be16dec(leaf.page + 56), 128) : BS);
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
	if (!e && leaf.page) {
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
	if (!e)
		compact_leaf1_tail(fs, dir);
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
	if (VOL(ap->a_fdvp)->v4) {
		e = v4_rename_name(ap);
		goto release;
	}
	if (ap->a_fdvp == ap->a_tdvp && !ap->a_tvp)
		e = rename_local(ap);
	else if (ap->a_tvp == ap->a_fvp)
		e = 0;
	else if (!ap->a_tvp && ap->a_fvp->v_type == VDIR &&
		 ap->a_fvp != ap->a_tdvp && ap->a_fvp != ap->a_fdvp)
		e = move_file(ap);
	else if (ap->a_tvp && ap->a_fvp->v_type == VDIR) {
		bool cross = ap->a_fdvp != ap->a_tdvp;
		if (ap->a_tvp->v_type != VDIR) {
			e = ENOTDIR;
			goto release;
		}
		if (ap->a_fdvp->v_mount != ap->a_tdvp->v_mount) {
			e = EXDEV;
			goto release;
		}
		if (ap->a_fvp == ap->a_fdvp || ap->a_fvp == ap->a_tdvp ||
		    ap->a_tvp == ap->a_fdvp || ap->a_tvp == ap->a_tdvp) {
			e = EINVAL;
			goto release;
		}
		if (cross && vn_lock(ap->a_fdvp, LK_EXCLUSIVE | LK_NOWAIT)) {
			e = EBUSY;
			goto release;
		}
		if (vn_lock(ap->a_fvp, LK_EXCLUSIVE | LK_NOWAIT))
			e = EBUSY;
		else {
			e = change_name(ap->a_tdvp, NULL, ap->a_tvp, ap->a_tcnp,
			    NULL, XFT_DIR, ap, false, NULL);
			VOP_UNLOCK(ap->a_fvp);
		}
		if (cross)
			VOP_UNLOCK(ap->a_fdvp);
		if (!e)
			cache_purge(ap->a_fvp);
	} else if (ap->a_tvp && ap->a_tvp->v_type == VDIR)
		e = EISDIR;
	else if (namespace_inode(VOL(ap->a_fvp), NODE(ap->a_fvp)->ino) &&
		 (ap->a_fvp->v_type == VLNK || xw_slot(ap->a_fvp))) {
		if (!ap->a_tvp)
			e = move_file(ap);
		else if (ap->a_tvp->v_type == VREG || ap->a_tvp->v_type == VLNK) {
			bool cross = ap->a_fdvp != ap->a_tdvp;
			if (ap->a_fdvp->v_mount != ap->a_tdvp->v_mount) {
				e = EXDEV;
				goto release;
			}
			if (cross && vn_lock(ap->a_fdvp, LK_EXCLUSIVE | LK_NOWAIT)) {
				e = EBUSY;
				goto release;
			}
			e = change_name(ap->a_tdvp, NULL, ap->a_tvp, ap->a_tcnp,
					NULL, namespace_type(ap->a_tvp->v_type), ap, false, NULL);
			if (cross)
				VOP_UNLOCK(ap->a_fdvp);
			if (!e)
				cache_purge(ap->a_fvp);
		}
	}
release:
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
