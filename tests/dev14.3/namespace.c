/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 namespace acceptance. Reuse the V5 link workload unchanged,
 * then exercise the V4 inode-size boundaries and high-numbered AG.
 * The program runs only in an explicitly disposable guest.
 */
#define main dev141_links_main
#include "../dev14.1/links.c"
#undef main
#ifdef __FreeBSD__
#include <sys/param.h>
#include <sys/mount.h>
#else
#include <sys/vfs.h>
#endif

static uint64_t used_inodes(void)
{
    struct statfs status;
    CHECK(statfs("/mnt", &status) == 0);
    CHECK(status.f_files >= (uint64_t)status.f_ffree);
    return status.f_files - status.f_ffree;
}

static void seed_high(unsigned group, unsigned shift)
{
    char directory[64];
    for (unsigned i = 0; i <= group; i++) {
        snprintf(directory, sizeof(directory), "/mnt/d%u", i);
        CHECK(mkdir(directory, 0755) == 0);
    }
    CHECK((uint64_t)info(directory).st_ino >> shift == group);
    puts("HIGH_SEED_OK");
}

static void boundary_links(const char *parent)
{
    char target[1024], pathname[512];
    const unsigned lengths[] = {156, 157, 412, 413, 1023};
    memset(target, 'z', sizeof(target) - 1);
    target[sizeof(target) - 1] = 0;
    for (unsigned i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        unsigned length = lengths[i];
        target[length] = 0;
        CHECK(snprintf(pathname, sizeof(pathname), "%s/size-%u", parent,
            length) < (int)sizeof(pathname));
        CHECK(symlink(target, pathname) == 0);
        check_link(pathname, target, 1);
        CHECK(unlink(pathname) == 0);
        target[length] = 'z';
    }
    puts("SYMLINK_BOUNDARIES_OK 156 157 412 413 1023");
}

static void directories_and_high(unsigned group, unsigned shift, int mutate)
{
    char parent[64], child[128], moved_name[128], file[160], alias[160], dotdot[160];
    CHECK(snprintf(parent, sizeof(parent), "/mnt/d%u", group) < (int)sizeof(parent));
    CHECK(snprintf(child, sizeof(child), "%s/new-child", parent) < (int)sizeof(child));
    CHECK(snprintf(moved_name, sizeof(moved_name), "%s/renamed-child", parent) < (int)sizeof(moved_name));
    struct stat parent_status = info(parent);
    CHECK((uint64_t)parent_status.st_ino >> shift == group);
    if (mutate) {
        uint64_t before = used_inodes();
        CHECK(mkdir(child, 0750) == 0);
        struct stat child_status = info(child);
        CHECK((uint64_t)child_status.st_ino >> shift == group);
        CHECK(info(parent).st_nlink == parent_status.st_nlink + 1);
        CHECK(snprintf(dotdot, sizeof(dotdot), "%s/..", child) < (int)sizeof(dotdot));
        CHECK(info(dotdot).st_ino == parent_status.st_ino);
        boundary_links(child);
        CHECK(snprintf(file, sizeof(file), "%s/payload", child) < (int)sizeof(file));
        CHECK(snprintf(alias, sizeof(alias), "%s/alias", child) < (int)sizeof(alias));
        write_file(file, "high", O_CREAT | O_EXCL);
        CHECK(link(file, alias) == 0);
        CHECK(chmod(alias, 0640) == 0);
        write_file(alias, "-shared", O_APPEND);
        CHECK(rename(child, moved_name) == 0);
        CHECK(info(moved_name).st_ino == child_status.st_ino);
        CHECK(used_inodes() == before + 2);
        CHECK(mkdir(child, 0755) == 0);
        CHECK(rmdir(child) == 0);
        CHECK(used_inodes() == before + 2);
        CHECK(rmdir(moved_name) == -1 && errno == ENOTEMPTY);
    }
    CHECK(snprintf(file, sizeof(file), "%s/payload", moved_name) < (int)sizeof(file));
    CHECK(snprintf(alias, sizeof(alias), "%s/alias", moved_name) < (int)sizeof(alias));
    CHECK(snprintf(dotdot, sizeof(dotdot), "%s/..", moved_name) < (int)sizeof(dotdot));
    CHECK(info(dotdot).st_ino == parent_status.st_ino);
    CHECK(info(file).st_ino == info(alias).st_ino);
    CHECK((uint64_t)info(file).st_ino >> shift == group);
    CHECK((info(file).st_mode & 0777) == 0640);
    check_file(file, "high-shared", 2);
    printf("HIGH_NAMESPACE_OK AG=%u inode=%ju used=%ju\n", group,
        (uintmax_t)info(file).st_ino, (uintmax_t)used_inodes());
}

static void large_children(int mutate)
{
    const char *parent = "/mnt/large";
    char source[128], target[128], file[160];
    struct stat before = info(parent);
    if (mutate) {
        for (unsigned i = 0; i < 16; i++) {
            snprintf(source, sizeof(source), "%s/v4-child-%u", parent, i);
            snprintf(target, sizeof(target), "%s/v4-child-%u-renamed", parent, i);
            CHECK(mkdir(source, 0750) == 0);
            ino_t number = info(source).st_ino;
            snprintf(file, sizeof(file), "%s/file", source);
            write_file(file, "indexed-child", O_CREAT | O_EXCL);
            CHECK(rename(source, target) == 0);
            CHECK(info(target).st_ino == number);
        }
        CHECK(info(parent).st_nlink == before.st_nlink + 16);
    }
    for (unsigned i = 0; i < 16; i++) {
        snprintf(target, sizeof(target), "%s/v4-child-%u-renamed", parent, i);
        snprintf(file, sizeof(file), "%s/file", target);
        check_file(file, "indexed-child", 1);
    }
    puts("V4_LARGE_CHILDREN_OK 16");
}

static void pax_readback(void)
{
    CHECK(info("/mnt/archive/source").st_ino == info("/mnt/archive/sub/alias").st_ino);
    CHECK((info("/mnt/archive/source").st_mode & 0777) == 0640);
    check_file("/mnt/archive/source", "archive-copy\n", 2);
    check_link("/mnt/archive/sub/relative", "../source", 1);
    check_link("/mnt/archive/dangling", "/missing", 1);
    puts("PAX_READBACK_OK");
}

int main(int argc, char **argv)
{
    CHECK(access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    CHECK(argc == 4);
    setbuf(stdout, NULL);
    unsigned group = strtoul(argv[2], NULL, 10), shift = strtoul(argv[3], NULL, 10);
    if (!strcmp(argv[1], "seed"))
        seed_high(group, shift);
    else if (!strcmp(argv[1], "write")) {
        uint64_t before = used_inodes();
        for (unsigned d = 0; d < 5; d++)
            run(d);
        CHECK(used_inodes() == before + 10);
        directories_and_high(group, shift, 1);
        large_children(1);
        puts("V4_NAMESPACE_OK");
    } else if (!strcmp(argv[1], "read") || !strcmp(argv[1], "linux-rw")) {
        int modify = !strcmp(argv[1], "linux-rw");
        readback(modify);
        directories_and_high(group, shift, 0);
        large_children(0);
        pax_readback();
        puts("V4_NAMESPACE_READBACK_OK");
    } else
        errx(1, "seed|write|read|linux-rw");
    return 0;
}
