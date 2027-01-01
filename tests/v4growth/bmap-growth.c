/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Run only inside an isolated guest with a fresh disposable XFS image.
 * The file has separated one-block extents with logical offsets beyond
 * 16 TiB. Enough writes promote the inode BMAP root. Read every record
 * and every intervening hole; also insert before the old first key.
 */
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK_SIZE 4096LL
#define HIGH_OFFSET ((1LL << 44) + 32 * BLOCK_SIZE)
#define CHECK(condition) do { \
    if (!(condition)) err(1, "line %d: %s", __LINE__, #condition); \
} while (0)

static void
verify_bytes(int descriptor, off_t offset, const void *expected, size_t length)
{
    unsigned char actual[32];
    CHECK(length <= sizeof(actual));
    CHECK(pread(descriptor, actual, length, offset) == (ssize_t)length);
    CHECK(!memcmp(actual, expected, length));
}

static off_t
record_offset(unsigned record)
{
    return HIGH_OFFSET + 2 * BLOCK_SIZE * record;
}

int
main(int argc, char **argv)
{
    CHECK(argc == 4 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    puts("BMAP_TEST_START");
    unsigned count = (unsigned)atoi(argv[3]);
    CHECK(count >= 4700 && count <= 40000);
    int writing = !strcmp(argv[2], "write");
    CHECK(writing || !strcmp(argv[2], "read"));
    printf("BMAP_TEST %s %s %u\n", argv[1], argv[2], count);
    CHECK(chdir(argv[1]) == 0);
    puts("BMAP_CHDIR_OK");
    int descriptor = open("growth-bmap", writing ?
        O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
    CHECK(descriptor >= 0);
    puts("BMAP_OPEN_OK");
    if (writing) {
        for (unsigned record = 0; record < count; record++) {
            char tag[16];
            int length = snprintf(tag, sizeof(tag), "%08u", record);
            CHECK(length == 8);
            if (pwrite(descriptor, tag, length, record_offset(record)) != length)
                err(1, "write record %u", record);
            if ((record + 1) % 1000 == 0)
                printf("CREATED %u\n", record + 1);
        }
        /* This changes the first separator at every level of the tree. */
        CHECK(pwrite(descriptor, "FIRST", 5, 0) == 5);
        CHECK(pwrite(descriptor, "EDIT", 4, record_offset(count / 2)) == 4);
        CHECK(close(descriptor) == 0);
        descriptor = open("growth-bmap", O_WRONLY | O_APPEND);
        CHECK(descriptor >= 0 && write(descriptor, "END", 3) == 3);
        CHECK(close(descriptor) == 0);
        descriptor = open("growth-bmap", O_RDWR);
        CHECK(descriptor >= 0);
        off_t end = record_offset(count - 1) + 11;
        CHECK(ftruncate(descriptor, end - 2) == 0);
        CHECK(ftruncate(descriptor, end) == 0);
        CHECK(fsync(descriptor) == 0);
    }
    verify_bytes(descriptor, 0, "FIRST", 5);
    verify_bytes(descriptor, BLOCK_SIZE, "\0\0\0\0", 4);
    for (unsigned record = 0; record < count; record++) {
        char expected[16];
        CHECK(snprintf(expected, sizeof(expected), "%08u", record) == 8);
        if (record == count / 2)
            memcpy(expected, "EDIT", 4);
        verify_bytes(descriptor, record_offset(record), expected, 8);
        if (record + 1 < count)
            verify_bytes(descriptor, record_offset(record) + BLOCK_SIZE,
                "\0\0\0\0", 4);
    }
    verify_bytes(descriptor, record_offset(count - 1) + 8, "E\0\0", 3);
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0);
    CHECK(status.st_size == record_offset(count - 1) + 11);
    CHECK(close(descriptor) == 0);
    printf("BMAP_GROWTH_OK %u\n", count);
    return 0;
}
