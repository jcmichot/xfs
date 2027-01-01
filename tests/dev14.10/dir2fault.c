/* SPDX-License-Identifier: BSD-2-Clause */
/* Exercise a last-page removal and replacement in a single durable
 * namespace transaction; Linux must replay the complete transaction. */
#define main dir2_main
#include "dir2.c"
#undef main

int
main(int argc, char **argv)
{
    CHECK(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    const char *directory;
    unsigned count;
    if (!strcmp(argv[2], "leaf")) {
        directory = "/mnt/rename-leaf-a";
        count = 85;
    } else {
        CHECK(!strcmp(argv[2], "node"));
        directory = "/mnt/rename-node-a";
        count = 505;
    }
    char source[512], destination[512];
    name_of(source, sizeof(source), directory, count - 1);
    name_of(destination, sizeof(destination), directory, 0);
    if (!strcmp(argv[1], "fault")) {
        verify_entry(source, count - 1);
        verify_entry(destination, 0);
        CHECK(rename(source, destination) == -1 && errno == EIO);
        puts("DIR2_COMMIT_STOP");
    } else {
        CHECK(!strcmp(argv[1], "verify"));
        absent(source);
        verify_entry(destination, count - 1);
        for (unsigned index = 1; index < count - 1; index++) {
            name_of(destination, sizeof(destination), directory, index);
            verify_entry(destination, index);
        }
        count_entries(directory, count - 1);
        printf("DIR2_REPLAY_OK %s remaining=%u size=%jd blocks=%jd\n", directory,
            count - 1, (intmax_t)metadata_of(directory).st_size,
            (intmax_t)metadata_of(directory).st_blocks);
    }
    return 0;
}
