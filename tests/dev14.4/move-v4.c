/* SPDX-License-Identifier: BSD-2-Clause */
/* V4 dotdot, inode widths, ancestor checks and directory replacement.
 * The Linux seed contains shortform, block, leaf and node directories
 * as well as a fragmented directory with thousands of original names. */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main
#include <stdlib.h>

static void check_parent(const char *child, const char *parent)
{
    char path[512];
    CHECK(snprintf(path, sizeof(path), "%s/..", child) < (int)sizeof(path));
    CHECK(info(path).st_ino == info(parent).st_ino);
}

static void move_back_and_forth(const char *source, const char *destination)
{
    struct stat root = info("/mnt"), target = info("/mnt/short");
    struct stat original = info(source);
    moved(source, destination);
    CHECK(info("/mnt").st_nlink == root.st_nlink - 1);
    CHECK(info("/mnt/short").st_nlink == target.st_nlink + 1);
    CHECK(info(destination).st_nlink == original.st_nlink);
    check_parent(destination, "/mnt/short");
    char impossible[512], child[512];
    CHECK(snprintf(child, sizeof(child), "%s/cycle-child", destination) < (int)sizeof(child));
    CHECK(mkdir(child, 0755) == 0);
    CHECK(snprintf(impossible, sizeof(impossible), "%s/loop", child) < (int)sizeof(impossible));
    CHECK(rename(destination, impossible) == -1);
    CHECK(errno == EINVAL || errno == EBUSY);
    CHECK(info(destination).st_ino == original.st_ino);
    CHECK(rmdir(child) == 0);
    moved(destination, source);
    CHECK(info("/mnt").st_nlink == root.st_nlink);
    CHECK(info("/mnt/short").st_nlink == target.st_nlink);
    check_parent(source, "/mnt");
    printf("V4_MOVE_ROUNDTRIP %s\n", source);
}

static void width_fixture(unsigned entries)
{
    const char *source = "/mnt/short/width-test";
    const char *target = "/mnt/large/width-test";
    CHECK(mkdir(source, 0750) == 0);
    char path[512];
    for (unsigned index = 0; index < entries; index++) {
        CHECK(snprintf(path, sizeof(path), "%s/name-%07u", source, index) < (int)sizeof(path));
        put(path, 0x43, 0);
    }
    const struct timespec preserved[2] = {{1700000000, 0}, {1700000000, 0}};
    CHECK(utimensat(AT_FDCWD, source, preserved, 0) == 0);
    struct stat before = info(source);
    CHECK(before.st_mtime == 1700000000);
    CHECK(before.st_ino <= UINT32_MAX);
    CHECK(info("/mnt/large").st_ino > UINT32_MAX);
    CHECK(before.st_size < 4096);
    moved(source, target);
    check_parent(target, "/mnt/large");
    CHECK(info(target).st_mtime == before.st_mtime);
    printf("V4_WIDTH_TRANSITION %jd -> %jd\n", (intmax_t)before.st_size,
        (intmax_t)info(target).st_size);
    for (unsigned index = 0; index < entries; index++) {
        CHECK(snprintf(path, sizeof(path), "%s/name-%07u", target, index) < (int)sizeof(path));
        verify(path, 0x43);
    }
    moved(target, source);
    check_parent(source, "/mnt/short");
    CHECK(info(source).st_mtime == before.st_mtime);
}

static void replacement(void)
{
    const char *old = "/mnt/short/replacement-source";
    const char *victim = "/mnt/large/replacement-victim";
    CHECK(mkdir(old, 0755) == 0);
    CHECK(mkdir(victim, 0755) == 0);
    char child[512];
    CHECK(snprintf(child, sizeof(child), "%s/payload", old) < (int)sizeof(child));
    put(child, 0x81, 0);
    struct stat from_parent = info("/mnt/short"), to_parent = info("/mnt/large");
    moved(old, victim);
    CHECK(info("/mnt/short").st_nlink == from_parent.st_nlink - 1);
    CHECK(info("/mnt/large").st_nlink == to_parent.st_nlink);
    check_parent(victim, "/mnt/large");
    CHECK(snprintf(child, sizeof(child), "%s/payload", victim) < (int)sizeof(child));
    verify(child, 0x81);
    CHECK(mkdir("/mnt/large/nonempty", 0755) == 0);
    CHECK(mkdir("/mnt/large/nonempty/child", 0755) == 0);
    CHECK(rename(victim, "/mnt/large/nonempty") == -1 && errno == ENOTEMPTY);
    CHECK(rmdir("/mnt/large/nonempty/child") == 0);
    CHECK(rmdir("/mnt/large/nonempty") == 0);
    CHECK(mkdir("/mnt/large/replacement-empty", 0755) == 0);
    to_parent = info("/mnt/large");
    moved(victim, "/mnt/large/replacement-empty");
    CHECK(info("/mnt/large").st_nlink == to_parent.st_nlink - 1);
    check_parent("/mnt/large/replacement-empty", "/mnt/large");
    verify("/mnt/large/replacement-empty/payload", 0x81);
    puts("V4_DIRECTORY_REPLACEMENT_OK");
}

static void verify_moves(unsigned entries)
{
    for (unsigned index = 0; index < entries; index++) {
        char path[512];
        CHECK(snprintf(path, sizeof(path), "/mnt/short/width-test/name-%07u", index) < (int)sizeof(path));
        verify(path, 0x43);
    }
    check_parent("/mnt/short/width-test", "/mnt/short");
    CHECK(info("/mnt/short/width-test").st_mtime == 1700000000);
    check_parent("/mnt/large/replacement-empty", "/mnt/large");
    verify("/mnt/large/replacement-empty/payload", 0x81);
    check_parent("/mnt/block", "/mnt");
    check_parent("/mnt/leaf", "/mnt");
    check_parent("/mnt/node", "/mnt");
    check_parent("/mnt/large", "/mnt");
    puts("V4_DIRECTORY_MOVES_OK");
}

int main(int argc, char **argv)
{
    CHECK(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    unsigned entries = (unsigned)atoi(argv[2]);
    CHECK(entries == 7 || entries == 18);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "write")) {
        move_back_and_forth("/mnt/block", "/mnt/short/moved-block");
        move_back_and_forth("/mnt/leaf", "/mnt/short/moved-leaf");
        move_back_and_forth("/mnt/node", "/mnt/short/moved-node");
        move_back_and_forth("/mnt/large", "/mnt/short/moved-large");
        width_fixture(entries);
        replacement();
    } else
        CHECK(!strcmp(argv[1], "read"));
    verify_moves(entries);
    return 0;
}
