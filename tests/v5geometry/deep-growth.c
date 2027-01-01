/* SPDX-License-Identifier: BSD-2-Clause */
/* Grow the validated 601-extent file through promotion of its inode root.
 * Works only in a disposable guest, on the post-geometry test clone. */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK_SIZE 4096LL
#define HIGH_OFFSET ((1LL << 44) + 32 * BLOCK_SIZE)
#define OLD_COUNT 600
#define NEW_COUNT 3500
#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

static off_t
record_offset(unsigned record)
{
    return HIGH_OFFSET + 2 * BLOCK_SIZE * record;
}

static void
verify_bytes(int descriptor, off_t offset, const void *expected, size_t length)
{
    unsigned char actual[4096];
    CHECK(length <= sizeof(actual));
    CHECK(pread(descriptor, actual, length, offset) == (ssize_t)length);
    CHECK(!memcmp(actual, expected, length));
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    int writing = !strcmp(argv[1], "write");
    CHECK(writing || !strcmp(argv[1], "read"));
    int descriptor = open("/mnt/last-ag/fragment", writing ? O_RDWR : O_RDONLY);
    CHECK(descriptor >= 0);
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0);
    if (writing) {
        CHECK(status.st_size == record_offset(OLD_COUNT - 1) + 11);
        for (unsigned record = OLD_COUNT; record < NEW_COUNT; record++) {
            char tag[16];
            CHECK(snprintf(tag, sizeof(tag), "%08u", record) == 8);
            if (pwrite(descriptor, tag, 8, record_offset(record)) != 8)
                err(1, "extent %u", record + 1);
            if ((record + 1) % 500 == 0)
                printf("CREATED %u\n", record + 1);
        }
        CHECK(close(descriptor) == 0);
        descriptor = open("/mnt/last-ag/fragment", O_WRONLY | O_APPEND);
        CHECK(descriptor >= 0 && write(descriptor, "END", 3) == 3);
        CHECK(close(descriptor) == 0);
        descriptor = open("/mnt/last-ag/fragment", O_RDWR);
        CHECK(descriptor >= 0 && fsync(descriptor) == 0);
    }
    unsigned char initial[4096];
    for (unsigned index = 0; index < sizeof(initial); index++)
        initial[index] = (index * 13 + 19) % 251;
    verify_bytes(descriptor, 0, initial, sizeof(initial));
    for (unsigned record = 0; record < NEW_COUNT; record++) {
        char expected[16];
        CHECK(snprintf(expected, sizeof(expected), "%08u", record) == 8);
        if (record == OLD_COUNT / 2)
            memcpy(expected, "EDIT", 4);
        verify_bytes(descriptor, record_offset(record), expected, 8);
        verify_bytes(descriptor, record_offset(record) - BLOCK_SIZE,
            "\0\0\0\0", 4);
    }
    verify_bytes(descriptor, record_offset(OLD_COUNT - 1) + 8, "END", 3);
    verify_bytes(descriptor, record_offset(NEW_COUNT - 1) + 8, "END", 3);
    CHECK(fstat(descriptor, &status) == 0);
    CHECK(status.st_size == record_offset(NEW_COUNT - 1) + 11);
    CHECK(close(descriptor) == 0);
    printf("DEEP_PASS %u\n", NEW_COUNT + 1);
    return 0;
}
