/* SPDX-License-Identifier: BSD-2-Clause */
/* Grow, then shrink a Linux-created V5 file in the final AG. All
 * phases run in a disposable guest. Separate boot/check boundaries
 * allow independent validation of physical block reclamation. */
#include <err.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define BLOCK_SIZE 4096LL
#define HIGH_OFFSET ((1LL << 44) + 32 * BLOCK_SIZE)
#define RECORD_COUNT 3500
#define KEEP_COUNT 600
#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

static off_t record_offset(unsigned record)
{
    return HIGH_OFFSET + 2 * BLOCK_SIZE * record;
}

static void verify_prefix(int descriptor, unsigned records)
{
    char actual[16], expected[16];
    for (unsigned index = 0; index < records; index++) {
        CHECK(snprintf(expected, sizeof(expected), "%08u", index) == 8);
        CHECK(pread(descriptor, actual, 8, record_offset(index)) == 8);
        CHECK(!memcmp(actual, expected, 8));
        CHECK(pread(descriptor, actual, 4, record_offset(index) - BLOCK_SIZE) == 4);
        CHECK(!memcmp(actual, "\0\0\0\0", 4));
    }
}

static void verify_seed(int descriptor, unsigned count)
{
    unsigned char actual[4096];
    CHECK(count <= sizeof(actual));
    CHECK(pread(descriptor, actual, count, 0) == (ssize_t)count);
    for (unsigned index = 0; index < count; index++)
        CHECK(actual[index] == (index * 13 + 19) % 251);
}

static void check_size(int descriptor, off_t size)
{
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0 && status.st_size == size);
    CHECK((uint64_t)status.st_ino > UINT32_MAX);
    printf("SIZE=%" PRId64 " BLOCKS=%" PRId64 "\n",
        (int64_t)status.st_size, (int64_t)status.st_blocks);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    int descriptor = open("/mnt/last-ag/fragment", O_RDWR);
    CHECK(descriptor >= 0);
    if (!strcmp(argv[1], "grow")) {
        verify_seed(descriptor, 4096);
        for (unsigned index = 0; index < RECORD_COUNT; index++) {
            char tag[16];
            CHECK(snprintf(tag, sizeof(tag), "%08u", index) == 8);
            if (pwrite(descriptor, tag, 8, record_offset(index)) != 8)
                err(1, "extent %u", index);
            if ((index + 1) % 500 == 0)
                printf("CREATED %u\n", index + 1);
        }
        CHECK(fsync(descriptor) == 0);
        verify_prefix(descriptor, RECORD_COUNT);
        check_size(descriptor, record_offset(RECORD_COUNT - 1) + 8);
        puts("GROW_PASS");
    } else if (!strcmp(argv[1], "trim")) {
        verify_prefix(descriptor, RECORD_COUNT);
        CHECK(ftruncate(descriptor, record_offset(KEEP_COUNT - 1) + 8) == 0);
        CHECK(fsync(descriptor) == 0);
        check_size(descriptor, record_offset(KEEP_COUNT - 1) + 8);
        verify_prefix(descriptor, KEEP_COUNT);
        puts("TRIM_601_PASS");
        CHECK(ftruncate(descriptor, 123) == 0);
        CHECK(fsync(descriptor) == 0);
        check_size(descriptor, 123);
        verify_seed(descriptor, 123);
        CHECK(ftruncate(descriptor, 8192) == 0);
        unsigned char zeros[8192];
        CHECK(pread(descriptor, zeros, sizeof(zeros), 0) == sizeof(zeros));
        for (unsigned index = 123; index < sizeof(zeros); index++)
            CHECK(zeros[index] == 0);
        puts("TRIM_INLINE_PASS");
        CHECK(ftruncate(descriptor, 0) == 0);
        CHECK(fsync(descriptor) == 0);
        check_size(descriptor, 0);
        puts("TRIM_ZERO_PASS");
    } else
        errx(1, "unknown mode");
    CHECK(close(descriptor) == 0);
    return 0;
}
