/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Indexed V5 directory moves and V4 retirement of mapped forks.
 * Every mutation is confined to the image mounted at /mnt inside an
 * isolated guest. Linux constructs the original directory geometry.
 */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main
#include <stdbool.h>

static void
check_parent(const char *child, const char *parent)
{
    char path[1024];
    CHECK(snprintf(path, sizeof(path), "%s/..", child) < (int)sizeof(path));
    CHECK(info(path).st_ino == info(parent).st_ino);
}

static void
entry_name(char *path, size_t capacity, const char *parent, unsigned index,
    unsigned length)
{
    char suffix[256];
    int prefix = snprintf(suffix, sizeof(suffix), "entry-%05u-", index);
    CHECK(prefix > 0 && (unsigned)prefix < length && length < sizeof(suffix));
    memset(suffix + prefix, 'a' + index % 26, length - (unsigned)prefix);
    suffix[length] = 0;
    CHECK(snprintf(path, capacity, "%s/%s", parent, suffix) < (int)capacity);
}

static void
populate(const char *parent, unsigned count, unsigned length, unsigned value)
{
    CHECK(mkdir(parent, 0755) == 0);
    for (unsigned index = 0; index < count; index++) {
        char path[512];
        entry_name(path, sizeof(path), parent, index, length);
        put(path, value, 0);
    }
    printf("RETIRE_SEED %s size=%jd blocks=%jd\n", parent,
        (intmax_t)info(parent).st_size, (intmax_t)info(parent).st_blocks);
}

/* Fragment the regular file's logical fork independently of physical
 * allocation. A final unlink must release the external BMAP page too. */
static void
seed_bmap_file(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(fd >= 0);
    unsigned char data[4096];
    memset(data, 0x79, sizeof(data));
    for (unsigned index = 0; index < 64; index++) {
        CHECK(pwrite(fd, data, sizeof(data), (off_t)index * 1024 * 1024) ==
            sizeof(data));
        CHECK(fsync(fd) == 0);
    }
    CHECK(close(fd) == 0);
    printf("RETIRE_SEED %s size=%jd blocks=%jd\n", path,
        (intmax_t)info(path).st_size, (intmax_t)info(path).st_blocks);
}

static void
seed_v4(void)
{
    seed(1);
    extend();
    CHECK(mkdir("/mnt/large/retire", 0755) == 0);
    populate("/mnt/large/retire/block", 10, 64, 0);
    populate("/mnt/large/retire/leaf", 100, 92, 0);
    populate("/mnt/large/retire/node", 600, 92, 0);
    populate("/mnt/large/retire/bmap", 1200, 180, 0x11);
    populate("/mnt/large/replace-indexed", 140, 92, 0);
    seed_bmap_file("/mnt/large/retire/bmap-file");
    seed_bmap_file("/mnt/large/replace-bmap-file");
    puts("RETIRE_SEED_OK");
}

static void
seed_v5_retire(void)
{
    seed(1);
    extend();
    CHECK(mkdir("/mnt/large/retire-linux", 0755) == 0);
    populate("/mnt/large/retire-linux/block", 10, 64, 0);
    populate("/mnt/large/retire-linux/leaf", 100, 92, 0);
    populate("/mnt/large/retire-linux/node", 600, 92, 0);
    populate("/mnt/large/replace-indexed", 140, 92, 0);
    puts("V5_RETIRE_SEED_OK");
}

static void
replace_mapped_v5(void)
{
    const char *target = "/mnt/large/replace-indexed";
    const char *source = "/mnt/short/replacement-source";
    struct stat target_parent = info("/mnt/large"), source_parent = info("/mnt/short");
    CHECK(mkdir(source, 0755) == 0);
    char path[512];
    CHECK(snprintf(path, sizeof(path), "%s/payload", source) < (int)sizeof(path));
    put(path, 0x63, 0);
    CHECK(rename(source, target) == -1 && errno == ENOTEMPTY);
    for (unsigned index = 0; index < 140; index++) {
        entry_name(path, sizeof(path), target, index, 92);
        CHECK(unlink(path) == 0);
    }
    CHECK(info(target).st_blocks > 0);
    moved(source, target);
    CHECK(info("/mnt/large").st_nlink == target_parent.st_nlink);
    CHECK(info("/mnt/short").st_nlink == source_parent.st_nlink);
    check_parent(target, "/mnt/large");
    verify("/mnt/large/replace-indexed/payload", 0x63);
    puts("V5_MAPPED_DIR_REPLACE_OK");
}

static void
missing(const char *path)
{
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);
}

static void
check_nonempty(void)
{
    const char *directories[] = {"block", "leaf", "node", "bmap"};
    for (unsigned i = 0; i < sizeof(directories) / sizeof(*directories); i++) {
        char path[512];
        CHECK(snprintf(path, sizeof(path), "/mnt/large/retire/%s",
            directories[i]) < (int)sizeof(path));
        CHECK(rmdir(path) == -1 && errno == ENOTEMPTY);
    }
    puts("NONEMPTY_REJECTION_OK");
}

static void
replace_v4(void)
{
    const char *destination = "/mnt/large/replace-indexed";
    const char *source = "/mnt/short/replacement-source";
    struct stat target_parent = info("/mnt/large"), source_parent = info("/mnt/short");
    CHECK(mkdir(source, 0755) == 0);
    char path[512];
    CHECK(snprintf(path, sizeof(path), "%s/payload", source) < (int)sizeof(path));
    put(path, 0x63, 0);
    CHECK(rename(source, destination) == -1 && errno == ENOTEMPTY);
    for (unsigned index = 0; index < 140; index++) {
        entry_name(path, sizeof(path), destination, index, 92);
        CHECK(unlink(path) == 0);
    }
    CHECK(info(destination).st_blocks > 0);
    moved(source, destination);
    CHECK(info("/mnt/large").st_nlink == target_parent.st_nlink);
    CHECK(info("/mnt/short").st_nlink == source_parent.st_nlink);
    check_parent(destination, "/mnt/large");
    verify("/mnt/large/replace-indexed/payload", 0x63);

    char replacement[] = "/mnt/short/new-file";
    put(replacement, 0x52, 0);
    moved(replacement, "/mnt/large/replace-bmap-file");
    verify("/mnt/large/replace-bmap-file", 0x52);
    puts("INDEXED_AND_BMAP_REPLACEMENT_OK");
}

static void
verify_v4(void)
{
    missing("/mnt/large/retire");
    missing("/mnt/short/replacement-source");
    missing("/mnt/short/new-file");
    check_parent("/mnt/large/replace-indexed", "/mnt/large");
    verify("/mnt/large/replace-indexed/payload", 0x63);
    verify("/mnt/large/replace-bmap-file", 0x52);
    char path[512], suffix[256];
    for (unsigned index = 0; index < 6500; index++) {
        int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", index);
        memset(suffix + prefix, 'a' + index % 26, 180 - prefix);
        suffix[180] = 0;
        name(path, sizeof(path), 4, suffix);
        verify(path, 0x11);
    }
    puts("V4_RETIRE_CONTENTS_OK 6500");
}

static void
verify_v5(void)
{
    char parent[512], path[512], suffix[256];
    for (unsigned index = 1; index < 5; index++) {
        CHECK(snprintf(parent, sizeof(parent), "/mnt/short/moved-%s",
            names[index]) < (int)sizeof(parent));
        check_parent(parent, "/mnt/short");
        CHECK(snprintf(path, sizeof(path), "/mnt/%s", names[index]) <
            (int)sizeof(path));
        missing(path);
        unsigned count = index == 4 ? 6500 : population[index];
        for (unsigned item = 0; item < count; item++) {
            int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", item);
            unsigned length = index == 4 ? 180 : 40;
            memset(suffix + prefix, 'a' + item % 26, length - prefix);
            suffix[length] = 0;
            CHECK(snprintf(path, sizeof(path), "%s/%s", parent, suffix) <
                (int)sizeof(path));
            if (index == 4)
                verify(path, 0x11);
            else
                CHECK(info(path).st_size == 0);
        }
    }
    puts("V5_MOVE_CONTENTS_OK 7135");
}

static void
verify_v5_retire(void)
{
    verify_v5();
    const char *parent = "/mnt/short/moved-large";
    check_parent("/mnt/short/moved-large/replace-indexed", parent);
    verify("/mnt/short/moved-large/replace-indexed/payload", 0x63);
    missing("/mnt/short/moved-large/retire-linux");
    missing("/mnt/short/moved-large/retire-freebsd");
    missing("/mnt/short/replacement-source");
    puts("V5_RETIRE_CONTENTS_OK");
}

/* An indexed moving child can replace an empty shortform directory.
 * Both the old and new parent counts must track the lost victim link. */
static void
replace_indexed_v5(void)
{
    const char *source = "/mnt/block";
    const char *cross = "/mnt/short/replace-victim";
    struct stat original = info(source);
    CHECK(mkdir(cross, 0755) == 0);
    struct stat root = info("/mnt"), target = info("/mnt/short");
    moved(source, cross);
    CHECK(info("/mnt").st_nlink == root.st_nlink - 1);
    CHECK(info("/mnt/short").st_nlink == target.st_nlink);
    CHECK(info(cross).st_ino == original.st_ino);
    CHECK(info(cross).st_mtime == original.st_mtime);
    check_parent(cross, "/mnt/short");
    moved(cross, source);
    CHECK(info("/mnt").st_nlink == root.st_nlink);
    CHECK(info("/mnt/short").st_nlink == target.st_nlink - 1);
    check_parent(source, "/mnt");

    const char *same = "/mnt/replace-victim";
    CHECK(mkdir(same, 0755) == 0);
    root = info("/mnt");
    moved(source, same);
    CHECK(info("/mnt").st_nlink == root.st_nlink - 1);
    check_parent(same, "/mnt");
    CHECK(info(same).st_ino == original.st_ino);
    moved(same, source);
    puts("V5_INDEXED_DIRECTORY_REPLACE_OK");
}

/* Directories inside the populated BMAP parent exercise both the
 * source-removal and target-retarget paths, as well as a local source
 * inode's dotdot change in a replacement. */
static void
replace_child_v5(const char *from_parent, const char *to_parent)
{
    char source[512], target[512], payload[512], child[512];
    CHECK(snprintf(source, sizeof(source), "%s/replace-source", from_parent) <
        (int)sizeof(source));
    CHECK(snprintf(target, sizeof(target), "%s/replace-target", to_parent) <
        (int)sizeof(target));
    CHECK(snprintf(payload, sizeof(payload), "%s/payload", source) <
        (int)sizeof(payload));
    CHECK(snprintf(child, sizeof(child), "%s/child", target) < (int)sizeof(child));
    CHECK(mkdir(source, 0755) == 0 && mkdir(target, 0755) == 0);
    put(payload, 0x67, 0);
    CHECK(mkdir(child, 0755) == 0);
    CHECK(rename(source, target) == -1 && errno == ENOTEMPTY);
    CHECK(rmdir(child) == 0);
    struct stat from = info(from_parent), to = info(to_parent);
    bool cross = strcmp(from_parent, to_parent) != 0;
    moved(source, target);
    CHECK(info(from_parent).st_nlink == from.st_nlink - 1);
    CHECK(info(to_parent).st_nlink == to.st_nlink - !cross);
    check_parent(target, to_parent);
    CHECK(snprintf(payload, sizeof(payload), "%s/payload", target) <
        (int)sizeof(payload));
    verify(payload, 0x67);
    CHECK(unlink(payload) == 0 && rmdir(target) == 0);
    printf("V5_CHILD_DIRECTORY_REPLACE_OK %s -> %s\n", from_parent, to_parent);
}

/* Beyond the former 256-hop driver limit, but comfortably inside
 * FreeBSD's path length limit. Verify the moved indexed child's parent
 * and remove the temporary ancestry after the round trip. */
static void
deep_ancestry(void)
{
    char path[768] = "/mnt/short/deep", destination[768];
    CHECK(mkdir(path, 0755) == 0);
    for (unsigned depth = 0; depth < 270; depth++) {
        CHECK(strlen(path) + 2 < sizeof(path));
        strcat(path, "/d");
        CHECK(mkdir(path, 0755) == 0);
    }
    CHECK(snprintf(destination, sizeof(destination), "%s/child", path) <
        (int)sizeof(destination));
    moved("/mnt/block", destination);
    check_parent(destination, path);
    moved(destination, "/mnt/block");
    check_parent("/mnt/block", "/mnt");
    for (unsigned depth = 0; depth < 270; depth++) {
        CHECK(rmdir(path) == 0);
        *strrchr(path, '/') = 0;
    }
    CHECK(rmdir(path) == 0);
    puts("V5_DEEP_ANCESTRY_OK 270");
}

/* Move each Linux-created directory twice and then leave it in a new
 * parent. Persist the final dotdot change, not just a round trip. */
static void
move_v5(void)
{
    char source[512], destination[512], child[512], impossible[512];
    deep_ancestry();
    replace_indexed_v5();
    replace_child_v5("/mnt/large", "/mnt/short");
    replace_child_v5("/mnt/short", "/mnt/large");
    replace_child_v5("/mnt/large", "/mnt/large");
    struct stat root = info("/mnt"), target = info("/mnt/short");
    for (unsigned index = 1; index < 5; index++) {
        CHECK(snprintf(source, sizeof(source), "/mnt/%s", names[index]) <
            (int)sizeof(source));
        CHECK(snprintf(destination, sizeof(destination), "/mnt/short/moved-%s",
            names[index]) < (int)sizeof(destination));
        struct stat original = info(source);
        moved(source, destination);
        check_parent(destination, "/mnt/short");
        CHECK(info(destination).st_nlink == original.st_nlink);
        CHECK(info(destination).st_mtime == original.st_mtime);
        CHECK(snprintf(child, sizeof(child), "%s/cycle-child", destination) <
            (int)sizeof(child));
        CHECK(mkdir(child, 0755) == 0);
        CHECK(snprintf(impossible, sizeof(impossible), "%s/loop", child) <
            (int)sizeof(impossible));
        CHECK(rename(destination, impossible) == -1);
        CHECK(errno == EINVAL || errno == EBUSY);
        CHECK(rmdir(child) == 0);
        moved(destination, source);
        check_parent(source, "/mnt");
        moved(source, destination);
        check_parent(destination, "/mnt/short");
        CHECK(info(destination).st_ino == original.st_ino);
        CHECK(info("/mnt").st_nlink == root.st_nlink - index);
        CHECK(info("/mnt/short").st_nlink == target.st_nlink + index);
        printf("V5_MOVE_PERSIST %s\n", destination);
    }
    verify_v5();
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed-v4"))
        seed_v4();
    else if (!strcmp(argv[1], "seed-v5-retire"))
        seed_v5_retire();
    else if (!strcmp(argv[1], "replace-mapped-v5"))
        replace_mapped_v5();
    else if (!strcmp(argv[1], "verify-v5-retire"))
        verify_v5_retire();
    else if (!strcmp(argv[1], "seed-v5")) {
        seed(1);
        extend();
    } else if (!strcmp(argv[1], "nonempty"))
        check_nonempty();
    else if (!strcmp(argv[1], "replace-v4"))
        replace_v4();
    else if (!strcmp(argv[1], "verify-v4"))
        verify_v4();
    else if (!strcmp(argv[1], "move-v5"))
        move_v5();
    else if (!strcmp(argv[1], "verify-v5"))
        verify_v5();
    else
        errx(1, "unknown test mode");
    return 0;
}
