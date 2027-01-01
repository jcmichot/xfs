/* SPDX-License-Identifier: BSD-2-Clause */
/* Starting fixture: Linux populated a full inode chunk and a second
 * chunk with exactly one free inode. Exercise FINOBT omission and
 * reinsertion on a disposable image. */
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

static uint64_t create_empty(const char *path)
{
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    CHECK(descriptor >= 0);
    struct stat status;
    CHECK(fstat(descriptor, &status) == 0 && (uint64_t)status.st_ino > UINT32_MAX);
    CHECK(close(descriptor) == 0);
    printf("INODE=%" PRIu64 "\n", (uint64_t)status.st_ino);
    return status.st_ino;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    CHECK(chdir("/mnt/last-ag") == 0);
    if (!strcmp(argv[1], "claim")) {
        uint64_t number = create_empty("lastfree");
        CHECK((number & 63) == 63);
        puts("CLAIM_PASS");
    } else if (!strcmp(argv[1], "release")) {
        struct stat status;
        CHECK(stat("l000", &status) == 0);
        printf("RELEASE_INODE=%" PRIu64 "\n", (uint64_t)status.st_ino);
        CHECK(unlink("l000") == 0);
        puts("RELEASE_PASS");
    } else if (!strcmp(argv[1], "recycle")) {
        create_empty("recycled");
        CHECK(access("l000", F_OK) == -1);
        CHECK(access("lastfree", F_OK) == 0);
        puts("RECYCLE_PASS");
    } else if (!strcmp(argv[1], "grow")) {
        create_empty("newchunk");
        CHECK(access("recycled", F_OK) == 0);
        puts("GROW_CHUNK_PASS");
    } else
        errx(1, "unknown phase");
    return 0;
}
