/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V5 shortform directories have one inode-number width for the entire
 * data fork. i8count counts actual inode numbers above UINT32_MAX
 * (including ".."), not the total number of eight-byte fields.
 * Repack the fork whenever this count changes between zero and nonzero.
 * All modifications stay in the caller's private transaction buffer.
 */
/* XFS on-disk ftype values, not FreeBSD vnode type numbers. */

static unsigned
namespace_type(unsigned type)
{
	switch (type) {
	case VREG: return XFT_REG;
	case VDIR: return XFT_DIR;
	case VLNK: return XFT_SYMLINK;
	default: return 0;
	}
}

static bool
empty_attribute_fork(const uint8_t *inode)
{
	return !inode[82] || (inode[83] == EXTENTS &&
	    !be32dec(inode + 76) && root_space(inode) <= 512 - CORE);
}

static uint64_t
shortform_get_inode(const uint8_t *field, unsigned width)
{
	return width == 8 ? be64dec(field) : be32dec(field);
}

static void
shortform_put_inode(uint8_t *field, unsigned width, uint64_t inode_number)
{
	if (width == 8)
		be64enc(field, inode_number);
	else
		be32enc(field, inode_number);
}

/* Check the whole directory before interpreting any entry. */
static int
shortform_validate(const uint8_t *inode, unsigned *last_offset)
{
	const uint8_t *fork = inode + CORE;
	uint64_t size = be64dec(inode + 56);
	unsigned width = fork[1] ? 8 : 4;
	if (inode[5] != LOCAL || !empty_attribute_fork(inode) ||
	    size < 2 + width || size > root_space(inode))
		return EOPNOTSUPP;
	uint64_t parent = shortform_get_inode(fork + 2, width);
	if (!parent)
		return EIO;
	unsigned large_count = parent > UINT32_MAX;
	unsigned position = 2 + width, offset = 96;
	for (unsigned index = 0; index < fork[0]; index++) {
		if (position + 4 + width > size)
			return EIO;
		const uint8_t *entry = fork + position;
		unsigned name_length = entry[0], entry_size = 4 + name_length + width;
		unsigned stored_offset = be16dec(entry + 1);
		if (!name_length || entry_size > size - position ||
		    stored_offset < offset || stored_offset % 8 ||
		    !entry[3 + name_length] || entry[3 + name_length] > 8)
			return EIO;
		uint64_t number = shortform_get_inode(entry + 4 + name_length, width);
		if (!number)
			return EIO;
		large_count += number > UINT32_MAX;
		offset = stored_offset + roundup2(12 + name_length, 8);
		if (offset > BS)
			return EIO;
		position += entry_size;
	}
	if (position != size || large_count != fork[1])
		return EIO;
	*last_offset = offset;
	return 0;
}

static int
shortform_parent(const uint8_t *inode, uint64_t *parent)
{
	unsigned ignored_offset;
	int error = shortform_validate(inode, &ignored_offset);
	if (!error)
		*parent = shortform_get_inode(inode + CORE + 2,
		    inode[CORE + 1] ? 8 : 4);
	return error;
}

/* Insert, erase, or replace "..". Preserve all existing virtual
 * offsets and the attribute fork. No in-place width conversion. */
static int
shortform_edit(uint8_t *inode, struct componentname *name,
    uint64_t inode_number, unsigned type, bool deleting,
    bool change_parent)
{
	uint8_t rebuilt[512 - CORE] = {0};
	uint8_t *fork = inode + CORE;
	unsigned last_offset;
	int error = shortform_validate(inode, &last_offset);
	if (error)
		return error;
	unsigned old_width = fork[1] ? 8 : 4, old_count = fork[0];
	unsigned capacity = root_space(inode), old_size = be64dec(inode + 56);
	uint64_t old_parent = shortform_get_inode(fork + 2, old_width);
	uint64_t parent = change_parent ? inode_number : old_parent;
	unsigned large_count = fork[1], skip_offset = 0;
	if (!inode_number || (!change_parent && (!name->cn_namelen ||
	    name->cn_namelen > 255)))
		return EINVAL;
	if (change_parent) {
		large_count -= old_parent > UINT32_MAX;
		large_count += parent > UINT32_MAX;
	} else {
		for (unsigned position = 2 + old_width; position < old_size;) {
			const uint8_t *entry = fork + position;
			unsigned length = entry[0];
			if (length == name->cn_namelen &&
			    !memcmp(entry + 3, name->cn_nameptr, length)) {
				if (!deleting)
					return EEXIST;
				if (skip_offset || entry[3 + length] !=
				    (type) ||
				    shortform_get_inode(entry + 4 + length, old_width) !=
				    inode_number)
					return EIO;
				skip_offset = position;
			}
			position += 4 + length + old_width;
		}
		if (deleting) {
			if (!skip_offset)
				return ENOENT;
			large_count -= inode_number > UINT32_MAX;
		} else {
			if (old_count == 255)
				return ENOSPC;
			large_count += inode_number > UINT32_MAX;
		}
	}
	unsigned new_count = old_count + (change_parent ? 0 : deleting ? -1 : 1);
	unsigned width = large_count ? 8 : 4;
	unsigned new_size;
	/* The inode fields include the implicit parent; each entry has
	 * three header bytes, a name, a file type and its inode number. */
	new_size = old_size - old_width * (1 + old_count) +
	    width * (1 + new_count);
	if (!change_parent)
		new_size = deleting ? new_size - (4 + name->cn_namelen) :
		    new_size + 4 + name->cn_namelen;
	if (large_count > 255 || new_size > capacity || new_size > sizeof(rebuilt))
		return ENOSPC;
	if (!change_parent && !deleting &&
	    last_offset + roundup2(12 + name->cn_namelen, 8) +
	    8 * (new_count + 2) + 8 > BS)
		return ENOSPC;
	rebuilt[0] = new_count;
	rebuilt[1] = large_count;
	shortform_put_inode(rebuilt + 2, width, parent);
	unsigned destination = 2 + width;
	for (unsigned position = 2 + old_width; position < old_size;) {
		const uint8_t *entry = fork + position;
		unsigned prefix = 4 + entry[0];
		if (position != skip_offset) {
			memcpy(rebuilt + destination, entry, prefix);
			destination += prefix;
			shortform_put_inode(rebuilt + destination, width,
			    shortform_get_inode(entry + prefix, old_width));
			destination += width;
		}
		position += prefix + old_width;
	}
	if (!change_parent && !deleting) {
		unsigned length = name->cn_namelen;
		rebuilt[destination] = length;
		be16enc(rebuilt + destination + 1, last_offset);
		memcpy(rebuilt + destination + 3, name->cn_nameptr, length);
		rebuilt[destination + 3 + length] = type;
		destination += 4 + length;
		shortform_put_inode(rebuilt + destination, width, inode_number);
		destination += width;
	}
	if (destination != new_size)
		return EIO;
	memset(fork, 0, capacity);
	memcpy(fork, rebuilt, destination);
	be64enc(inode + 56, destination);
	return 0;
}

static int
insert_name(uint8_t *inode, struct componentname *name,
    uint64_t inode_number, unsigned type)
{
	return shortform_edit(inode, name, inode_number, type, false, false);
}

static int
erase_name(uint8_t *inode, struct componentname *name,
    uint64_t inode_number, unsigned type)
{
	return shortform_edit(inode, name, inode_number, type, true, false);
}
