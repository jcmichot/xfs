/* SPDX-License-Identifier: BSD-2-Clause */
/* Modify Linux-created files whose inode and data are in the last AG.
 * The same program independently verifies the contents on FreeBSD and Linux. */
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK_SIZE 4096LL
#define HIGH_OFFSET ((1LL << 44) + 32 * BLOCK_SIZE)
#define RECORD_COUNT 600
#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

static void
verify_bytes(int descriptor, off_t offset, const void *expected, size_t length)
{
    unsigned char actual[4096];
    CHECK(length <= sizeof(actual));
    CHECK(pread(descriptor, actual, length, offset) == (ssize_t)length);
    CHECK(!memcmp(actual, expected, length));
}

static off_t
record_offset(unsigned record)
{
    return HIGH_OFFSET + 2 * BLOCK_SIZE * record;
}

static void
verify_seed(int descriptor)
{
    unsigned char original[4096];
    for (unsigned index = 0; index < sizeof(original); index++)
        original[index] = (index * 13 + 19) % 251;
    verify_bytes(descriptor, 0, original, sizeof(original));
}

static void
test_fragment(int writing)
{
    int descriptor = open("fragment", writing ? O_RDWR : O_RDONLY);
    CHECK(descriptor >= 0);
    verify_seed(descriptor);
    if (writing) {
        for (unsigned record = 0; record < RECORD_COUNT; record++) {
            char tag[16];
            CHECK(snprintf(tag, sizeof(tag), "%08u", record) == 8);
            if (pwrite(descriptor, tag, 8, record_offset(record)) != 8)
                err(1, "extent %u", record + 1);
            if ((record + 1) % 100 == 0)
                printf("CREATED %u\n", record + 1);
        }
        CHECK(pwrite(descriptor, "EDIT", 4,
            record_offset(RECORD_COUNT / 2)) == 4);
        CHECK(close(descriptor) == 0);
        descriptor = open("fragment", O_WRONLY | O_APPEND);
        CHECK(descriptor >= 0 && write(descriptor, "END", 3) == 3);
        CHECK(close(descriptor) == 0);
        descriptor = open("fragment", O_RDWR);
        CHECK(descriptor >= 0 && fsync(descriptor) == 0);
    }
    for (unsigned record = 0; record < RECORD_COUNT; record++) {
        char expected[16];
        CHECK(snprintf(expected, sizeof(expected), "%08u", record) == 8);
        if (record == RECORD_COUNT / 2)
            memcpy(expected, "EDIT", 4);
        verify_bytes(descriptor, record_offset(record), expected, 8);
        verify_bytes(descriptor, record_offset(record) - BLOCK_SIZE,
            "\0\0\0\0", 4);
    }
    verify_bytes(descriptor, record_offset(RECORD_COUNT - 1) + 8, "END", 3);
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0);
    CHECK(status.st_size == record_offset(RECORD_COUNT - 1) + 11);
    CHECK(close(descriptor) == 0);
    printf("FRAGMENT_OK %u\n", RECORD_COUNT + 1);
}

static void
test_truncate(int writing)
{
    int descriptor = open("truncate", writing ? O_RDWR : O_RDONLY);
    CHECK(descriptor >= 0);
    verify_seed(descriptor);
    if (writing) {
        for (unsigned record = 1; record <= 40; record++)
            CHECK(pwrite(descriptor, "TEST", 4, 2 * BLOCK_SIZE * record) == 4);
        CHECK(ftruncate(descriptor, 2 * BLOCK_SIZE + 2) == 0);
        CHECK(ftruncate(descriptor, 4 * BLOCK_SIZE) == 0);
        CHECK(fsync(descriptor) == 0);
    }
    verify_bytes(descriptor, BLOCK_SIZE, "\0\0\0\0", 4);
    verify_bytes(descriptor, 2 * BLOCK_SIZE, "TE\0\0", 4);
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0 && status.st_size == 4 * BLOCK_SIZE);
    CHECK(close(descriptor) == 0);
    puts("TRUNCATE_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    CHECK(chdir("/mnt/last-ag") == 0);
    int writing = !strcmp(argv[1], "write");
    CHECK(writing || !strcmp(argv[1], "read"));
    test_fragment(writing);
    test_truncate(writing);
    puts("GEOMETRY_PASS");
    return 0;
}
