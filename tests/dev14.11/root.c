/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Prepare a two-leaf V4 tree one unlink before its merge threshold.
 * Stop the following transaction after its durable log COMMIT. Verify
 * all names and their one-byte payloads after Linux has replayed it.
 */
#define main dir2_main
#include "../dev14.10/dir2.c"
#undef main

#define NODE_ENTRIES 600U

static unsigned
targets_from_file(unsigned char *targets, unsigned *last)
{
    FILE *stream = fopen("/targets", "r");
    CHECK(stream != NULL);
    unsigned index, count = 0;
    while (fscanf(stream, "%u", &index) == 1) {
        CHECK(index < NODE_ENTRIES && !targets[index]);
        targets[index] = 1;
        *last = index;
        count++;
    }
    CHECK(feof(stream) && fclose(stream) == 0 && count);
    return count;
}

static void
verify(const unsigned char *targets, unsigned count, unsigned last, int final)
{
    char path[512];
    for (unsigned index = 0; index < NODE_ENTRIES; index++) {
        name_of(path, sizeof(path), "/mnt/node", index);
        if (targets[index] && (final || index != last))
            absent(path);
        else
            verify_entry(path, index);
    }
    count_entries("/mnt/node", NODE_ENTRIES - count + !final);
    printf("DA_ROOT_VERIFY final=%d live=%u\n", final, NODE_ENTRIES - count + !final);
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    unsigned char targets[NODE_ENTRIES] = {0};
    unsigned last = 0, count = targets_from_file(targets, &last);
    char path[512];
    if (!strcmp(argv[1], "prepare")) {
        for (unsigned index = 0; index < NODE_ENTRIES; index++) {
            if (!targets[index] || index == last)
                continue;
            name_of(path, sizeof(path), "/mnt/node", index);
            CHECK(unlink(path) == 0);
        }
        verify(targets, count, last, 0);
        printf("DA_ROOT_PREPARE_OK removed=%u\n", count - 1);
    } else if (!strcmp(argv[1], "fault")) {
        name_of(path, sizeof(path), "/mnt/node", last);
        verify_entry(path, last);
        CHECK(unlink(path) == -1 && errno == EIO);
        puts("DA_ROOT_COMMIT_STOP");
    } else if (!strcmp(argv[1], "verify-before")) {
        verify(targets, count, last, 0);
    } else if (!strcmp(argv[1], "verify")) {
        verify(targets, count, last, 1);
        puts("DA_ROOT_REPLAY_OK");
    } else {
        CHECK(0);
    }
    return 0;
}
