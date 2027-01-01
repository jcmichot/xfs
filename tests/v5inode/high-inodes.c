/* SPDX-License-Identifier: BSD-2-Clause */
/* Exercise high-numbered V5 inode creation on a Linux-seeded final AG.
 * This program must only run in a disposable guest. */
#include <err.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)
#define FILE_COUNT 80
#define HIGH_OFFSET ((1LL << 44) + 32 * 4096)

static void
path_for(unsigned index, char *path, size_t capacity)
{
    CHECK(snprintf(path, capacity, "/mnt/last-ag/f%03u-long-name-%s",
        index, "abcdefghijklmnopqrstuvwxyz") < (int)capacity);
}

static void
verify_file(const char *path, unsigned index)
{
    struct stat status;
    char actual[16], expected[16];
    CHECK(snprintf(expected, sizeof(expected), "tag-%04u", index) == 8);
    int descriptor = open(path, O_RDONLY);
    CHECK(descriptor >= 0);
    CHECK(fstat(descriptor, &status) == 0);
    CHECK((uint64_t)status.st_ino > UINT32_MAX);
    CHECK(pread(descriptor, actual, 8, 0) == 8 && !memcmp(actual, expected, 8));
    if (index == 0) {
        CHECK(pread(descriptor, actual, 8, HIGH_OFFSET - 4) == 8);
        CHECK(!memcmp(actual, "\0\0\0\0HIGH", 8));
    }
    CHECK(close(descriptor) == 0);
}

int
main(int argc, char **argv)
{
    char path[128], tag[16];
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    int writing = !strcmp(argv[1], "write");
    CHECK(writing || !strcmp(argv[1], "read"));
    setbuf(stdout, NULL);
    if (writing) {
        for (unsigned index = 0; index < FILE_COUNT; index++) {
            path_for(index, path, sizeof(path));
            CHECK(snprintf(tag, sizeof(tag), "tag-%04u", index) == 8);
            int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (descriptor < 0)
                err(1, "create index %u", index);
            CHECK(write(descriptor, tag, 8) == 8);
            if (!index)
                CHECK(pwrite(descriptor, "HIGH", 4, HIGH_OFFSET) == 4);
            CHECK(fsync(descriptor) == 0);
            CHECK(close(descriptor) == 0);
            verify_file(path, index);
            if (index == 1)
                CHECK(rename(path, "/mnt/last-ag/renamed") == 0);
            if (index == 2)
                CHECK(unlink(path) == 0);
            if ((index + 1) % 10 == 0)
                printf("CREATED %u\n", index + 1);
        }
        CHECK(mkdir("/mnt/last-ag/child", 0700) == 0);
        CHECK(mkdir("/mnt/last-ag/empty", 0700) == 0);
        CHECK(rmdir("/mnt/last-ag/empty") == 0);
        puts("NAMESPACE_OK");
    }
    for (unsigned index = 0; index < FILE_COUNT; index++) {
        path_for(index, path, sizeof(path));
        if (index == 1)
            verify_file("/mnt/last-ag/renamed", index);
        else if (index == 2)
            CHECK(access(path, F_OK) == -1);
        else
            verify_file(path, index);
    }
    struct stat directory, parent;
    CHECK(stat("/mnt/last-ag", &directory) == 0);
    CHECK(stat("/mnt/last-ag/child/..", &parent) == 0);
    CHECK(directory.st_ino == parent.st_ino);
    CHECK((uint64_t)directory.st_ino > UINT32_MAX);
    printf("HIGH_INODE_PASS parent=%" PRIu64 "\n", (uint64_t)directory.st_ino);
    return 0;
}
