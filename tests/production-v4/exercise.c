/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Native FreeBSD/Linux V4 qualification for the exact 20 TB geometry.
 * The guest marker and a regular-file-backed virtual disk are mandatory.
 */
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)
#define BLOCK_SIZE 4096LL
#define HIGH_OFFSET ((1LL << 44) + 32 * BLOCK_SIZE)
#define FINAL_AG 18
#define FILE_COUNT 95

static unsigned
fd_group(int descriptor)
{
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0);
    return (unsigned)((uint64_t)status.st_ino >> 32);
}

static void
read_exact(int descriptor, off_t offset, const void *expected, size_t count)
{
    unsigned char data[3 * BLOCK_SIZE];
    CHECK(count <= sizeof(data));
    CHECK(pread(descriptor, data, count, offset) == (ssize_t)count);
    CHECK(!memcmp(data, expected, count));
}

static void
normal_workload(const char *prefix, int writing)
{
    char path[128], tag[32];
    for (unsigned index = 0; index < FILE_COUNT; index++) {
        snprintf(path, sizeof(path), "/mnt/d18/%s-%03u", prefix, index);
        int descriptor = open(path, writing ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
        if (descriptor < 0)
            err(1, "opening file %s", path);
        CHECK(fd_group(descriptor) == FINAL_AG);
        snprintf(tag, sizeof(tag), "%s-%03u", prefix, index);
        size_t tag_length = strlen(tag);
        if (writing) {
            CHECK(write(descriptor, tag, tag_length) == (ssize_t)tag_length);
            CHECK(pwrite(descriptor, "X", 1, 0) == 1);
            CHECK(pwrite(descriptor, tag, tag_length, 0) == (ssize_t)tag_length);
            if (index == 0) {
                CHECK(pwrite(descriptor, "HIGH", 4, HIGH_OFFSET) == 4);
                CHECK(ftruncate(descriptor, HIGH_OFFSET + 2) == 0);
                CHECK(ftruncate(descriptor, HIGH_OFFSET + 4) == 0);
                read_exact(descriptor, HIGH_OFFSET, "HI\0\0", 4);
                CHECK(pwrite(descriptor, "GH", 2, HIGH_OFFSET + 2) == 2);
                CHECK(lseek(descriptor, 0, SEEK_END) == HIGH_OFFSET + 4);
                CHECK(write(descriptor, "END", 3) == 3);
            }
            CHECK(fsync(descriptor) == 0);
        }
        read_exact(descriptor, 0, tag, tag_length);
        if (!index)
            read_exact(descriptor, HIGH_OFFSET - 4, "\0\0\0\0HIGHEND", 11);
        CHECK(close(descriptor) == 0);
    }
    printf("NORMAL_PASS %s %u files\n", prefix, FILE_COUNT);
}

static void
saturated_workload(const char *prefix, int writing)
{
    char path[128];
    snprintf(path, sizeof(path), "/mnt/d18/%s-fallback", prefix);
    int descriptor = open(path, writing ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
    CHECK(descriptor >= 0);
    unsigned inode_ag = fd_group(descriptor);
    CHECK(inode_ag != FINAL_AG);
    if (writing)
        CHECK(write(descriptor, "FALLBACK", 8) == 8 && fsync(descriptor) == 0);
    read_exact(descriptor, 0, "FALLBACK", 8);
    CHECK(close(descriptor) == 0);
    printf("CROSS_AG_INODE %s %u\n", prefix, inode_ag);
    /* Existing inode in AG18: a contiguous three-block allocation
     * cannot fit in any final-AG free extent of at most two blocks. */
    descriptor = open("/mnt/d18/payload", writing ? O_RDWR : O_RDONLY);
    CHECK(descriptor >= 0 && fd_group(descriptor) == FINAL_AG);
    read_exact(descriptor, 0, "LINUX", 5);
    unsigned char data[3 * BLOCK_SIZE];
    memset(data, prefix[0], sizeof(data));
    off_t offset = (!strcmp(prefix, "a14") ? 16 :
        !strcmp(prefix, "a15") ? 32 :
        !strcmp(prefix, "b14") ? 96 : 112) * BLOCK_SIZE;
    if (writing) {
        CHECK(pwrite(descriptor, data, sizeof(data), offset) == sizeof(data));
        CHECK(fsync(descriptor) == 0);
    }
    read_exact(descriptor, offset, data, sizeof(data));
    CHECK(close(descriptor) == 0);
    printf("CROSS_AG_DATA %s\n", prefix);
}

/*
 * Exactly one aligned four-block range is free in the otherwise highly
 * fragmented and inode-exhausted final AG. All 64 inodes must be allocated
 * from that range, rather than silently reverting to AG0.
 */
static void
aligned_chunk_workload(const char *prefix, int writing)
{
    char path[128];
    uint64_t first_inode = 0;
    for (unsigned index = 0; index < 64; index++) {
        snprintf(path, sizeof(path), "/mnt/d18/fit-%s-%03u", prefix, index);
        int descriptor = open(path, writing ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
        CHECK(descriptor >= 0);
        struct stat status;
        CHECK(fstat(descriptor, &status) == 0 && status.st_size == 0);
        CHECK(fd_group(descriptor) == FINAL_AG);
        if (!index)
            first_inode = status.st_ino;
        CHECK((uint64_t)status.st_ino == first_inode + index);
        CHECK(close(descriptor) == 0);
    }
    printf("ALIGNED_CHUNK_PASS %s first=%" PRIu64 " count=64\n", prefix, first_inode);
}

/*
 * The fault module stops after a durable COMMIT but before home writes.
 * Linux later replays the same disposable image and checks the data.
 */
static void
fault_workload(const char *prefix, int writing)
{
    int descriptor = open("/mnt/d18/payload", writing ? O_RDWR : O_RDONLY);
    CHECK(descriptor >= 0 && fd_group(descriptor) == FINAL_AG);
    off_t offset = (!strcmp(prefix, "a14") ? 64 :
        !strcmp(prefix, "a15") ? 80 :
        !strcmp(prefix, "b14") ? 128 : 144) * BLOCK_SIZE;
    unsigned char data[3 * BLOCK_SIZE];
    memset(data, prefix[2], sizeof(data));
    if (writing) {
        errno = 0;
        CHECK(pwrite(descriptor, data, sizeof(data), offset) == -1 && errno == EIO);
        puts("EXPECTED_COMMIT_STOP");
    } else {
        read_exact(descriptor, offset, data, sizeof(data));
        printf("FAULT_REPLAY_PASS %s\n", prefix);
    }
    int close_result = close(descriptor);
    /* An injected failure marks the mount failed, so close can report
     * the same EIO. It must not be mistaken for a second fault. */
    CHECK(close_result == 0 || (writing && errno == EIO));
}

/* Repeated allocations and releases rotate the actual large on-disk
 * journal. This is a correctness workload, not a timing benchmark. */
static void
wrap_workload(const char *prefix, int writing)
{
    char path[128];
    snprintf(path, sizeof(path), "/mnt/d18/wrap-%s", prefix);
    int descriptor = open(path, writing ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
    CHECK(descriptor >= 0);
    if (writing) {
        unsigned char data[BLOCK_SIZE];
        memset(data, 0x5a, sizeof(data));
        for (unsigned index = 0; index < 90000; index++) {
            CHECK(pwrite(descriptor, data, sizeof(data), 0) == sizeof(data));
            CHECK(ftruncate(descriptor, 0) == 0);
            if ((index + 1) % 5000 == 0)
                printf("WRAP_ITERATIONS %u\n", index + 1);
        }
        CHECK(fsync(descriptor) == 0);
    }
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0 && status.st_size == 0);
    CHECK(close(descriptor) == 0);
    printf("WRAP_PASS %s\n", prefix);
}

int main(int argc, char **argv)
{
    CHECK(argc == 4 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    int writing = !strcmp(argv[3], "write");
    CHECK(writing || !strcmp(argv[3], "read"));
    if (!strcmp(argv[1], "normal"))
        normal_workload(argv[2], writing);
    else if (!strcmp(argv[1], "saturated"))
        saturated_workload(argv[2], writing);
    else if (!strcmp(argv[1], "aligned"))
        aligned_chunk_workload(argv[2], writing);
    else if (!strcmp(argv[1], "fault"))
        fault_workload(argv[2], writing);
    else if (!strcmp(argv[1], "wrap"))
        wrap_workload(argv[2], writing);
    else
        errx(1, "unknown workload");
    return 0;
}
