/* SPDX-License-Identifier: BSD-2-Clause */
/* Exercise both reverse directory format transitions, without editing
 * the on-disk image directly. Every regular file has distinct data. */
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INITIAL_COUNT 180U
#define BLOCK_COUNT 32U
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #condition, strerror(errno)); \
    exit(1); } } while (0)

static void
path_for(char *path, size_t capacity, unsigned index)
{
    CHECK(snprintf(path, capacity,
        "/mnt/shrink/entry-%04u-abcdefghijklmnopqrstuvwxyz-ABCDEFGHIJKLMNOPQRSTUVWXYZ",
        index) < (int)capacity);
}

static struct stat
status(void)
{
    struct stat result;
    CHECK(stat("/mnt/shrink", &result) == 0);
    printf("SHRINK_DIRECTORY size=%jd blocks=%jd inode=%ju\n",
        (intmax_t)result.st_size, (intmax_t)result.st_blocks,
        (uintmax_t)result.st_ino);
    return result;
}

static void
create(unsigned index)
{
    char path[128], content[64];
    path_for(path, sizeof(path), index);
    int descriptor = open(path, O_CREAT | O_EXCL | O_WRONLY, 0640);
    CHECK(descriptor >= 0);
    unsigned length = (unsigned)snprintf(content, sizeof(content), "payload-%04u", index);
    CHECK(write(descriptor, content, length) == (ssize_t)length);
    CHECK(close(descriptor) == 0);
}

static void
verify(unsigned count, int blocks)
{
    unsigned entries = 0;
    DIR *directory = opendir("/mnt/shrink");
    CHECK(directory != NULL);
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            entries++;
    }
    CHECK(!errno && closedir(directory) == 0 && entries == count);
    for (unsigned index = 0; index < INITIAL_COUNT; index++) {
        char path[128], expected[64], actual[64];
        path_for(path, sizeof(path), index);
        int descriptor = open(path, O_RDONLY);
        if (index >= count) {
            CHECK(descriptor == -1 && errno == ENOENT);
            continue;
        }
        CHECK(descriptor >= 0);
        unsigned length = (unsigned)snprintf(expected, sizeof(expected), "payload-%04u", index);
        CHECK(read(descriptor, actual, sizeof(actual)) == (ssize_t)length);
        CHECK(!memcmp(expected, actual, length));
        CHECK(close(descriptor) == 0);
    }
    struct stat result = status();
    if (blocks >= 0)
        CHECK(result.st_blocks == blocks);
    printf("SHRINK_VERIFY_OK entries=%u\n", count);
}

static void
erase(unsigned from, unsigned to)
{
    for (unsigned index = from; index > to;) {
        char path[128];
        path_for(path, sizeof(path), --index);
        CHECK(unlink(path) == 0);
    }
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    if (!strcmp(argv[1], "seed")) {
        CHECK(mkdir("/mnt/shrink", 0755) == 0);
        for (unsigned index = 0; index < INITIAL_COUNT; index++)
            create(index);
        CHECK(status().st_blocks > 8);
    } else if (!strcmp(argv[1], "block")) {
        erase(INITIAL_COUNT, BLOCK_COUNT);
        verify(BLOCK_COUNT, 8);
    } else if (!strcmp(argv[1], "local")) {
        erase(BLOCK_COUNT, 1);
        verify(1, 0);
    } else if (!strcmp(argv[1], "grow")) {
        for (unsigned index = 1; index < INITIAL_COUNT; index++)
            create(index);
        verify(INITIAL_COUNT, -1);
        CHECK(status().st_blocks > 8);
    } else if (!strcmp(argv[1], "empty")) {
        erase(INITIAL_COUNT, 0);
        verify(0, 0);
    } else if (!strcmp(argv[1], "verify-block"))
        verify(BLOCK_COUNT, 8);
    else if (!strcmp(argv[1], "verify-local"))
        verify(1, 0);
    else if (!strcmp(argv[1], "verify-grow"))
        verify(INITIAL_COUNT, -1);
    else if (!strcmp(argv[1], "verify-empty"))
        verify(0, 0);
    else
        return 2;
    printf("SHRINK_PHASE_OK %s\n", argv[1]);
    return 0;
}
