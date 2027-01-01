/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Replay qualification at a multiple-level join boundary. The normal
 * kernel makes all but the last selected unlink. The diagnostic module
 * commits that last unlink without updating home pages.
 */
#define TARGET_FILE "/all-targets"
#define main da_main
#include "da.c"
#undef main

static unsigned
load_final_cut(unsigned char *targets, unsigned *last)
{
    FILE *stream = fopen("/fault-targets", "r");
    CHECK(stream != NULL);
    unsigned index, count = 0;
    while (fscanf(stream, "%u", &index) == 1) {
        CHECK(index < ENTRY_COUNT && !targets[index]);
        targets[index] = 1;
        *last = index;
        count++;
    }
    CHECK(feof(stream) && fclose(stream) == 0 && count);
    return count;
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    unsigned char *final_cut = calloc(ENTRY_COUNT, 1);
    unsigned char *all_targets = calloc(ENTRY_COUNT, 1);
    CHECK(final_cut != NULL && all_targets != NULL);
    unsigned last = 0, selected = load_final_cut(final_cut, &last);
    unsigned total = load_targets(all_targets);
    CHECK(all_targets[last] && total >= selected);
    if (!strcmp(argv[1], "prepare")) {
        unsigned removed = 0;
        for (unsigned index = 0; index < ENTRY_COUNT; index++) {
            if (!final_cut[index] || index == last)
                continue;
            CHECK(all_targets[index]);
            char path[64];
            path_of(path, sizeof(path), index);
            CHECK(unlink(path) == 0);
            removed++;
        }
        CHECK(removed == selected - 1);
        printf("DA_RECURSIVE_PREPARE_OK removed=%u\n", removed);
    } else if (!strcmp(argv[1], "fault")) {
        char path[64];
        struct stat status;
        path_of(path, sizeof(path), last);
        CHECK(lstat(path, &status) == 0 && status.st_size == 0);
        CHECK(unlink(path) == -1 && errno == EIO);
        puts("DA_RECURSIVE_COMMIT_STOP");
    } else if (!strcmp(argv[1], "verify-before")) {
        all_targets[last] = 0;
        /* The full structural audit also runs offline after this boot. */
        char path[64];
        struct stat status;
        path_of(path, sizeof(path), last);
        CHECK(lstat(path, &status) == 0 && status.st_size == 0);
        puts("DA_RECURSIVE_LAST_PRESENT");
    } else if (!strcmp(argv[1], "verify")) {
        verify(all_targets, total);
        puts("DA_RECURSIVE_REPLAY_OK");
    } else {
        CHECK(0);
    }
    free(final_cut);
    free(all_targets);
    return 0;
}
