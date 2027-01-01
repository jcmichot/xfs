/* SPDX-License-Identifier: BSD-2-Clause */
/* Reallocate the last DIR2 data page and its empty/released XD2F group. */
#define main deep_original_main
#include "deep.c"
#undef main

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    unsigned char *targets = calloc(COUNT, 1);
    CHECK(targets != NULL);
    if (!strcmp(argv[1], "refill")) {
        unsigned count = load_targets(targets);
        struct stat before = directory_status();
        CHECK(count == 15);
        for (unsigned index = 0; index < COUNT; index++) {
            if (targets[index])
                create_entry(index, 1);
        }
        struct stat after = directory_status();
        CHECK(after.st_size == before.st_size + 4096);
        CHECK(after.st_blocks >= before.st_blocks + 16);
        printf("DEEP_REFILL_OK names=%u size_before=%jd size_after=%jd blocks_before=%jd blocks_after=%jd\n",
            count, (intmax_t)before.st_size, (intmax_t)after.st_size,
            (intmax_t)before.st_blocks, (intmax_t)after.st_blocks);
        memset(targets, 0, COUNT);
    } else
        CHECK(!strcmp(argv[1], "verify"));
    verify(targets, 0);
    free(targets);
    return 0;
}
