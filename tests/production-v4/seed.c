/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Linux-only fixture construction. Run inside the networkless, disposable
 * guest with a newly formatted regular-file-backed virtual disk.
 * Fallocate creates unwritten extents without writing the data blocks.
 */
#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/falloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)
#define BLOCK_SIZE 4096LL
#define FINAL_AG 18
#define INODE_AG_SHIFT 32

static unsigned
allocation_group(const char *path)
{
    struct stat status;
    CHECK(stat(path, &status) == 0);
    return (unsigned)((uint64_t)status.st_ino >> INODE_AG_SHIFT);
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed")) {
        CHECK(argc == 3);
        unsigned holes = (unsigned)strtoul(argv[2], NULL, 10);
        CHECK(holes >= 1 && holes <= 250000);
        /* Directory rotation allows Linux to place a directory in each AG. */
        for (unsigned index = 0; index < 19; index++) {
            char path[64];
            snprintf(path, sizeof(path), "/mnt/d%u", index);
            CHECK(mkdir(path, 0700) == 0);
            printf("DIRECTORY %u AG %u\n", index, allocation_group(path));
        }
        CHECK(allocation_group("/mnt/d18") == FINAL_AG);
        /* Populate old, non-CRC attr2 metadata and the ATTR version flag. */
        CHECK(setxattr("/mnt/d18", "user.fixture", "test", 4, 0) == 0);
        CHECK(removexattr("/mnt/d18", "user.fixture") == 0);
        int descriptor = open("/mnt/d18/anchor", O_RDWR | O_CREAT | O_EXCL, 0600);
        CHECK(descriptor >= 0);
        CHECK(allocation_group("/mnt/d18/anchor") == FINAL_AG);
        /* A fragmented allocation tree can become deep while the actual
         * backing file remains sparse: no application data is written here. */
        CHECK(fallocate(descriptor, 0, 0, 190LL * 1024 * 1024 * 1024) == 0);
        for (unsigned hole = 0; hole < holes; hole++) {
            off_t offset = (4LL * hole + 1) * BLOCK_SIZE;
            off_t length = (1 + hole % 2) * BLOCK_SIZE;
            CHECK(fallocate(descriptor, FALLOC_FL_PUNCH_HOLE |
                FALLOC_FL_KEEP_SIZE, offset, length) == 0);
            if ((hole + 1) % 10000 == 0)
                printf("PUNCHED %u\n", hole + 1);
        }
        CHECK(fsync(descriptor) == 0);
        CHECK(close(descriptor) == 0);
        /* This file has a real data block in the last AG and can be
         * modified without writing directly to an unwritten reservation. */
        descriptor = open("/mnt/d18/payload", O_CREAT | O_EXCL | O_RDWR, 0600);
        CHECK(descriptor >= 0);
        CHECK(allocation_group("/mnt/d18/payload") == FINAL_AG);
        CHECK(write(descriptor, "LINUX", 5) == 5);
        CHECK(fsync(descriptor) == 0 && close(descriptor) == 0);
        puts("SEED_PASS");
    } else if (!strcmp(argv[1], "fill")) {
        CHECK(argc == 4);
        unsigned free_inodes = (unsigned)strtoul(argv[2], NULL, 10);
        uint64_t filler_blocks = strtoull(argv[3], NULL, 10);
        CHECK(free_inodes <= 10000 && filler_blocks <= 2097151);
        for (unsigned index = 0; index < free_inodes; index++) {
            char path[80];
            snprintf(path, sizeof(path), "/mnt/d18/saturation-%05u", index);
            int descriptor = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
            CHECK(descriptor >= 0);
            CHECK(allocation_group(path) == FINAL_AG);
            CHECK(close(descriptor) == 0);
        }
        if (filler_blocks) {
            int descriptor = open("/mnt/d18/anchor", O_RDWR);
            CHECK(descriptor >= 0);
            off_t offset = lseek(descriptor, 0, SEEK_END);
            CHECK(offset > 0 && offset % BLOCK_SIZE == 0);
            CHECK(fallocate(descriptor, 0, offset, filler_blocks * BLOCK_SIZE) == 0);
            CHECK(fsync(descriptor) == 0 && close(descriptor) == 0);
        }
        printf("FILL_PASS inodes %u blocks %" PRIu64 "\n", free_inodes, filler_blocks);
    } else if (!strcmp(argv[1], "punch")) {
        CHECK(argc == 3);
        uint64_t offset_blocks = strtoull(argv[2], NULL, 10);
        CHECK(offset_blocks > 720000);
        int descriptor = open("/mnt/d18/anchor", O_RDWR);
        CHECK(descriptor >= 0);
        CHECK(fallocate(descriptor, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
            offset_blocks * BLOCK_SIZE, 4 * BLOCK_SIZE) == 0);
        CHECK(fsync(descriptor) == 0 && close(descriptor) == 0);
        puts("PUNCH_ALIGNED_PASS");
    } else {
        errx(1, "unknown fixture operation");
    }
    return 0;
}
