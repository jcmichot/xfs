/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Test the AGI orphan chain, close-order independence, descriptor metadata
 * and recovery. All paths refer to the sole disposable guest filesystem.
 */
#define _POSIX_C_SOURCE 200809L
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, \
            #condition, strerror(errno)); \
        exit(1); \
    } \
} while (0)
#define LENGTH (1024 * 1024)
#define ENTRIES 260
#define SURVIVOR "/mnt/orphan-survivor"
#define VICTIM "/mnt/orphan-crash"

static struct stat descriptor_info(int fd)
{
    struct stat info;
    CHECK(fstat(fd, &info) == 0);
    return info;
}

static int create_file(const char *path)
{
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0);
    return fd;
}

static void expect_absent(const char *path)
{
    errno = 0;
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);
}

static void write_payload(int fd, char marker)
{
    CHECK(pwrite(fd, &marker, 1, 0) == 1);
    CHECK(pwrite(fd, &marker, 1, LENGTH) == 1);
    CHECK(fsync(fd) == 0);
}

static void verify_payload(int fd, char marker)
{
    char bytes[2] = {0, 0};
    CHECK(pread(fd, bytes, 1, 0) == 1 && bytes[0] == marker);
    CHECK(pread(fd, bytes, 1, LENGTH / 2) == 1 && bytes[0] == 0);
    CHECK(pread(fd, bytes + 1, 1, LENGTH) == 1 && bytes[1] == marker);
}

static void entry_name(char *name, size_t length, int index)
{
    CHECK(snprintf(name, length, "/mnt/orphan-chain/p%03d", index) > 0);
}

static void chain(unsigned inode_shift)
{
    uint64_t numbers[ENTRIES];
    int selected[3] = {-1, -1, -1};
    char name[64];
    CHECK(mkdir("/mnt/orphan-chain", 0700) == 0);
    for (int i = 0; i < ENTRIES; i++) {
        entry_name(name, sizeof(name), i);
        int fd = create_file(name);
        numbers[i] = descriptor_info(fd).st_ino;
        CHECK(close(fd) == 0);
    }
    /* XFS chooses the bucket using the AG-relative inode modulo 64.
     * Find a collision using real inode numbers, not assumed allocation. */
    for (int i = 0; i < ENTRIES && selected[2] == -1; i++) {
        int count = 1;
        selected[0] = i;
        for (int j = i + 1; j < ENTRIES && count < 3; j++) {
            if ((numbers[i] >> inode_shift) == (numbers[j] >> inode_shift) &&
                numbers[i] % 64 == numbers[j] % 64)
                selected[count++] = j;
        }
    }
    CHECK(selected[2] >= 0);
    printf("ORPHAN_CHAIN AG=%" PRIu64 " bucket=%" PRIu64
        " inodes=%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
        numbers[selected[0]] >> inode_shift, numbers[selected[0]] % 64,
        numbers[selected[0]], numbers[selected[1]], numbers[selected[2]]);
    int descriptors[3];
    for (int i = 0; i < 3; i++) {
        entry_name(name, sizeof(name), selected[i]);
        descriptors[i] = open(name, O_RDWR);
        CHECK(descriptors[i] >= 0);
        write_payload(descriptors[i], (char)('A' + i));
        CHECK(unlink(name) == 0);
        expect_absent(name);
        CHECK(descriptor_info(descriptors[i]).st_nlink == 0);
    }
    /* Close the middle first, so the previous inode's persistent
     * next pointer must be changed, without destroying its live vnode. */
    CHECK(close(descriptors[1]) == 0);
    verify_payload(descriptors[2], 'C');
    CHECK(fchmod(descriptors[2], 0640) == 0);
    CHECK((descriptor_info(descriptors[2]).st_mode & 0777) == 0640);
    const struct timespec stamps[2] = {{1700000000, 0}, {1700000001, 0}};
    CHECK(futimens(descriptors[2], stamps) == 0);
    CHECK(descriptor_info(descriptors[2]).st_mtime == 1700000001);
    CHECK(ftruncate(descriptors[2], 1) == 0);
    write_payload(descriptors[2], 'Z');
    verify_payload(descriptors[2], 'Z');
    CHECK(close(descriptors[0]) == 0); /* now remove the tail */
    verify_payload(descriptors[2], 'Z');
    CHECK(close(descriptors[2]) == 0); /* then remove the head */
    for (int i = 0; i < ENTRIES; i++) {
        if (i == selected[0] || i == selected[1] || i == selected[2])
            continue;
        entry_name(name, sizeof(name), i);
        CHECK(unlink(name) == 0);
    }
    CHECK(rmdir("/mnt/orphan-chain") == 0);
    puts("ORPHAN_CHAIN_OK");
}

static void mapping(void)
{
    const char *path = "/mnt/orphan-mapped";
    int fd = create_file(path);
    write_payload(fd, 'M');
    char *map = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(map != MAP_FAILED);
    CHECK(close(fd) == 0);
    CHECK(unlink(path) == 0);
    expect_absent(path);
    CHECK(map[0] == 'M');
    CHECK(munmap(map, 4096) == 0);
    puts("ORPHAN_MMAP_OK");
}

static void cross_rename(void)
{
    CHECK(mkdir("/mnt/orphan-a", 0700) == 0);
    CHECK(mkdir("/mnt/orphan-b", 0700) == 0);
    const char *source = "/mnt/orphan-a/source", *target = "/mnt/orphan-b/target";
    int old = create_file(target), fresh = create_file(source);
    write_payload(old, 'O');
    write_payload(fresh, 'N');
    CHECK(close(fresh) == 0);
    CHECK(rename(source, target) == 0);
    CHECK(descriptor_info(old).st_nlink == 0);
    verify_payload(old, 'O');
    fresh = open(target, O_RDONLY);
    CHECK(fresh >= 0);
    verify_payload(fresh, 'N');
    CHECK(close(fresh) == 0 && close(old) == 0);
    CHECK(unlink(target) == 0);
    CHECK(rmdir("/mnt/orphan-a") == 0 && rmdir("/mnt/orphan-b") == 0);
    puts("ORPHAN_CROSS_RENAME_OK");
}

static void prepare(void)
{
    int fd = create_file(SURVIVOR);
    write_payload(fd, 'S');
    CHECK(close(fd) == 0);
    fd = create_file(VICTIM);
    write_payload(fd, 'X');
    CHECK(close(fd) == 0);
}

static void interrupt_after_commit(void)
{
    int fd = open(VICTIM, O_RDWR);
    CHECK(fd >= 0);
    errno = 0;
    CHECK(unlink(VICTIM) == -1 && errno == EIO);
    /* The fault deliberately marks the mount failed. close may report
     * its deferred EIO as well; it must not block journal recovery. */
    int status = close(fd);
    CHECK(status == 0 || (status == -1 && errno == EIO));
    puts("ORPHAN_COMMIT_STOP");
}

static void dirty(void)
{
    int fd = open(VICTIM, O_RDWR);
    CHECK(fd >= 0);
    CHECK(unlink(VICTIM) == 0);
    CHECK(descriptor_info(fd).st_nlink == 0);
    write_payload(fd, 'D');
    verify_payload(fd, 'D');
    printf("ORPHAN_DIRTY_READY inode=%" PRIu64 "\n",
        (uint64_t)descriptor_info(fd).st_ino);
    CHECK(fflush(stdout) == 0);
    for (;;)
        pause();
}

static void recovered(void)
{
    expect_absent(VICTIM);
    int fd = open(SURVIVOR, O_RDONLY);
    CHECK(fd >= 0);
    verify_payload(fd, 'S');
    CHECK(close(fd) == 0);
    puts("ORPHAN_RECOVERY_OK");
}

/*
 * Exercise a genuine BMAP fork above 16 TiB on a Linux-created V4 volume.
 * Forty-eight disjoint logical blocks cannot fit into either tested
 * inline inode fork. The preserved marker proves the high offset survives
 * an independent Linux mount while the orphan inode is returned.
 */
static void high_orphan(unsigned allocation_group, unsigned inode_shift,
    int read_only)
{
    char directory[64];
    CHECK(snprintf(directory, sizeof(directory), "/mnt/d%u", allocation_group) > 0);
    CHECK(chdir(directory) == 0);
    const off_t high_offset = (off_t)INT64_C(1) << 44;
    const unsigned extents = 48;
    if (!read_only) {
        int fd = create_file("orphan-high");
        uint64_t inode = descriptor_info(fd).st_ino;
        CHECK(inode >> inode_shift == allocation_group);
        for (unsigned index = 0; index < extents; index++) {
            char marker = (char)(index + 1);
            off_t offset = high_offset + (off_t)index * 8192;
            CHECK(pwrite(fd, &marker, 1, offset) == 1);
        }
        CHECK(fsync(fd) == 0);
        printf("HIGH_ORPHAN inode=%" PRIu64 " AG=%u extents=%u offset=%jd\n",
            inode, allocation_group, extents, (intmax_t)high_offset);
        CHECK(unlink("orphan-high") == 0);
        CHECK(descriptor_info(fd).st_nlink == 0);
        for (unsigned index = 0; index < extents; index++) {
            char marker = 0;
            off_t offset = high_offset + (off_t)index * 8192;
            CHECK(pread(fd, &marker, 1, offset) == 1 && marker == (char)(index + 1));
        }
        CHECK(pwrite(fd, "LAST", 4, high_offset + extents * 8192) == 4);
        CHECK(fsync(fd) == 0 && close(fd) == 0);
        int survivor = create_file("orphan-high-marker");
        CHECK(descriptor_info(survivor).st_ino >> inode_shift == allocation_group);
        CHECK(pwrite(survivor, "HIGH", 4, high_offset + 33) == 4);
        CHECK(fsync(survivor) == 0 && close(survivor) == 0);
    }
    expect_absent("orphan-high");
    int survivor = open("orphan-high-marker", O_RDONLY);
    CHECK(survivor >= 0);
    struct stat info = descriptor_info(survivor);
    CHECK((uint64_t)info.st_ino >> inode_shift == allocation_group);
    CHECK(info.st_size == high_offset + 37);
    char bytes[4];
    CHECK(pread(survivor, bytes, 4, high_offset + 33) == 4 &&
        memcmp(bytes, "HIGH", 4) == 0);
    CHECK(close(survivor) == 0);
    puts("ORPHAN_HIGH_OK");
}

/* These two files are created by Linux in the dev14.6 seed: a single
 * BMAP leaf (64 extents) and multiple external leaves (520 extents). */
static void linux_bmap(int read_only)
{
    const char *names[] = {"/mnt/a/single-leaf", "/mnt/a/multi-leaf"};
    const unsigned records[] = {64, 520};
    for (unsigned index = 0; index < 2; index++) {
        if (!read_only) {
            int fd = open(names[index], O_RDWR);
            CHECK(fd >= 0);
            CHECK(unlink(names[index]) == 0);
            CHECK(descriptor_info(fd).st_nlink == 0);
            char byte = 0;
            off_t offset = (off_t)(records[index] - 1) * LENGTH;
            CHECK(pread(fd, &byte, 1, offset) == 1 && byte == 0x79);
            CHECK(pwrite(fd, "B", 1, offset) == 1);
            CHECK(fsync(fd) == 0);
            CHECK(pread(fd, &byte, 1, offset) == 1 && byte == 'B');
            CHECK(close(fd) == 0);
            printf("ORPHAN_LINUX_BMAP_RETIRED extents=%u\n", records[index]);
        }
        expect_absent(names[index]);
    }
    int survivor = open("/mnt/a/alias", O_RDONLY);
    CHECK(survivor >= 0 && descriptor_info(survivor).st_nlink == 2);
    char byte = 0;
    CHECK(pread(survivor, &byte, 1, 31 * LENGTH) == 1 && byte == 0x79);
    CHECK(close(survivor) == 0);
    puts("ORPHAN_LINUX_BMAP_OK");
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    if (!strcmp(argv[1], "normal")) {
        CHECK(argc == 3);
        chain((unsigned)strtoul(argv[2], NULL, 10));
        mapping();
        cross_rename();
    } else if (!strcmp(argv[1], "high") || !strcmp(argv[1], "high-read")) {
        CHECK(argc == 4);
        high_orphan((unsigned)strtoul(argv[2], NULL, 10),
            (unsigned)strtoul(argv[3], NULL, 10), !strcmp(argv[1], "high-read"));
    } else if (!strcmp(argv[1], "bmap") || !strcmp(argv[1], "bmap-read"))
        linux_bmap(!strcmp(argv[1], "bmap-read"));
    else if (!strcmp(argv[1], "prepare"))
        prepare();
    else if (!strcmp(argv[1], "dirty"))
        dirty();
    else if (!strcmp(argv[1], "commit"))
        interrupt_after_commit();
    else if (!strcmp(argv[1], "recovered"))
        recovered();
    else
        CHECK(0);
    return 0;
}
