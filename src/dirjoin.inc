/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V5 DA hash-tree compaction. The namespace deletion is already
 * committed. Stage a bounded set of checked pages keyed by their
 * logical addresses, so paths through a common ancestor share one
 * private copy. The allocator and BMAP changes are committed with
 * every changed DA page; a failed optional preparation publishes
 * nothing and does not undo a successful namespace operation.
 */
#define DA_JOIN_LEVELS 9
#define DA_JOIN_PAGES (3 * DA_JOIN_LEVELS)
#define DA_JOIN_LIMIT (MAX_CHILD * 3 / 4)

struct da_join_page {
    struct da_buffer buffer;
    unsigned logical;
    bool dirty, retired;
};
struct da_join_set {
    struct da_join_page page[DA_JOIN_PAGES];
    unsigned count;
};
struct da_join_path {
    struct da_join_page *page[DA_JOIN_LEVELS];
    unsigned slot[DA_JOIN_LEVELS];
};

static uint32_t
join_high(const uint8_t *page)
{
    return be32dec(page + 56 + 8 * be16dec(page + 56));
}

static int
join_live(const uint8_t *page, unsigned level, unsigned *live)
{
    unsigned count = be16dec(page + 56);
    if (!count || count > MAX_CHILD)
        return EIO;
    *live = count;
    for (unsigned slot = 0; slot < count; slot++) {
        const uint8_t *entry = page + 64 + 8 * slot;
        if (slot && be32dec(entry) < be32dec(entry - 8))
            return EIO;
        if (!be32dec(entry + 4)) {
            if (level)
                return EIO;
            (*live)--;
        }
    }
    return level ? (be16dec(page + 58) == level ? 0 : EIO) :
        (count - *live == be16dec(page + 58) ? 0 : EIO);
}

static int
join_load(struct volume *fs, struct node *directory, struct da_join_set *set,
    unsigned logical, unsigned level, struct da_join_page **out)
{
    if (logical < DA_ROOT || logical >= FREE_DB || level >= DA_JOIN_LEVELS)
        return EIO;
    unsigned type = level ? 0x7800 : 0x7000;
    for (unsigned slot = 0; slot < set->count; slot++) {
        struct da_join_page *entry = &set->page[slot];
        if (entry->logical == logical) {
            if (entry->buffer.type != type || entry->retired)
                return EIO;
            *out = entry;
            return 0;
        }
    }
    if (set->count == nitems(set->page))
        return EOPNOTSUPP;
    struct da_join_page *entry = &set->page[set->count];
    struct da_buffer *buffer = &entry->buffer;
    int error = large_page(fs, directory, logical, &buffer->disk, &buffer->p);
    if (error)
        return error;
    set->count++;
    entry->logical = logical;
    buffer->type = type;
    buffer->bytes = BS;
    uint8_t *page = buffer->p;
    unsigned live;
    if (!valid_crc(page, BS, 12) || be64dec(page + 16) != buffer->disk * 8 ||
        memcmp(page + 32, fs->uuid, 16) ||
        be64dec(page + 48) != directory->ino ||
        be16dec(page + 8) != (level ? DA_NODE : DA_LEAFN) ||
        (logical == DA_ROOT && be64dec(page)) ||
        join_live(page, level, &live))
        return EIO;
    *out = entry;
    return 0;
}

static int
join_child(struct volume *fs, struct node *directory, struct da_join_set *set,
    struct da_join_path *path, unsigned level, unsigned slot)
{
    uint8_t *parent = path->page[level]->buffer.p;
    unsigned count = be16dec(parent + 56);
    if (!level || slot >= count)
        return EIO;
    unsigned logical = be32dec(parent + 68 + 8 * slot);
    if (logical <= DA_ROOT)
        return EIO;
    int error = join_load(fs, directory, set, logical, level - 1,
        &path->page[level - 1]);
    if (error)
        return error;
    if (join_high(path->page[level - 1]->buffer.p) !=
        be32dec(parent + 64 + 8 * slot))
        return EIO;
    path->slot[level] = slot;
    return 0;
}

/* Ascend through a verified parent path, then descend the opposite
 * edge of the adjacent subtree. A sibling link alone is not proof
 * that the page belongs to this tree. */
static int
join_peer(struct volume *fs, struct node *directory, struct da_join_set *set,
    const struct da_join_path *path, unsigned level, unsigned top, bool right,
    struct da_join_path *peer, bool *found)
{
    *peer = *path;
    *found = false;
    const struct da_join_page *current = path->page[level];
    unsigned linked = be32dec(current->buffer.p + (right ? 0 : 4));
    for (unsigned ancestor = level + 1; ancestor <= top; ancestor++) {
        const uint8_t *parent = path->page[ancestor]->buffer.p;
        unsigned count = be16dec(parent + 56), slot = path->slot[ancestor];
        if (slot >= count || be32dec(parent + 68 + slot * 8) !=
            path->page[ancestor - 1]->logical)
            return EIO;
        if (right ? slot + 1 >= count : !slot)
            continue;
        unsigned selected = right ? slot + 1 : slot - 1;
        for (unsigned depth = ancestor; depth > level; depth--) {
            int error = join_child(fs, directory, set, peer, depth, selected);
            if (error)
                return error;
            if (depth - 1 > level)
                selected = right ? 0 :
                    be16dec(peer->page[depth - 1]->buffer.p + 56) - 1;
        }
        struct da_join_page *neighbor = peer->page[level];
        if (!linked || neighbor->logical != linked || neighbor == current ||
            be32dec(neighbor->buffer.p + (right ? 4 : 0)) != current->logical)
            return EIO;
        *found = true;
        return 0;
    }
    return linked ? EIO : 0;
}

static int
join_sync_high(struct da_join_path *path, unsigned level, unsigned top)
{
    for (; level < top; level++) {
        struct da_join_page *child = path->page[level];
        struct da_join_page *parent = path->page[level + 1];
        unsigned count = be16dec(parent->buffer.p + 56);
        unsigned slot = path->slot[level + 1];
        uint8_t *entry = parent->buffer.p + 64 + 8 * slot;
        if (!be16dec(child->buffer.p + 56) || slot >= count ||
            be32dec(entry + 4) != child->logical)
            return EIO;
        uint32_t high = join_high(child->buffer.p);
        if (be32dec(entry) != high) {
            be32enc(entry, high);
            parent->dirty = true;
        }
        if (slot + 1 != count)
            break;
    }
    return 0;
}

static unsigned
join_copy_live(uint8_t *entries, const uint8_t *page, unsigned level)
{
    unsigned copied = 0;
    for (unsigned slot = 0; slot < be16dec(page + 56); slot++) {
        const uint8_t *entry = page + 64 + 8 * slot;
        if (level || be32dec(entry + 4))
            memcpy(entries + 8 * copied++, entry, 8);
    }
    return copied;
}

/* A removed page must be punched in the same allocator transaction.
 * The current allocator still requires both returned mappings, if
 * present, to fit its supported single-AG mutation path. */
static bool
join_commit(struct volume *fs, struct node *directory, struct da_join_set *set,
    unsigned removed, unsigned second, bool dense_leaf1)
{
    unsigned dirty = 0;
    for (unsigned slot = 0; slot < set->count; slot++)
        dirty += set->page[slot].dirty && !set->page[slot].retired;
    if (!dirty || dirty > DA_RESERVE_CAP)
        return false;
    struct da_reservation *reservation =
        g_malloc(sizeof(*reservation), M_WAITOK | M_ZERO);
    reservation->change = (struct changes){
        .reserve = reservation->page, .shrink = true, .punch = true,
        .logical = removed, .second = second, .newsize = BS};
    uint8_t *inode = NULL;
    uint64_t unused;
    int error = layout_prepare(fs, directory, &reservation->change, 0,
        &inode, &unused);
    if (!error && dense_leaf1 &&
        (inode[5] != EXTENTS ||
        be64dec(inode + 64) != directory->size / BS + 1))
        error = EOPNOTSUPP;
    if (!error)
        for (unsigned slot = 0; slot < set->count; slot++) {
            struct da_join_page *entry = &set->page[slot];
            if (entry->dirty && !entry->retired)
                reserve_copy(reservation, &entry->buffer);
        }
    return reserve_finish(fs, directory, reservation, inode, error) == 0;
}

/* Merge adjacent pages, including pages in different parent nodes.
 * A one-entry nonroot parent is left in place until its own level
 * can merge; no transaction ever leaves an empty internal node. */
static bool
join_level(struct volume *fs, struct node *directory, struct da_join_set *set,
    struct da_join_path *path, unsigned level, unsigned top)
{
    struct da_join_page *current = path->page[level];
    unsigned live;
    if (join_live(current->buffer.p, level, &live) || live > MAX_CHILD / 2)
        return false;
    struct da_join_page *parent = path->page[level + 1];
    unsigned count = be16dec(parent->buffer.p + 56);
    if (count < 2)
        return false;
    struct da_join_path left, right;
    bool have_left, have_right;
    if (join_peer(fs, directory, set, path, level, top, false, &left, &have_left) ||
        join_peer(fs, directory, set, path, level, top, true, &right, &have_right))
        return false;
    unsigned left_live = 0, right_live = 0;
    if ((have_left && join_live(left.page[level]->buffer.p, level, &left_live)) ||
        (have_right && join_live(right.page[level]->buffer.p, level, &right_live)))
        return false;
    unsigned limit = live ? DA_JOIN_LIMIT : MAX_CHILD;
    bool use_left = have_left && left_live + live <= limit;
    bool use_right = have_right && right_live + live <= limit;
    if (!use_left && !use_right)
        return false;
    if (use_left && use_right && right_live < left_live)
        use_left = false;

    struct da_join_path *keep = use_left ? &left : &right;
    struct da_join_page *survivor = keep->page[level];
    uint8_t *source = current->buffer.p, *target = survivor->buffer.p;
    const uint8_t *first = use_left ? target : source;
    const uint8_t *last = use_left ? source : target;
    if (join_high(first) > be32dec(last + 64))
        return false;
    uint8_t *entries = g_malloc(MAX_CHILD * 8, M_WAITOK);
    unsigned copied = join_copy_live(entries, first, level);
    copied += join_copy_live(entries + copied * 8, last, level);
    if (copied != live + (use_left ? left_live : right_live)) {
        g_free(entries);
        return false;
    }
    if (copied) {
        memset(target + 64, 0, BS - 64);
        memcpy(target + 64, entries, copied * 8);
        half_page(target, level, copied);
    }
    g_free(entries);
    survivor->dirty = true;
    if (use_left) {
        be32enc(target, be32dec(source));
        if (have_right) {
            be32enc(right.page[level]->buffer.p + 4, survivor->logical);
            right.page[level]->dirty = true;
        }
    } else {
        be32enc(target + 4, be32dec(source + 4));
        if (have_left) {
            be32enc(left.page[level]->buffer.p, survivor->logical);
            left.page[level]->dirty = true;
        }
    }
    if (join_sync_high(keep, level, top))
        return false;
    unsigned slot = path->slot[level + 1];
    uint8_t *entry = parent->buffer.p + 64 + 8 * slot;
    if (slot >= count || be32dec(entry + 4) != current->logical)
        return false;
    memmove(entry, entry + 8, 8 * (count - slot - 1));
    memset(parent->buffer.p + 64 + 8 * (count - 1), 0, 8);
    be16enc(parent->buffer.p + 56, count - 1);
    parent->dirty = true;
    current->retired = true;
    if (join_sync_high(path, level + 1, top))
        return false;
    return join_commit(fs, directory, set, current->logical, 0, false);
}

/* Retain the fixed DA root. Internal children can be promoted one
 * level at a time. A last LeafN child can become Leaf1 only with a
 * complete dense bests table, because the current Leaf1 editor does
 * not support sparse data mappings. */
static bool
join_shrink_root(struct volume *fs, struct node *directory,
    struct da_join_set *set, struct da_join_path *path, unsigned top)
{
    struct da_join_page *root = path->page[top];
    if (be16dec(root->buffer.p + 56) != 1 ||
        join_child(fs, directory, set, path, top, 0))
        return false;
    struct da_join_page *child = path->page[top - 1];
    if (be64dec(child->buffer.p))
        return false;
    uint8_t *replacement = root->buffer.p;
    uint8_t *page = child->buffer.p;
    unsigned second = 0;
    bool dense_leaf1 = top == 1;
    if (dense_leaf1) {
        unsigned pages = directory->size / BS, live;
        if (!pages || pages > 128 || join_live(page, 0, &live) || !live ||
            64 + 8 * live + 2 * pages + 4 > BS)
            return false;
        uint8_t *summary;
        uint64_t disk;
        if (large_page(fs, directory, FREE_DB, &disk, &summary))
            return false;
        bool valid = be32dec(summary) == DIR_FREE &&
            valid_crc(summary, BS, 4) && be64dec(summary + 8) == disk * 8 &&
            !memcmp(summary + 24, fs->uuid, 16) &&
            be64dec(summary + 40) == directory->ino &&
            !be32dec(summary + 48) && be32dec(summary + 52) == pages &&
            be32dec(summary + 56) == pages;
        for (unsigned slot = 0; valid && slot < pages; slot++)
            valid = be16dec(summary + 64 + 2 * slot) <= BS - 64;
        if (valid) {
            memset(replacement + 56, 0, BS - 56);
            be16enc(replacement + 8, DA_LEAF1);
            be16enc(replacement + 56, live);
            if (join_copy_live(replacement + 64, page, 0) != live)
                valid = false;
            memcpy(replacement + BS - 4 - 2 * pages, summary + 64, 2 * pages);
            be32enc(replacement + BS - 4, pages);
        }
        g_free(summary);
        if (!valid)
            return false;
        root->buffer.type = 0x6800;
        second = FREE_DB;
    } else {
        memcpy(replacement + 56, page + 56, BS - 56);
    }
    root->dirty = true;
    child->retired = true;
    return join_commit(fs, directory, set, child->logical, second, dense_leaf1);
}

static void
join_drop(struct da_join_set *set)
{
    for (unsigned slot = 0; slot < set->count; slot++)
        g_free(set->page[slot].buffer.p);
    g_free(set);
}

/* Re-descend after every successful layout commit. Never reuse a
 * mutated path after a failed optional transaction. Check root
 * contraction before attempting the next underfull branch. */
static void
join_directory(struct volume *fs, struct node *directory, uint32_t hash)
{
    if (fs->failed || fs->replay || !empty_attribute_fork(directory->data) ||
        directory->count < 2)
        return;
    for (unsigned pass = 0; pass < 16 && !fs->failed; pass++) {
        uint8_t *probe;
        uint64_t disk;
        if (large_page(fs, directory, DA_ROOT, &disk, &probe))
            return;
        unsigned top = be16dec(probe + 58);
        bool node = be16dec(probe + 8) == DA_NODE && top > 0 &&
            top < DA_JOIN_LEVELS;
        g_free(probe);
        if (!node)
            return;
        bool changed = false;
        for (unsigned candidate = 0; candidate <= top && !fs->failed; candidate++) {
            struct da_join_set *set = g_malloc(sizeof(*set), M_WAITOK | M_ZERO);
            struct da_join_path path = {0};
            int error = join_load(fs, directory, set, DA_ROOT, top, &path.page[top]);
            if (!error && candidate == 0) {
                changed = join_shrink_root(fs, directory, set, &path, top);
            } else if (!error) {
                for (unsigned level = top; level > 0; level--) {
                    uint8_t *parent = path.page[level]->buffer.p;
                    unsigned count = be16dec(parent + 56), slot = 0;
                    while (slot + 1 < count &&
                        be32dec(parent + 64 + 8 * slot) < hash)
                        slot++;
                    if ((error = join_child(fs, directory, set, &path, level, slot)))
                        break;
                }
                if (!error)
                    changed = join_level(fs, directory, set, &path, candidate - 1, top);
            }
            join_drop(set);
            if (changed)
                break;
        }
        if (!changed)
            return;
    }
}
