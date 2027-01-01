/* SPDX-License-Identifier: BSD-2-Clause */
/* Linux creates independent fixtures; both FreeBSD and Linux exercise
 * deterministic names and data. Only run inside a disposable guest. */
#define _FILE_OFFSET_BITS 64
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

static uint64_t
mix(uint64_t value)
{
    value ^= value >> 30;
    value *= UINT64_C(0xbf58476d1ce4e5b9);
    value ^= value >> 27;
    value *= UINT64_C(0x94d049bb133111eb);
    return value ^ (value >> 31);
}

static void
name_for(char *name, const char *prefix, unsigned index, unsigned length)
{
    int used = snprintf(name, 256, "%s-%08u-", prefix, index);
    CHECK(used > 0 && (unsigned)used < length && length <= 255);
    uint64_t state = mix(index + 1U);
    for (unsigned pos = (unsigned)used; pos < length; pos++) {
        state = mix(state + pos + 1U);
        name[pos] = 'a' + state % 26;
    }
    name[length] = '\0';
}

int main(int argc, char **argv)
{
    CHECK(argc == 7 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    const char *mode = argv[1], *prefix = argv[2];
    unsigned ag = strtoul(argv[3], NULL, 10), shift = strtoul(argv[4], NULL, 10);
    unsigned files = strtoul(argv[5], NULL, 10), length = strtoul(argv[6], NULL, 10);
    char path[64], name[256];
    struct stat status;
    CHECK(ag < 100 && shift <= 32 && files <= 2000000 && length >= 20);
    setbuf(stdout, NULL);
    if (!strcmp(mode, "seed")) {
        for (unsigned group = 0; group <= ag; group++) {
            snprintf(path, sizeof(path), "/mnt/d%u", group);
            CHECK(mkdir(path, 0700) == 0);
        }
    }
    snprintf(path, sizeof(path), "/mnt/d%u", ag);
    CHECK(stat(path, &status) == 0);
    uint64_t directory_inode = (uint64_t)status.st_ino;
    CHECK(directory_inode >> shift == ag);
    printf("DIRECTORY_INODE %" PRIu64 " AG %u\n", directory_inode, ag);
    CHECK(chdir(path) == 0);
    if (!strcmp(mode, "fault-create") || !strcmp(mode, "fault-read")) {
        /* The supplied index is chosen to hit a full leaf beneath a
         * full root. A committed namespace transaction should replay
         * as an empty regular file, even though open returned EIO. */
        name_for(name, prefix, files, length);
        if (!strcmp(mode, "fault-create")) {
            int fd = open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
            CHECK(fd == -1 && errno == EIO);
            puts("EXPECTED_COMMIT_STOP");
        } else {
            CHECK(stat(name, &status) == 0 && S_ISREG(status.st_mode) && status.st_size == 0);
            puts("FAULT_NAMESPACE_PASS");
        }
        return 0;
    }
    if (!strcmp(mode, "enumerate")) {
        /* Check the complete namespace for this prefix, not merely a
         * count: reconstruct names and reject duplicate indices. */
        uint8_t *seen = calloc((files + 7) / 8, 1);
        DIR *directory = opendir(".");
        CHECK(seen && directory);
        unsigned total = 0;
        struct dirent *entry;
        size_t prefix_length = strlen(prefix);
        while ((entry = readdir(directory)) != NULL) {
            if (strncmp(entry->d_name, prefix, prefix_length) ||
                entry->d_name[prefix_length] != '-')
                continue;
            char *end;
            unsigned long index = strtoul(entry->d_name + prefix_length + 1, &end, 10);
            CHECK(*end == '-' && index < files);
            name_for(name, prefix, index, length);
            CHECK(!strcmp(name, entry->d_name));
            CHECK(!(seen[index / 8] & (1U << (index % 8))));
            seen[index / 8] |= 1U << (index % 8);
            total++;
        }
        CHECK(closedir(directory) == 0 && total == files);
        free(seen);
        printf("ENUM_PASS %s %u names length %u\n", prefix, total, length);
        return 0;
    }
    int creating = !strcmp(mode, "seed") || !strcmp(mode, "write");
    int payload = strcmp(prefix, "seed") != 0;
    unsigned iterations = !strcmp(mode, "sample") && files > 1024 ? 1024 : files;
    for (unsigned iteration = 0; iteration < iterations; iteration++) {
        unsigned index = !strcmp(mode, "sample") ?
            (unsigned)((uint64_t)iteration * files / iterations) : iteration;
        name_for(name, prefix, index, length);
        int fd = open(name, creating ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
        CHECK(fd >= 0);
        if (payload) {
            char data[32], result[32];
            int bytes = snprintf(data, sizeof(data), "%s-%08u", prefix, index);
            CHECK(bytes > 0 && bytes < (int)sizeof(data));
            if (creating) {
                CHECK(write(fd, data, bytes) == bytes);
                CHECK(fsync(fd) == 0);
            } else {
                CHECK(read(fd, result, sizeof(result)) == bytes);
                CHECK(memcmp(data, result, bytes) == 0);
            }
        } else {
            CHECK(fstat(fd, &status) == 0 && status.st_size == 0);
        }
        CHECK(close(fd) == 0);
        if ((index + 1) % 10000 == 0)
            printf("%s %u\n", mode, index + 1);
    }
    if (!strcmp(mode, "read") || !strcmp(mode, "sample")) {
        name_for(name, "absent", files + 1, length);
        CHECK(access(name, F_OK) != 0);
    }
    printf("DIR_PASS %s %s %u of %u names length %u\n", mode, prefix, iterations, files, length);
    return 0;
}
