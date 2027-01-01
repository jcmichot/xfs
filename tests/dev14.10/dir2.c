/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Legacy directory data-page reclamation. Seed under Linux, perform
 * checked namespace mutations in FreeBSD, and verify in both kernels.
 * All paths are confined to the disposable guest's single test mount.
 */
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

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #condition, strerror(errno)); \
    exit(1); } } while (0)

struct directory_case {
    const char *path;
    unsigned count, first, last;
};
static const struct directory_case cases[] = {
    {"/mnt/leaf", 100, 21, 84},
    {"/mnt/node", 600, 105, 420},
    {"/mnt/bmap", 6500, 3150, 3360}
};

static void
name_of(char *path, size_t capacity, const char *directory, unsigned index)
{
    char name[181];
    int prefix = snprintf(name, sizeof(name), "entry-%05u-", index);
    CHECK(prefix > 0 && prefix < 180);
    memset(name + prefix, 'a' + index % 26, 180 - prefix);
    name[180] = 0;
    CHECK(snprintf(path, capacity, "%s/%s", directory, name) < (int)capacity);
}

static struct stat
metadata_of(const char *path)
{
    struct stat status;
    CHECK(lstat(path, &status) == 0);
    return status;
}

static unsigned char
payload(unsigned index)
{
    return (unsigned char)(index % 251 + 1);
}

static void
create_entry(const char *path, unsigned index)
{
    unsigned char value = payload(index);
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(descriptor >= 0);
    CHECK(write(descriptor, &value, 1) == 1);
    CHECK(close(descriptor) == 0);
}

static void
verify_entry(const char *path, unsigned index)
{
    unsigned char value;
    int descriptor = open(path, O_RDONLY);
    if (descriptor < 0)
        fprintf(stderr, "missing expected entry %s\n", path);
    CHECK(descriptor >= 0);
    CHECK(read(descriptor, &value, 1) == 1 && value == payload(index));
    CHECK(read(descriptor, &value, 1) == 0);
    CHECK(close(descriptor) == 0);
}

static void
absent(const char *path)
{
    struct stat status;
    CHECK(lstat(path, &status) == -1 && errno == ENOENT);
}

static void
count_entries(const char *directory, unsigned expected)
{
    DIR *stream = opendir(directory);
    CHECK(stream != NULL);
    unsigned count = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(stream)) != NULL) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            count++;
    }
    CHECK(errno == 0 && closedir(stream) == 0);
    if (count != expected)
        fprintf(stderr, "%s: readdir returned %u, expected %u\n", directory, count, expected);
    CHECK(count == expected);
}

static void
seed_directory(const char *directory, unsigned count)
{
    char path[512];
    CHECK(mkdir(directory, 0755) == 0);
    for (unsigned index = 0; index < count; index++) {
        name_of(path, sizeof(path), directory, index);
        create_entry(path, index);
    }
    printf("DIR2_SEED %s entries=%u size=%jd blocks=%jd\n", directory,
        count, (intmax_t)metadata_of(directory).st_size,
        (intmax_t)metadata_of(directory).st_blocks);
}

static void
seed(void)
{
    for (unsigned d = 0; d < sizeof(cases) / sizeof(*cases); d++)
        seed_directory(cases[d].path, cases[d].count);
    seed_directory("/mnt/rename-leaf-a", 85);
    seed_directory("/mnt/rename-leaf-b", 85);
    seed_directory("/mnt/rename-node-a", 505);
    seed_directory("/mnt/rename-node-b", 505);
}

static void
rename_case(const char *a, const char *b, unsigned count)
{
    char source[512], destination[512];
    /* The final entry is alone on the last page for a 4 KiB DIR2 data
     * block and 180-byte names. Both a same-parent replacement and a
     * cross-parent replacement must leave a valid hole/trimmed tail. */
    name_of(source, sizeof(source), a, count - 1);
    name_of(destination, sizeof(destination), a, 0);
    CHECK(rename(source, destination) == 0);
    absent(source);
    verify_entry(destination, count - 1);
    name_of(source, sizeof(source), b, count - 1);
    name_of(destination, sizeof(destination), a, 1);
    CHECK(rename(source, destination) == 0);
    absent(source);
    verify_entry(destination, count - 1);
    printf("DIR2_RENAME_OK %s count=%u\n", a, count);
}

static void
verify_rename_case(const char *a, const char *b, unsigned count)
{
    char path[512];
    for (unsigned index = 0; index < count - 1; index++) {
        name_of(path, sizeof(path), a, index);
        verify_entry(path, index < 2 ? count - 1 : index);
        name_of(path, sizeof(path), b, index);
        verify_entry(path, index);
    }
    name_of(path, sizeof(path), a, count - 1);
    absent(path);
    name_of(path, sizeof(path), b, count - 1);
    absent(path);
    count_entries(a, count - 1);
    count_entries(b, count - 1);
}

static void
partial(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(cases) / sizeof(*cases); d++) {
        const struct directory_case *test = &cases[d];
        struct stat before = metadata_of(test->path);
        for (unsigned index = test->first; index < test->last; index++) {
            name_of(path, sizeof(path), test->path, index);
            if (unlink(path))
                fprintf(stderr, "unlink failed at %s\n", path);
            else
                continue;
            CHECK(0);
        }
        struct stat after = metadata_of(test->path);
        printf("DIR2_PARTIAL %s before=%jd after=%jd size=%jd\n",
            test->path, (intmax_t)before.st_blocks, (intmax_t)after.st_blocks,
            (intmax_t)after.st_size);
        CHECK(after.st_blocks < before.st_blocks);
    }
    rename_case("/mnt/rename-leaf-a", "/mnt/rename-leaf-b", 85);
    rename_case("/mnt/rename-node-a", "/mnt/rename-node-b", 505);
    puts("DIR2_PARTIAL_OK");
}

static void
verify_partial(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(cases) / sizeof(*cases); d++) {
        const struct directory_case *test = &cases[d];
        for (unsigned index = 0; index < test->count; index++) {
            name_of(path, sizeof(path), test->path, index);
            if (index >= test->first && index < test->last)
                absent(path);
            else
                verify_entry(path, index);
        }
        count_entries(test->path, test->count - test->last + test->first);
    }
    verify_rename_case("/mnt/rename-leaf-a", "/mnt/rename-leaf-b", 85);
    verify_rename_case("/mnt/rename-node-a", "/mnt/rename-node-b", 505);
    puts("DIR2_VERIFY_PARTIAL_OK");
}

/* Repopulate the exact deleted names and assert neither logical end
 * grows beyond the original partially populated directory. Allocation
 * can reuse interior holes, not just append new data blocks. */
static void
refill(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(cases) / sizeof(*cases); d++) {
        const struct directory_case *test = &cases[d];
        struct stat before = metadata_of(test->path);
        for (unsigned index = test->first; index < test->last; index++) {
            name_of(path, sizeof(path), test->path, index);
            create_entry(path, index);
        }
        struct stat after = metadata_of(test->path);
        printf("DIR2_REFILL %s before=%jd after=%jd size_before=%jd size_after=%jd\n",
            test->path, (intmax_t)before.st_blocks, (intmax_t)after.st_blocks,
            (intmax_t)before.st_size, (intmax_t)after.st_size);
        CHECK(after.st_size <= before.st_size + 4096);
    }
    /* The original Linux directory used a single LeafN root. Fill it
     * past its fixed hash capacity to force root promotion. */
    for (unsigned index = 505; index < 525; index++) {
        name_of(path, sizeof(path), "/mnt/rename-node-a", index);
        create_entry(path, index);
    }
    puts("DIR2_REFILL_OK");
}

static void
verify_refill(void)
{
    char path[512];
    for (unsigned d = 0; d < sizeof(cases) / sizeof(*cases); d++) {
        const struct directory_case *test = &cases[d];
        for (unsigned index = 0; index < test->count; index++) {
            name_of(path, sizeof(path), test->path, index);
            verify_entry(path, index);
        }
        count_entries(test->path, test->count);
    }
    for (unsigned index = 505; index < 525; index++) {
        name_of(path, sizeof(path), "/mnt/rename-node-a", index);
        verify_entry(path, index);
    }
    count_entries("/mnt/rename-node-a", 524);
    puts("DIR2_VERIFY_REFILL_OK");
}

static void
make_tree(void)
{
    char path[512], original[512];
    CHECK(mkdir("/tmp/tree", 0755) == 0);
    for (unsigned index = 0; index < 45; index++) {
        name_of(path, sizeof(path), "/tmp/tree", index);
        create_entry(path, index + 100);
    }
    name_of(original, sizeof(original), "/tmp/tree", 0);
    CHECK(link(original, "/tmp/tree/hard") == 0);
    CHECK(symlink(strrchr(original, '/') + 1, "/tmp/tree/sym") == 0);
}

static void
verify_rsync(void)
{
    const char *targets[] = {"/mnt/leaf", "/mnt/node"};
    for (unsigned d = 0; d < sizeof(targets) / sizeof(*targets); d++) {
        char path[512], first[512], hard[512], sym[512], buffer[256] = {0};
        for (unsigned index = 0; index < 45; index++) {
            name_of(path, sizeof(path), targets[d], index);
            verify_entry(path, index + 100);
        }
        name_of(first, sizeof(first), targets[d], 0);
        CHECK(snprintf(hard, sizeof(hard), "%s/hard", targets[d]) < (int)sizeof(hard));
        CHECK(snprintf(sym, sizeof(sym), "%s/sym", targets[d]) < (int)sizeof(sym));
        CHECK(metadata_of(first).st_ino == metadata_of(hard).st_ino);
        CHECK(metadata_of(first).st_nlink == 2);
        CHECK(readlink(sym, buffer, sizeof(buffer)) == 180);
        CHECK(!strcmp(buffer, strrchr(first, '/') + 1));
        verify_entry(sym, 100);
        count_entries(targets[d], 47);
    }
    char path[512];
    for (unsigned index = 0; index < cases[2].count; index++) {
        name_of(path, sizeof(path), cases[2].path, index);
        verify_entry(path, index);
    }
    count_entries(cases[2].path, cases[2].count);
    verify_rename_case("/mnt/rename-leaf-a", "/mnt/rename-leaf-b", 85);
    for (unsigned index = 0; index < 504; index++) {
        name_of(path, sizeof(path), "/mnt/rename-node-a", index);
        verify_entry(path, index < 2 ? 504 : index);
        name_of(path, sizeof(path), "/mnt/rename-node-b", index);
        verify_entry(path, index);
    }
    for (unsigned index = 505; index < 525; index++) {
        name_of(path, sizeof(path), "/mnt/rename-node-a", index);
        verify_entry(path, index);
    }
    count_entries("/mnt/rename-node-a", 524);
    count_entries("/mnt/rename-node-b", 504);
    puts("DIR2_VERIFY_RSYNC_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    const char *mode = argv[1];
    if (!strcmp(mode, "seed"))
        seed();
    else if (!strcmp(mode, "partial"))
        partial();
    else if (!strcmp(mode, "verify-partial"))
        verify_partial();
    else if (!strcmp(mode, "refill"))
        refill();
    else if (!strcmp(mode, "verify-refill"))
        verify_refill();
    else if (!strcmp(mode, "make-tree"))
        make_tree();
    else if (!strcmp(mode, "verify-rsync"))
        verify_rsync();
    else
        CHECK(0);
    return 0;
}
