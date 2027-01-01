/* SPDX-License-Identifier: BSD-2-Clause */
/* Large V4 right-edge contraction. Only run in an isolated test guest. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <sys/stat.h>
#include <sys/types.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK 4096LL
#define HIGH (1LL << 44)
#define STRIDE (2 * BLOCK)
#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

static void
check_bytes(int fd, off_t offset, const void *expected, size_t length)
{
    char actual[64];
    CHECK(length <= sizeof(actual));
    CHECK(pread(fd, actual, length, offset) == (ssize_t)length);
    if (memcmp(actual, expected, length))
        errx(1, "wrong bytes at %jd", (intmax_t)offset);
}

static void
record(char *data, unsigned index)
{
    CHECK(snprintf(data, 12, "D%08u", index) == 9);
}

static void
report(int fd, const char *label)
{
    struct stat status;
    CHECK(fstat(fd, &status) == 0);
    printf("%s size=%jd blocks512=%jd inode=%ju\n", label,
        (intmax_t)status.st_size, (intmax_t)status.st_blocks, (uintmax_t)status.st_ino);
}

static void
seed(unsigned group, unsigned shift_count, unsigned records)
{
    char directory[32], data[12];
    for (unsigned index = 0; index <= group; index++) {
        CHECK(snprintf(directory, sizeof(directory), "/mnt/d%u", index) > 0);
        CHECK(mkdir(directory, 0700) == 0);
    }
    CHECK(chdir(directory) == 0);
    int fd = open("fragment", O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0);
    struct stat status;
    CHECK(fstat(fd, &status) == 0 && ((uint64_t)status.st_ino >> shift_count) == group);
    CHECK(pwrite(fd, "HEAD", 4, 0) == 4);
    for (unsigned index = 0; index < records; index++) {
        record(data, index);
        CHECK(pwrite(fd, data, 9, HIGH + index * STRIDE) == 9);
        if ((index + 1) % 10000 == 0)
            printf("SEEDED %u\n", index + 1);
    }
    CHECK(fsync(fd) == 0);
    report(fd, "SEED_FRAGMENT");
    CHECK(close(fd) == 0);
#ifdef __linux__
    fd = open("preallocate", O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0 && write(fd, "HEAD", 4) == 4);
    /* Keep a multi-block unwritten range beyond EOF. */
    CHECK(fallocate(fd, 1, 16 * BLOCK, 64 * BLOCK) == 0);
    CHECK(fsync(fd) == 0);
    report(fd, "SEED_PREALLOC");
    CHECK(close(fd) == 0);
#endif
}

static void
verify_records(int fd, unsigned count, int partial, unsigned sample_limit)
{
    char data[12], zero[32] = {0};
    check_bytes(fd, 0, "HEAD", 4);
    unsigned samples = sample_limit && count > sample_limit ? sample_limit : count;
    for (unsigned sample = 0; sample < samples; sample++) {
        unsigned index = samples == count ? sample :
            (unsigned)((uint64_t)sample * (count - 1) / (samples - 1));
        record(data, index);
        size_t length = partial && index + 1 == count ? 3 : 9;
        check_bytes(fd, HIGH + index * STRIDE, data, length);
        check_bytes(fd, HIGH + index * STRIDE - BLOCK, zero, sizeof(zero));
    }
}

static void
verify_prefix(int fd, unsigned count, int partial)
{
    verify_records(fd, count, partial, 0);
}

static void
trim_prealloc(void)
{
    int fd = open("preallocate", O_RDWR);
    struct stat before, after;
    char zero[32] = {0};
    CHECK(fd >= 0 && fstat(fd, &before) == 0);
    CHECK(ftruncate(fd, 20 * BLOCK) == 0);
    CHECK(fstat(fd, &after) == 0 && after.st_blocks == before.st_blocks);
    check_bytes(fd, 16 * BLOCK + 17, zero, sizeof(zero));
    CHECK(pwrite(fd, "DATA", 4, 16 * BLOCK + 17) == 4);
    check_bytes(fd, 16 * BLOCK + 17, "DATA", 4);
    CHECK(ftruncate(fd, 0) == 0 && fsync(fd) == 0);
    CHECK(fstat(fd, &after) == 0 && after.st_blocks == 0 && after.st_size == 0);
    report(fd, "PREALLOC_EMPTY");
    CHECK(close(fd) == 0);
}

int main(int argc, char **argv)
{
    CHECK(argc >= 4 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    const char *mode = argv[1];
    unsigned group = strtoul(argv[2], NULL, 10), shift_count = strtoul(argv[3], NULL, 10);
    CHECK(group < 100 && shift_count <= 32);
    unsigned original = argc > 4 ? strtoul(argv[4], NULL, 10) : 0;
    if (!strcmp(mode, "seed")) {
        CHECK(original > 0 && original <= 100000);
        seed(group, shift_count, original);
        puts("TRIM_SEED_PASS");
        return 0;
    }
    char directory[32];
    CHECK(snprintf(directory, sizeof(directory), "/mnt/d%u", group) > 0);
    CHECK(chdir(directory) == 0);
    int read_only = !strcmp(mode, "verify") || !strcmp(mode, "empty");
    int fd = open("fragment", read_only ? O_RDONLY : O_RDWR);
    CHECK(fd >= 0);
    struct stat status;
    CHECK(fstat(fd, &status) == 0 && ((uint64_t)status.st_ino >> shift_count) == group);
    if (!strcmp(mode, "stage") || !strcmp(mode, "stage-sample")) {
        CHECK(original > 0 && argc == 6);
        unsigned remaining = strtoul(argv[5], NULL, 10);
        CHECK(remaining > 0 && remaining < original);
        bool sample = !strcmp(mode, "stage-sample");
        verify_records(fd, original, status.st_size == HIGH + (original - 1) * STRIDE + 3,
            sample ? 1024 : 0);
        printf("ORIGINAL_VERIFY_%s %u\n", sample ? "SAMPLE" : "FULL", sample && original > 1024 ? 1024 : original);
        CHECK(ftruncate(fd, HIGH + (remaining - 1) * STRIDE + 3) == 0);
        CHECK(fsync(fd) == 0);
        verify_prefix(fd, remaining, 1);
        CHECK(fstat(fd, &status) == 0 && status.st_size == HIGH + (remaining - 1) * STRIDE + 3);
        report(fd, "TRIM_STAGE");
    } else if (!strcmp(mode, "verify")) {
        CHECK(original > 0 && status.st_size == HIGH + (original - 1) * STRIDE + 3);
        verify_prefix(fd, original, 1);
        report(fd, "VERIFY_STAGE");
    } else if (!strcmp(mode, "finish")) {
        CHECK(original > 0 && status.st_size == HIGH + (original - 1) * STRIDE + 3);
        verify_prefix(fd, original, 1);
        CHECK(ftruncate(fd, HIGH + 3) == 0);
        verify_prefix(fd, 1, 1);
        CHECK(ftruncate(fd, HIGH + 27) == 0);
        char zero[24] = {0};
        check_bytes(fd, HIGH + 3, zero, sizeof(zero));
        CHECK(ftruncate(fd, 123) == 0);
        check_bytes(fd, 0, "HEAD", 4);
        CHECK(ftruncate(fd, 8192) == 0);
        check_bytes(fd, 123, zero, sizeof(zero));
        CHECK(ftruncate(fd, 0) == 0 && fsync(fd) == 0);
        CHECK(fstat(fd, &status) == 0 && status.st_size == 0 && status.st_blocks == 0);
        report(fd, "TRIM_EMPTY");
        trim_prealloc();
    } else if (!strcmp(mode, "empty")) {
        CHECK(status.st_size == 0 && status.st_blocks == 0);
        CHECK(stat("preallocate", &status) == 0 && status.st_size == 0 && status.st_blocks == 0);
        report(fd, "VERIFY_EMPTY");
    } else if (!strcmp(mode, "fault")) {
        CHECK(original > 0);
        CHECK(ftruncate(fd, HIGH + (original - 1) * STRIDE + 3) == -1 && errno == EIO);
        puts("EXPECTED_COMMIT_STOP");
        /* The fault leaves the mount failed, so close can also report EIO. */
        int close_result = close(fd);
        CHECK(close_result == 0 || (close_result == -1 && errno == EIO));
        puts("TRIM_PASS");
        return 0;
    } else
        errx(1, "unknown mode");
    CHECK(close(fd) == 0);
    puts("TRIM_PASS");
    return 0;
}
