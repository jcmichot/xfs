/* SPDX-License-Identifier: BSD-2-Clause */
/* Replace two singleton pages in one namespace transaction, then repeat
 * with source and target in different parents. The names which remain
 * and the exact payloads are checked on both native and Linux mounts. */
#define main dir2_original_main
#include "dir2.c"
#undef main

static void
replace_twice(const char *first, const char *second, unsigned count)
{
    char path[512], target[512];
    struct stat before = metadata_of(first);
    for (unsigned index = 21; index < 41; index++) {
        name_of(path, sizeof(path), first, index);
        CHECK(unlink(path) == 0);
    }
    name_of(path, sizeof(path), first, count - 1);
    name_of(target, sizeof(target), first, 41);
    CHECK(rename(path, target) == 0);
    absent(path);
    verify_entry(target, count - 1);
    name_of(path, sizeof(path), second, count - 1);
    CHECK(rename(path, target) == 0);
    absent(path);
    verify_entry(target, count - 1);
    struct stat after = metadata_of(first);
    CHECK(after.st_blocks < before.st_blocks);
    printf("DIR2_DOUBLE_RENAME_OK %s blocks_before=%jd blocks_after=%jd\n", first,
        (intmax_t)before.st_blocks, (intmax_t)after.st_blocks);
}

static void
verify_double(const char *first, const char *second, unsigned count)
{
    char path[512];
    for (unsigned index = 0; index < count; index++) {
        name_of(path, sizeof(path), first, index);
        if ((index >= 21 && index < 41) || index == count - 1)
            absent(path);
        else
            verify_entry(path, index == 41 ? count - 1 : index);
        name_of(path, sizeof(path), second, index);
        if (index == count - 1)
            absent(path);
        else
            verify_entry(path, index);
    }
    count_entries(first, count - 21);
    count_entries(second, count - 1);
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "mutate")) {
        replace_twice("/mnt/rename-leaf-a", "/mnt/rename-leaf-b", 85);
        replace_twice("/mnt/rename-node-a", "/mnt/rename-node-b", 505);
    } else
        CHECK(!strcmp(argv[1], "verify"));
    verify_double("/mnt/rename-leaf-a", "/mnt/rename-leaf-b", 85);
    verify_double("/mnt/rename-node-a", "/mnt/rename-node-b", 505);
    puts("DIR2_DOUBLE_VERIFY_OK");
    return 0;
}
