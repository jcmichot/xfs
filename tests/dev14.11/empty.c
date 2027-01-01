/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Verify a real rsync --delete has emptied a large Linux-created V4
 * BMAP directory before testing final rmdir and reuse of its space.
 */
#define main dir2_main
#include "../dev14.10/dir2.c"
#undef main

static void
verify(void)
{
    char path[512];
    absent("/mnt/bmap");
    for (unsigned index = 0; index < 600; index++) {
        name_of(path, sizeof(path), "/mnt/node", index);
        verify_entry(path, index);
    }
    count_entries("/mnt/node", 600);
    for (unsigned index = 0; index < 100; index++) {
        name_of(path, sizeof(path), "/mnt/reuse", index);
        verify_entry(path, index);
    }
    count_entries("/mnt/reuse", 100);
    puts("DA_EMPTY_VERIFY_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "after-rsync")) {
        count_entries("/mnt/bmap", 0);
        struct stat compacted = metadata_of("/mnt/bmap");
        printf("DA_EMPTY_PARENT size=%jd blocks=%jd\n",
            (intmax_t)compacted.st_size, (intmax_t)compacted.st_blocks);
        CHECK(compacted.st_blocks <= 24);
        CHECK(rmdir("/mnt/bmap") == 0);
        absent("/mnt/bmap");
        seed_directory("/mnt/reuse", 100);
        verify();
        puts("DA_EMPTY_RMDIR_OK");
    } else {
        CHECK(!strcmp(argv[1], "verify"));
        verify();
    }
    return 0;
}
