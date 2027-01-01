/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * XFS iunlink chains, one bucket per low six bits of the AG-relative
 * inode. An allocated inode with nlink == 0 stays on this persistent list
 * across a crash; Linux can recover it. In-memory tracking is solely for
 * updating the cached predecessor and finding our live chain entries.
 * All helpers that stage or publish updates require inode_lock.
 */
#define XFS_AGI_UNLINKED 40U
#define XFS_UNLINKED_BUCKETS 64U
#define XFS_NULL_AGINO UINT32_MAX

static int
orphan_address(struct volume *fs, uint64_t number, unsigned *allocation_group,
    uint32_t *relative_inode)
{
	unsigned shift = fs->aglog + fs->inoplog;
	uint64_t group = number >> shift;
	uint64_t relative = number - (group << shift);
	if (group >= fs->agcount || !relative || relative >= XFS_NULL_AGINO ||
	    relative >> fs->inoplog >=
	    MIN((uint64_t)fs->agsize, fs->blocks - group * fs->agsize))
		return EIO;
	*allocation_group = group;
	*relative_inode = relative;
	return 0;
}

static struct node *
orphan_lookup(struct volume *fs, unsigned allocation_group, uint32_t relative)
{
	uint64_t inode = ((uint64_t)allocation_group <<
	    (fs->aglog + fs->inoplog)) | relative;
	for (struct node *node = fs->orphans; node; node = node->orphan_next)
		if (node->ino == inode)
			return node;
	return NULL;
}

static void
orphan_track(struct volume *fs, struct node *node)
{
	KASSERT(!node->orphan && !be32dec(node->data + 16),
	    ("xfs: tracking invalid orphan"));
	node->orphan = true;
	node->orphan_next = fs->orphans;
	fs->orphans = node;
}

static void
orphan_untrack(struct volume *fs, struct node *node)
{
	struct node **link = &fs->orphans;
	while (*link && *link != node)
		link = &(*link)->orphan_next;
	KASSERT(*link == node, ("xfs: orphan missing from live list"));
	if (*link)
		*link = node->orphan_next;
	node->orphan_next = NULL;
	node->orphan = false;
}

/* Replay of pre-existing orphan chains is not yet supported. Refuse
 * RW rather than overwriting a journal Linux needs to finish cleanup. */
static int
orphan_mount_check(struct volume *fs)
{
	for (unsigned ag = 0; ag < fs->agcount; ag++) {
		uint64_t base = (uint64_t)ag * fs->agsize;
		uint8_t *header;
		int error = read_block(fs, base, &header);
		if (error)
			return error;
		const uint8_t *agi = header + 2 * 512;
		bool valid = be32dec(agi) == 0x58414749 && be32dec(agi + 4) == 1 &&
		    be32dec(agi + 8) == ag &&
		    be32dec(agi + 12) == MIN((uint64_t)fs->agsize, fs->blocks - base) &&
		    (fs->v4 || (valid_crc(agi, 512, 312) &&
		    !memcmp(agi + 296, fs->uuid, 16)));
		bool orphan = false;
		for (unsigned bucket = 0; bucket < XFS_UNLINKED_BUCKETS; bucket++)
			orphan |= be32dec(agi + XFS_AGI_UNLINKED + 4 * bucket) != XFS_NULL_AGINO;
		g_free(header);
		if (!valid)
			return EIO;
		if (orphan) {
			printf("xfs: AG %u contains unlinked inodes; recover using Linux\n", ag);
			return EBUSY;
		}
	}
	return 0;
}

/* Stage only the chain linkage. The caller changes link count and
 * stamps the inode in the same journal transaction. */
static int
orphan_insert_link(struct volume *fs, struct node *node, uint8_t *inode,
    uint8_t *agi)
{
	unsigned ag;
	uint32_t relative;
	int error = orphan_address(fs, node->ino, &ag, &relative);
	if (error || be32dec(agi + 8) != ag)
		return EIO;
	if (node->orphan || be32dec(inode + 16) != 1 ||
	    be32dec(inode + 96) != XFS_NULL_AGINO)
		return EIO;
	unsigned bucket = relative % XFS_UNLINKED_BUCKETS;
	uint8_t *head = agi + XFS_AGI_UNLINKED + 4 * bucket;
	uint32_t previous = be32dec(head);
	if (previous != XFS_NULL_AGINO) {
		struct node *old = orphan_lookup(fs, ag, previous);
		if (previous % XFS_UNLINKED_BUCKETS != bucket || !old ||
		    old == node || be32dec(old->data + 16))
			return EIO;
	}
	be32enc(inode + 96, previous);
	be32enc(head, relative);
	return 0;
}

/* Insert at the head, preserving an existing chain. Commit this AGI
 * and zero link count together with the namespace removal. */
static int
v4_orphan_insert(struct v4_tx *tx, struct node *node, uint8_t *inode)
{
	struct volume *fs = tx->fs;
	unsigned ag;
	uint32_t relative;
	uint8_t *agi;
	int error = orphan_address(fs, node->ino, &ag, &relative);
	if (error || (error = v4_header(tx, ag, true, &agi)))
		return error;
	error = orphan_insert_link(fs, node, inode, agi);
	if (error)
		return error;
	be32enc(inode + 16, 0);
	return v4_change_ctime(inode);
}

/* Find the actual predecessor by walking the chain from the AGI
 * head. Every member must be a live tracked orphan in the same AG.
 * A bounded traversal rejects cycles even on malformed media. */
static int
orphan_detach_link(struct volume *fs, struct node *node, const uint8_t *inode,
    uint8_t *agi, struct node **predecessor)
{
	unsigned ag;
	uint32_t relative;
	int error = orphan_address(fs, node->ino, &ag, &relative);
	if (error || be32dec(agi + 8) != ag)
		return EIO;
	unsigned bucket = relative % XFS_UNLINKED_BUCKETS;
	uint8_t *head = agi + XFS_AGI_UNLINKED + 4 * bucket;
	struct node *previous = NULL;
	uint32_t cursor = be32dec(head);
	unsigned live = 0;
	for (struct node *member = fs->orphans; member; member = member->orphan_next)
		live++;
	while (cursor != relative) {
		if (!live-- || cursor == XFS_NULL_AGINO ||
		    cursor % XFS_UNLINKED_BUCKETS != bucket)
			return EIO;
		previous = orphan_lookup(fs, ag, cursor);
		if (!previous || be32dec(previous->data + 16))
			return EIO;
		cursor = be32dec(previous->data + 96);
	}
	uint32_t next = be32dec(inode + 96);
	/* Validate the tail too; do not splice into a cyclic chain. */
	cursor = next;
	while (cursor != XFS_NULL_AGINO) {
		if (!live-- || cursor == relative ||
		    cursor % XFS_UNLINKED_BUCKETS != bucket)
			return EIO;
		struct node *member = orphan_lookup(fs, ag, cursor);
		if (!member || be32dec(member->data + 16))
			return EIO;
		cursor = be32dec(member->data + 96);
	}
	if (!previous)
		be32enc(head, next);
	*predecessor = previous;
	return 0;
}

/* Update the predecessor in the same transaction. The new pointer is
 * copied to its cached inode only after commit. */
static int
v4_orphan_detach(struct v4_tx *tx, struct node *node, uint8_t *inode,
    struct node **predecessor, uint8_t **predecessor_inode)
{
	struct volume *fs = tx->fs;
	unsigned ag;
	uint32_t relative;
	uint8_t *agi;
	int error = orphan_address(fs, node->ino, &ag, &relative);
	if (error || (error = v4_header(tx, ag, true, &agi)))
		return error;
	error = orphan_detach_link(fs, node, inode, agi, predecessor);
	if (!error && *predecessor) {
		error = v4_inode(tx, (*predecessor)->ino, *predecessor, predecessor_inode);
		if (!error)
			be32enc(*predecessor_inode + 96, be32dec(inode + 96));
	}
	return error;
}

static void
v4_clear_retired_inode(struct volume *fs, uint8_t *inode)
{
	uint32_t generation = be32dec(inode + 92);
	memset(inode, 0, fs->isize);
	be16enc(inode, 0x494e);
	inode[4] = 2;
	inode[5] = inode[83] = EXTENTS;
	be32enc(inode + 92, generation + 1);
	be32enc(inode + 96, XFS_NULL_AGINO);
}

/* All file references (including VM) are gone. Use the existing
 * bounded right-edge truncation first, so even a deep tree can be
 * released across multiple transactions while the inode remains on disk
 * and on the AGI list. The final transaction removes the list entry and
 * returns its inode slot. A failure leaves a persistent orphan. */
static int
v4_orphan_retire(struct vnode *vp)
{
	struct volume *fs = VOL(vp);
	struct node *node = NODE(vp);
	if (vp->v_type != VREG || !node->orphan || be32dec(node->data + 16))
		return EIO;
	int error = v4_resize(vp, 0);
	if (error)
		return error;

	struct v4_tx transaction = {.fs = fs};
	uint8_t *inode = NULL, *predecessor_inode = NULL;
	struct node *predecessor = NULL;
	sx_xlock(&fs->inode_lock);
	error = fs->failed ? EIO : v4_inode(&transaction, node->ino, node, &inode);
	if (!error && (be32dec(inode + 16) || be64dec(inode + 64) ||
	    be64dec(inode + 56) || be32dec(inode + 76) || inode[5] != EXTENTS))
		error = EIO;
	if (!error)
		error = v4_orphan_detach(&transaction, node, inode, &predecessor,
		    &predecessor_inode);
	if (!error)
		error = v4_release_inode(&transaction, node->ino);
	if (!error) {
		v4_clear_retired_inode(fs, inode);
		error = v4_commit(&transaction);
	}
	if (!error) {
		if (predecessor)
			memcpy(predecessor->data + 96, predecessor_inode + 96, 4);
		v4_refresh_inode(fs, node, inode);
		orphan_untrack(fs, node);
		vfs_hash_remove(vp);
		node->removed = true;
	}
	v4_discard(&transaction);
	sx_xunlock(&fs->inode_lock);
	return error;
}
