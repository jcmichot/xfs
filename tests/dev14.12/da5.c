/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Exercise a Linux-built multi-parent DIR3 hash tree. Names are unique,
 * fixed-length and distributed throughout the 32-bit hash domain.
 * A read-only structural auditor selects the exact boundary entries.
 * No disk addresses are accepted by this guest-side program.
 */
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef ENTRY_COUNT
#define ENTRY_COUNT 280000U
#endif
#ifndef TARGET_FILE
#define TARGET_FILE "/targets"
#endif
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #condition, strerror(errno)); \
    exit(1); } } while (0)

static uint32_t
mix(uint32_t input)
{
    input ^= input >> 16;
    input *= UINT32_C(0x7feb352d);
    input ^= input >> 15;
    input *= UINT32_C(0x846ca68b);
    return input ^ (input >> 16);
}

static void
name_of(char *name, size_t capacity, unsigned index)
{
    CHECK(snprintf(name, capacity, "wide-%06u-%08" PRIx32, index, mix(index)) == 20);
}

static void
path_of(char *path, size_t capacity, unsigned index)
{
    char name[32];
    name_of(name, sizeof(name), index);
    CHECK(snprintf(path, capacity, "/mnt/wide/%s", name) < (int)capacity);
}

static struct stat
directory_status(void)
{
    struct stat status;
    CHECK(stat("/mnt/wide", &status) == 0);
    return status;
}

static void
seed(void)
{
    CHECK(mkdir("/mnt/wide", 0755) == 0);
    int original = open("/mnt/original", O_CREAT | O_EXCL | O_WRONLY, 0644);
    CHECK(original >= 0 && close(original) == 0);
    for (unsigned index = 0; index < ENTRY_COUNT; index++) {
        char path[64];
        path_of(path, sizeof(path), index);
        /* A shared empty inode isolates DA and BMAP edits from large
         * inode allocator changes. Verify its exact link count later. */
        CHECK(link("/mnt/original", path) == 0);
        if (index && index % 50000 == 0)
            printf("DA_SEED_PROGRESS %u\n", index);
    }
    struct stat status = directory_status();
    printf("DA_SEED_OK count=%u size=%jd blocks=%jd inode=%ju\n", ENTRY_COUNT,
        (intmax_t)status.st_size, (intmax_t)status.st_blocks, (uintmax_t)status.st_ino);
}

static unsigned
load_targets(unsigned char *targets)
{
    FILE *stream = fopen(TARGET_FILE, "r");
    CHECK(stream != NULL);
    unsigned index, count = 0;
    while (fscanf(stream, "%u", &index) == 1) {
        CHECK(index < ENTRY_COUNT && !targets[index]);
        targets[index] = 1;
        count++;
    }
    CHECK(feof(stream) && fclose(stream) == 0 && count);
    return count;
}

static void
cut(const unsigned char *targets, unsigned expected, int fault)
{
    struct stat before = directory_status();
    unsigned removed = 0;
    for (unsigned index = 0; index < ENTRY_COUNT; index++) {
        if (!targets[index])
            continue;
        char path[64];
        path_of(path, sizeof(path), index);
        if (unlink(path))
            fprintf(stderr, "failed to remove %s\n", path);
        else {
            removed++;
            continue;
        }
        CHECK(0);
    }
    if (fault) {
        CHECK(removed == expected);
        printf("DA_FAULT_UNLINK_OK names=%u\n", removed);
        return;
    }
    struct stat after = directory_status();
    CHECK(removed == expected && after.st_blocks < before.st_blocks);
    printf("DA_CUT_OK names=%u blocks_before=%jd blocks_after=%jd\n", removed,
        (intmax_t)before.st_blocks, (intmax_t)after.st_blocks);
}

static void
verify(const unsigned char *targets, unsigned removed)
{
    /* Inspect every directory record, verify spelling and uniqueness,
     * and look up all deleted names and a deterministic sample of live
     * names. All live files are empty by construction. */
    unsigned char *seen = calloc(ENTRY_COUNT, 1);
    CHECK(seen != NULL);
    DIR *directory = opendir("/mnt/wide");
    CHECK(directory != NULL);
    unsigned count = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(directory)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        unsigned index;
        char name[32];
        CHECK(sscanf(entry->d_name, "wide-%6u-", &index) == 1 && index < ENTRY_COUNT);
        name_of(name, sizeof(name), index);
        CHECK(!strcmp(name, entry->d_name) && !targets[index] && !seen[index]);
        seen[index] = 1;
        count++;
    }
    CHECK(errno == 0 && closedir(directory) == 0);
    CHECK(count == ENTRY_COUNT - removed);
    for (unsigned index = 0; index < ENTRY_COUNT; index++) {
        if (!targets[index] && index % 101)
            continue;
        char path[64];
        struct stat status;
        path_of(path, sizeof(path), index);
        if (targets[index])
            CHECK(lstat(path, &status) == -1 && errno == ENOENT);
        else
            CHECK(lstat(path, &status) == 0 && S_ISREG(status.st_mode) && status.st_size == 0);
    }
    free(seen);
    struct stat original;
    CHECK(stat("/mnt/original", &original) == 0 &&
        original.st_nlink == (nlink_t)count + 1);
    printf("DA_VERIFY_OK entries=%u removed=%u\n", count, removed);
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed")) {
        seed();
        return 0;
    }
    unsigned char *targets = calloc(ENTRY_COUNT, 1);
    CHECK(targets != NULL);
    unsigned count = load_targets(targets);
    if (!strcmp(argv[1], "cut"))
        cut(targets, count, 0);
    else if (!strcmp(argv[1], "cut-fault"))
        cut(targets, count, 1);
    else if (!strcmp(argv[1], "verify"))
        verify(targets, count);
    else
        CHECK(0);
    free(targets);
    return 0;
}
