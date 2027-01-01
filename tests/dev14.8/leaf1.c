/* SPDX-License-Identifier: BSD-2-Clause
 * Linux-created dense V5 Leaf1 directories. Exercise partial deletion,
 * rename, full rsync deletion and repopulation on disposable images. */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main

#define ENTRIES 100U
#define COPIES 45U

static void
entry(char *path, size_t capacity, const char *dir, unsigned i)
{
    char suffix[181];
    int prefix = snprintf(suffix, sizeof(suffix), "entry-%05u-", i);
    CHECK(prefix > 0 && prefix < 180);
    memset(suffix + prefix, 'a' + i % 26, 180 - prefix);
    suffix[180] = 0;
    CHECK(snprintf(path, capacity, "%s/%s", dir, suffix) < (int)capacity);
}

/* 84 long names leave a singleton in data page four. 504 long
 * names leave a singleton in data page 24 and have a DA_NODE index.
 * Use real Linux-created metadata; the runner records both geometries. */
static const struct {
    const char *a, *b;
    unsigned count;
} singleton_dirs[] = {
    {"/mnt/a/singleton", "/mnt/b/singleton", 84},
    {"/mnt/a/node", "/mnt/b/node", 504}
};

static void
seed_singletons(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(singleton_dirs) / sizeof(*singleton_dirs); d++) {
        unsigned count = singleton_dirs[d].count;
        CHECK(mkdir(singleton_dirs[d].a, 0755) == 0);
        CHECK(mkdir(singleton_dirs[d].b, 0755) == 0);
        for (unsigned i = 0; i < count; i++) {
            entry(path, sizeof(path), singleton_dirs[d].a, i);
            put(path, i == count - 1 ? 0x11 : 0, 0);
            entry(path, sizeof(path), singleton_dirs[d].b, i);
            put(path, i == count - 1 ? 0x11 : 0, 0);
        }
    }
}

static void
rename_singletons(void)
{
    char src[512], dst[512];
    for (unsigned d = 0; d < sizeof(singleton_dirs) / sizeof(*singleton_dirs); d++) {
        unsigned last = singleton_dirs[d].count - 1;
        entry(src, sizeof(src), singleton_dirs[d].a, last);
        entry(dst, sizeof(dst), singleton_dirs[d].a, 0);
        moved(src, dst);
        verify(dst, 0x11);
        entry(src, sizeof(src), singleton_dirs[d].b, last);
        entry(dst, sizeof(dst), singleton_dirs[d].a, 1);
        moved(src, dst);
        verify(dst, 0x11);
        printf("SINGLETON_RENAME_OK %u\n", singleton_dirs[d].count);
    }
}

static void
verify_singletons(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(singleton_dirs) / sizeof(*singleton_dirs); d++) {
        unsigned last = singleton_dirs[d].count - 1;
        for (unsigned i = 0; i < last; i++) {
            entry(path, sizeof(path), singleton_dirs[d].a, i);
            if (i < 2)
                verify(path, 0x11);
            else
                CHECK(info(path).st_size == 0);
            entry(path, sizeof(path), singleton_dirs[d].b, i);
            CHECK(info(path).st_size == 0);
        }
        entry(path, sizeof(path), singleton_dirs[d].a, last);
        CHECK(access(path, F_OK) == -1 && errno == ENOENT);
        entry(path, sizeof(path), singleton_dirs[d].b, last);
        CHECK(access(path, F_OK) == -1 && errno == ENOENT);
    }
    puts("SINGLETON_VERIFY_OK");
}

static void
seed_leaf1(void)
{
    CHECK(mkdir("/mnt/a", 0755) == 0);
    CHECK(mkdir("/mnt/b", 0755) == 0);
    CHECK(mkdir("/mnt/a/leaf", 0755) == 0);
    CHECK(mkdir("/mnt/b/leaf", 0755) == 0);
    for (unsigned i = 0; i < ENTRIES; i++) {
        char path[512];
        entry(path, sizeof(path), "/mnt/a/leaf", i);
        put(path, 0x11, 0);
        entry(path, sizeof(path), "/mnt/b/leaf", i);
        put(path, 0x22, 0);
    }
    printf("LEAF1_SEED sizes=%jd,%jd\n",
        (intmax_t)info("/mnt/a/leaf").st_size,
        (intmax_t)info("/mnt/b/leaf").st_size);
}

static void
absent(const char *path)
{
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);
}

static void
partial(void)
{
    char src[512], dst[512];
    /* Ascending order, unlike rsync's reverse deletion order, removes
     * entries in early pages while later pages are still populated. */
    for (unsigned i = 0; i < 80; i++) {
        entry(src, sizeof(src), "/mnt/a/leaf", i);
        CHECK(unlink(src) == 0);
        absent(src);
    }
    puts("LEAF1_ASCENDING_DELETE_OK");
    entry(src, sizeof(src), "/mnt/a/leaf", 80);
    moved(src, "/mnt/b/leaf/moved");
    verify("/mnt/b/leaf/moved", 0x11);
    entry(src, sizeof(src), "/mnt/a/leaf", 81);
    entry(dst, sizeof(dst), "/mnt/a/leaf", 82);
    moved(src, dst);
    verify(dst, 0x11);
    entry(src, sizeof(src), "/mnt/a/leaf", 83);
    entry(dst, sizeof(dst), "/mnt/b/leaf", 0);
    moved(src, dst);
    verify(dst, 0x11);
    entry(src, sizeof(src), "/mnt/a/leaf", 84);
    moved(src, "/mnt/a/leaf/local");
    verify("/mnt/a/leaf/local", 0x11);
    puts("LEAF1_RENAME_OK");
}

static void
verify_partial(void)
{
    char path[512];
    for (unsigned i = 0; i < ENTRIES; i++) {
        entry(path, sizeof(path), "/mnt/a/leaf", i);
        if (i <= 81 || i == 83 || i == 84)
            absent(path);
        else
            verify(path, 0x11);
        entry(path, sizeof(path), "/mnt/b/leaf", i);
        verify(path, i == 0 ? 0x11 : 0x22);
    }
    verify("/mnt/a/leaf/local", 0x11);
    verify("/mnt/b/leaf/moved", 0x11);
    puts("LEAF1_VERIFY_PARTIAL_OK");
}

static void
make_tree(void)
{
    CHECK(mkdir("/tmp/tree", 0755) == 0);
    for (unsigned i = 0; i < COPIES; i++) {
        char path[512];
        entry(path, sizeof(path), "/tmp/tree", i);
        put(path, 0x33, 0);
    }
    char path[512];
    entry(path, sizeof(path), "/tmp/tree", 0);
    CHECK(link(path, "/tmp/tree/hard") == 0);
    CHECK(symlink(path + strlen("/tmp/tree/"), "/tmp/tree/sym") == 0);
}

static void
verify_reuse(void)
{
    const char *dirs[] = {"/mnt/a/leaf", "/mnt/b/leaf"};
    for (unsigned d = 0; d < 2; d++) {
        char path[512], first[512], hard[512], sym[512], buf[256] = {0};
        for (unsigned i = 0; i < COPIES; i++) {
            entry(path, sizeof(path), dirs[d], i);
            verify(path, 0x33);
        }
        entry(first, sizeof(first), dirs[d], 0);
        CHECK(snprintf(hard, sizeof(hard), "%s/hard", dirs[d]) < (int)sizeof(hard));
        CHECK(snprintf(sym, sizeof(sym), "%s/sym", dirs[d]) < (int)sizeof(sym));
        CHECK(info(first).st_ino == info(hard).st_ino);
        CHECK(info(first).st_nlink == 2);
        CHECK(readlink(sym, buf, sizeof(buf)) == 180);
        CHECK(!strcmp(buf, strrchr(first, '/') + 1));
        verify(sym, 0x33);
    }
    puts("LEAF1_VERIFY_REUSE_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed")) {
        seed_leaf1();
        seed_singletons();
    } else if (!strcmp(argv[1], "partial")) {
        rename_singletons();
        partial();
    } else if (!strcmp(argv[1], "verify-partial")) {
        verify_partial();
        verify_singletons();
    }
    else if (!strcmp(argv[1], "make-tree"))
        make_tree();
    else if (!strcmp(argv[1], "verify-reuse")) {
        verify_reuse();
        verify_singletons();
    }
    else
        errx(1, "unknown test mode");
    return 0;
}
