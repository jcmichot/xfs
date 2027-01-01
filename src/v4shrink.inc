/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Reverse the small-directory promotions after an unlink has committed.
 * The namespace operation never depends on opportunistic compaction.
 * All data addresses survive the Leaf1-to-block conversion; the
 * shortform conversion preserves the offsets encoded in the data page.
 * The inode, space trees and any surviving directory buffer share one
 * private transaction. Retired buffers are never written back.
 */

static int
v4_small_index_matches(struct volume *fs, uint8_t *data,
    unsigned data_end, const uint8_t *index, unsigned count, unsigned stale,
    uint8_t *live_index, unsigned *tail, unsigned *live)
{
    if (count > V4_LEAF || stale > count)
        return EIO;
    int error = v4_scan_dir(fs, data, data_end, tail, live, live_index);
    if (error || *live != count - stale || *live < 2)
        return EIO;
    uint8_t *existing = g_malloc(BS, M_WAITOK);
    unsigned copied = 0;
    for (unsigned slot = 0; slot < count; slot++) {
        const uint8_t *entry = index + 8 * slot;
        if (slot && be32dec(entry) < be32dec(entry - 8)) {
            error = EIO;
            goto out;
        }
        if (be32dec(entry + 4))
            memcpy(existing + 8 * copied++, entry, 8);
    }
    if (copied != *live) {
        error = EIO;
        goto out;
    }
    /* Equal hashes need not have the same ordering on disk. */
    qsort(existing, copied, 8, v4_hashcmp);
    qsort(live_index, *live, 8, v4_hashcmp);
    if (memcmp(existing, live_index, 8 * copied))
        error = EIO;
out:
    g_free(existing);
    return error;
}

/* Return zero bytes if the existing names and offsets do not fit the
 * current data fork. The parent participates in the large-inode count;
 * dot and dotdot are implicit in the shortform representation. */
static unsigned
v4_pack_small_shortform(struct volume *fs, struct node *directory,
    const uint8_t *data, unsigned end, unsigned entries, uint8_t *output)
{
    uint64_t parent;
    if (entries < 2 || entries - 2 > UINT8_MAX ||
        v4_dot_entries(fs, data, directory->ino, &parent))
        return 0;
    unsigned large_count = parent > UINT32_MAX;
    unsigned bytes = 2, names = 0;
    for (unsigned offset = 48; offset < end;) {
        const uint8_t *record = data + offset;
        if (be16dec(record) == 0xffff) {
            offset += be16dec(record + 2);
            continue;
        }
        unsigned length = record[8];
        if ((length == 1 && record[9] == '.') ||
            (length == 2 && record[9] == '.' && record[10] == '.'))
            return 0;
        large_count += be64dec(record) > UINT32_MAX;
        bytes += 3 + length + fs->ftype;
        names++;
        offset += v4_entry_size(fs, length);
    }
    unsigned width = large_count ? 8 : 4;
    if (names != entries - 2 || large_count > UINT8_MAX ||
        bytes + (names + 1) * width > directory->forklen)
        return 0;
    output[0] = names;
    output[1] = large_count;
    if (width == 8)
        be64enc(output + 2, parent);
    else
        be32enc(output + 2, parent);
    unsigned position = 2 + width;
    for (unsigned offset = 48; offset < end;) {
        const uint8_t *record = data + offset;
        if (be16dec(record) == 0xffff) {
            offset += be16dec(record + 2);
            continue;
        }
        unsigned length = record[8];
        output[position] = length;
        be16enc(output + position + 1, offset);
        memcpy(output + position + 3, record + 9, length + fs->ftype);
        position += 3 + length + fs->ftype;
        if (width == 8)
            be64enc(output + position, be64dec(record));
        else
            be32enc(output + position, be64dec(record));
        position += width;
        offset += v4_entry_size(fs, length);
    }
    return position;
}

static void
v4_shrink_small_directory(struct volume *fs, struct node *directory)
{
    if (fs->failed || directory->data[5] != EXTENTS ||
        directory->size != BS || directory->count < 1 ||
        directory->count > 2 || directory->count != be64dec(directory->data + 64))
        return;
    struct v4_extent extents[2];
    struct v4_tree tree = {0};
    if (v4_decode(fs, directory, &tree, extents) || tree.count ||
        extents[0].off || extents[0].len != 1 || extents[0].unwritten)
        return;
    bool separate_index = directory->count == 2;
    if (separate_index && (extents[1].off != DA_ROOT ||
        extents[1].len != 1 || extents[1].unwritten ||
        extents[0].disk == extents[1].disk))
        return;

    struct v4_tx transaction = {.fs = fs};
    uint8_t *inode, *data, *leaf = NULL;
    uint8_t *index = g_malloc(BS, M_WAITOK);
    uint8_t *shortform = g_malloc(directory->forklen, M_WAITOK | M_ZERO);
    unsigned tail, live, old_end, count, stale;
    const uint8_t *old_index;
    int error = v4_inode(&transaction, directory->ino, directory, &inode);
    if (error || v4_get(&transaction, extents[0].disk * 8,
        separate_index ? 0x5800 : 0x5000, &data))
        goto out;
    if (separate_index) {
        if (be32dec(data) != V4_DATA ||
            v4_get(&transaction, extents[1].disk * 8, 0x6800, &leaf) ||
            be16dec(leaf + 8) != V4_LEAF1 || be64dec(leaf) ||
            be32dec(leaf + BS - 4) != 1 || be16dec(leaf + BS - 6) !=
            be16dec(data + 6))
            goto out;
        count = be16dec(leaf + 12);
        stale = be16dec(leaf + 14);
        if (16 + 8 * count > BS - 6)
            goto out;
        old_end = BS;
        old_index = leaf + 16;
    } else {
        if (be32dec(data) != V4_BLOCK)
            goto out;
        count = be32dec(data + BS - 8);
        stale = be32dec(data + BS - 4);
        if (count > (BS - 24) / 8)
            goto out;
        old_end = BS - 8 - 8 * count;
        old_index = data + old_end;
    }
    if (v4_small_index_matches(fs, data, old_end, old_index, count, stale,
        index, &tail, &live))
        goto out;
    uint64_t parent;
    if (v4_dot_entries(fs, data, directory->ino, &parent))
        goto out;
    unsigned new_end = BS - 8 - 8 * live;
    if (tail > new_end)
        goto out;
    unsigned local_size = v4_pack_small_shortform(fs, directory, data,
        old_end, live, shortform);
    if (!local_size && !separate_index)
        goto out;
    if (local_size) {
        /* Return the data mapping too: no external record survives. */
        uint64_t disk = extents[0].disk;
        if (v4_forget_page(&transaction, disk,
            separate_index ? 0x5800 : 0x5000, true) ||
            v4_space(&transaction, disk / fs->agsize, 1, &disk, true))
            goto out;
        memset(inode + V4_CORE, 0, directory->forklen);
        memcpy(inode + V4_CORE, shortform, local_size);
        inode[5] = LOCAL;
        be32enc(inode + 76, 0);
        be64enc(inode + 64, 0);
        be64enc(inode + 56, local_size);
    } else {
        /* Embed the compacted live index and trailer in the free tail. */
        unsigned scratch;
        v4_unused(data, tail, new_end - tail);
        if (v4_scan_dir(fs, data, new_end, &tail, &scratch, NULL) ||
            scratch != live || v4_da_retype(&transaction, data, 0x5000))
            goto out;
        be32enc(data, V4_BLOCK);
        memcpy(data + new_end, index, 8 * live);
        be32enc(data + BS - 8, live);
        be32enc(data + BS - 4, 0);
        memset(inode + V4_CORE, 0, directory->forklen);
        if (v4_pack(fs, inode + V4_CORE, &extents[0]))
            goto out;
        be32enc(inode + 76, 1);
        be64enc(inode + 64, 1);
    }
    if (separate_index) {
        uint64_t disk = extents[1].disk;
        if (v4_forget_page(&transaction, disk, 0x6800, true) ||
            v4_space(&transaction, disk / fs->agsize, 1, &disk, true))
            goto out;
    }
    if (!v4_commit(&transaction))
        v4_refresh_inode(fs, directory, inode);
out:
    v4_discard(&transaction);
    g_free(index);
    g_free(shortform);
}
