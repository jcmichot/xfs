/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Force a Linux-created fragmented legacy BMAP, then remove complete
 * data pages chosen independently by the offline tree auditor. All
 * filenames and payloads are deterministic for full remount readback.
 */
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COUNT 30615U
#define NAME_LENGTH 250U
#ifndef TARGET_FILE
#define TARGET_FILE "/targets"
#endif
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #condition, strerror(errno)); \
    exit(1); } } while (0)

static void
name_of(char *path, size_t capacity, unsigned index)
{
    char name[NAME_LENGTH + 1];
    int prefix = snprintf(name, sizeof(name), "deep-%05u-", index);
    CHECK(prefix > 0 && prefix < (int)NAME_LENGTH);
    memset(name + prefix, 'a' + index % 26, NAME_LENGTH - prefix);
    name[NAME_LENGTH] = 0;
    CHECK(snprintf(path, capacity, "/mnt/deep/%s", name) < (int)capacity);
}

static unsigned char
payload(unsigned index)
{
    return (unsigned char)(index % 251 + 1);
}

static void
create_entry(unsigned index, int flush)
{
    char path[512];
    name_of(path, sizeof(path), index);
    unsigned char value = payload(index);
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(descriptor >= 0);
    CHECK(write(descriptor, &value, 1) == 1);
    /* Force allocation before the next directory page is requested. */
    if (flush)
        CHECK(fsync(descriptor) == 0);
    CHECK(close(descriptor) == 0);
}

static struct stat
directory_status(void)
{
    struct stat status;
    CHECK(stat("/mnt/deep", &status) == 0);
    return status;
}

static void
seed(void)
{
    CHECK(mkdir("/mnt/deep", 0755) == 0);
    for (unsigned index = 0; index < COUNT; index++) {
        create_entry(index, 1);
        if (index && index % 5000 == 0)
            printf("DEEP_SEED_PROGRESS %u\n", index);
    }
    struct stat status = directory_status();
    printf("DEEP_SEED_OK count=%u size=%jd blocks=%jd inode=%ju\n", COUNT,
        (intmax_t)status.st_size, (intmax_t)status.st_blocks, (uintmax_t)status.st_ino);
}

/* The offline auditor writes decimal indices only, never paths. */
static unsigned
load_targets(unsigned char *targets)
{
    FILE *stream = fopen(TARGET_FILE, "r");
    CHECK(stream != NULL);
    unsigned index, count = 0;
    while (fscanf(stream, "%u", &index) == 1) {
        CHECK(index < COUNT && !targets[index]);
        targets[index] = 1;
        count++;
    }
    CHECK(feof(stream) && fclose(stream) == 0 && count);
    return count;
}

static void
cut(const unsigned char *targets, unsigned count)
{
    struct stat before = directory_status();
    unsigned deleted = 0;
    for (unsigned index = 0; index < COUNT; index++) {
        if (!targets[index])
            continue;
        char path[512];
        name_of(path, sizeof(path), index);
        if (unlink(path))
            fprintf(stderr, "failed to remove index %u\n", index);
        else {
            deleted++;
            continue;
        }
        CHECK(0);
    }
    struct stat after = directory_status();
    CHECK(deleted == count && after.st_blocks < before.st_blocks);
    printf("DEEP_CUT_OK names=%u size_before=%jd size_after=%jd blocks_before=%jd blocks_after=%jd\n",
        count, (intmax_t)before.st_size, (intmax_t)after.st_size,
        (intmax_t)before.st_blocks, (intmax_t)after.st_blocks);
}

static void
verify(const unsigned char *targets, unsigned count)
{
    unsigned checked = 0;
    for (unsigned index = 0; index < COUNT; index++) {
        char path[512];
        name_of(path, sizeof(path), index);
        int descriptor = open(path, O_RDONLY);
        if (targets[index]) {
            CHECK(descriptor < 0 && errno == ENOENT);
            continue;
        }
        unsigned char value;
        CHECK(descriptor >= 0);
        CHECK(read(descriptor, &value, 1) == 1 && value == payload(index));
        CHECK(read(descriptor, &value, 1) == 0 && close(descriptor) == 0);
        checked++;
    }
    CHECK(checked == COUNT - count);
    printf("DEEP_VERIFY_OK live=%u removed=%u\n", checked, count);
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
    unsigned char *targets = calloc(COUNT, 1);
    CHECK(targets != NULL);
    unsigned count = load_targets(targets);
    if (!strcmp(argv[1], "cut"))
        cut(targets, count);
    else if (!strcmp(argv[1], "verify"))
        verify(targets, count);
    else
        CHECK(0);
    free(targets);
    return 0;
}
