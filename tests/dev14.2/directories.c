/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Extend the dev14 Linux-generated fragmented BMAP test with real mkdir,
 * same-parent rename and child metadata/payload checks. Only run inside
 * a disposable guest. Reuse its deterministic population and verifier.
 */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main

#define CHILDREN 16

static void child_path(char *path, size_t capacity, unsigned index,
    const char *suffix)
{
    CHECK(snprintf(path, capacity, "/mnt/large/subdirectory-%03u%s", index,
        suffix) < (int)capacity);
}

static void check_originals(void)
{
    char path[512], suffix[256];
    for (unsigned i = 0; i < 6500; i++) {
        int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", i);
        memset(suffix + prefix, 'a' + i % 26, 180 - prefix);
        suffix[180] = 0;
        name(path, sizeof(path), 4, suffix);
        verify(path, 0x11);
    }
    puts("ORIGINAL_CONTENTS_OK 6500");
}

static void make_children(void)
{
    const char *parent = "/mnt/large";
    struct stat before = info(parent);
    char path[512], file[512];
    for (unsigned i = 0; i < CHILDREN; i++) {
        child_path(path, sizeof(path), i, "");
        printf("MKDIR %s\n", path);
        CHECK(mkdir(path, 0750) == 0);
        struct stat child = info(path);
        CHECK(S_ISDIR(child.st_mode) && child.st_nlink == 2);
        CHECK((child.st_mode & 0777) == 0750);
        child_path(file, sizeof(file), i, "/payload");
        put(file, 0x42, 0);
        child_path(file, sizeof(file), i, "/..");
        CHECK(info(file).st_ino == before.st_ino);
    }
    CHECK(info(parent).st_nlink == before.st_nlink + CHILDREN);
    puts("MKDIR_OK 16");
}

static void rename_children(void)
{
    const char *parent = "/mnt/large";
    struct stat before = info(parent);
    char path[512], target[512];
    for (unsigned i = 0; i < CHILDREN; i++) {
        child_path(path, sizeof(path), i, "");
        child_path(target, sizeof(target), i, "-renamed");
        moved(path, target);
        child_path(path, sizeof(path), i, "-renamed/payload");
        verify(path, 0x42);
    }
    CHECK(info(parent).st_nlink == before.st_nlink);
    puts("DIR_RENAME_OK 16");
}

/* Move an ordinary child out of, then back into, the large BMAP
 * parent. Verify both parent link counts, .. and inode identity. */
static void move_children(void)
{
    struct stat big = info("/mnt/large"), small = info("/mnt/short");
    char path[512], target[512], dotdot[512];

    for (unsigned i = 0; i < CHILDREN; i++) {
        child_path(path, sizeof(path), i, "-renamed");
        CHECK(snprintf(target, sizeof(target), "/mnt/short/moved-%03u", i) <
            (int)sizeof(target));
        moved(path, target);
        CHECK(info("/mnt/large").st_nlink == big.st_nlink - 1);
        CHECK(info("/mnt/short").st_nlink == small.st_nlink + 1);
        CHECK(snprintf(dotdot, sizeof(dotdot), "%s/..", target) < (int)sizeof(dotdot));
        CHECK(info(dotdot).st_ino == small.st_ino);
        moved(target, path);
        CHECK(info("/mnt/large").st_nlink == big.st_nlink);
        CHECK(info("/mnt/short").st_nlink == small.st_nlink);
        child_path(dotdot, sizeof(dotdot), i, "-renamed/..");
        CHECK(info(dotdot).st_ino == big.st_ino);
    }
    puts("DIR_MOVE_OK 32");
}

static void read_children(int renamed)
{
    struct stat parent = info("/mnt/large");
    char path[512];
    CHECK(parent.st_nlink == 2 + CHILDREN);
    for (unsigned i = 0; i < CHILDREN; i++) {
        child_path(path, sizeof(path), i, renamed ? "-renamed" : "");
        struct stat child = info(path);
        CHECK(S_ISDIR(child.st_mode) && child.st_nlink == 2);
        CHECK((child.st_mode & 0777) == 0750);
        child_path(path, sizeof(path), i, renamed ? "-renamed/.." : "/..");
        CHECK(info(path).st_ino == parent.st_ino);
        child_path(path, sizeof(path), i, renamed ? "-renamed/payload" : "/payload");
        verify(path, 0x42);
    }
    puts("CHILDREN_OK 16");
    check_originals();
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed")) {
        seed(1);
        extend();
    } else if (!strcmp(argv[1], "mkdir"))
        make_children();
    else if (!strcmp(argv[1], "rename")) {
        rename_children();
        move_children();
    }
    else if (!strcmp(argv[1], "read"))
        read_children(1);
    else if (!strcmp(argv[1], "read-unrenamed"))
        read_children(0);
    else
        errx(1, "seed|mkdir|rename|read|read-unrenamed");
    return 0;
}
