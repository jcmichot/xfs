/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Stop immediately after the durable XFS log commit. Linux recovery
 * must finish either a directory move, a replacement, or retirement.
 * Never run outside the isolated guest.
 */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main
#include <stdbool.h>

static void
test_path(char *path, size_t capacity, const char *parent, unsigned index)
{
    CHECK(snprintf(path, capacity,
        "%s/child-%04u-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz",
        parent, index) < (int)capacity);
}

/* Exercise retirement in a Linux-created AG whose RMAP root has
 * moved from the mkfs position. The seed retains the 6,500 existing
 * payloads and the other indexed subdirectories. */
static void
dynamic_retirement(const char *action)
{
    const char *target = "/mnt/large/retire-linux/node";
    char path[512], suffix[256];
    if (!strcmp(action, "prepare")) {
        for (unsigned index = 0; index < 600; index++) {
            int prefix = snprintf(suffix, sizeof(suffix), "entry-%05u-", index);
            memset(suffix + prefix, 'a' + index % 26, 92 - prefix);
            suffix[92] = 0;
            CHECK(snprintf(path, sizeof(path), "%s/%s", target, suffix) <
                (int)sizeof(path));
            CHECK(unlink(path) == 0);
        }
        CHECK(info(target).st_blocks > 0);
        puts("DYNAMIC_ROOT_FIXTURE_READY");
    } else if (!strcmp(action, "interrupt")) {
        CHECK(rmdir(target) == -1 && errno == EIO);
        puts("NAMESPACE_COMMIT_STOP");
    } else if (!strcmp(action, "read")) {
        CHECK(access(target, F_OK) == -1 && errno == ENOENT);
        CHECK(info("/mnt/large/retire-linux").st_nlink == 4);
        for (unsigned index = 0; index < 6500; index++) {
            int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", index);
            memset(suffix + prefix, 'a' + index % 26, 180 - prefix);
            suffix[180] = 0;
            name(path, sizeof(path), 4, suffix);
            verify(path, 0x11);
        }
        puts("DYNAMIC_ROOT_REPLAY_OK 6500");
        puts("NAMESPACE_REPLAY_OK");
    } else
        CHECK(0);
}

int
main(int argc, char **argv)
{
    CHECK(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    if (!strcmp(argv[2], "v5dynamic")) {
        dynamic_retirement(argv[1]);
        return 0;
    }
    const char *source = "/mnt/short/source", *target = "/mnt/leaf/target";
    bool retirement = !strcmp(argv[2], "v4retire") || !strcmp(argv[2], "v5retire");
    bool replace = !strcmp(argv[2], "v5replace");
    unsigned entries = retirement ? 100 : 140;
    char path[512];
    if (!strcmp(argv[1], "prepare")) {
        CHECK(mkdir(source, 0755) == 0);
        if (replace)
            CHECK(mkdir(target, 0755) == 0);
        for (unsigned index = 0; index < entries; index++) {
            test_path(path, sizeof(path), source, index);
            put(path, retirement ? 0 : 0x62, 0);
        }
        CHECK(info(source).st_size > 4096);
        if (retirement) {
            for (unsigned index = 0; index < entries; index++) {
                test_path(path, sizeof(path), source, index);
                CHECK(unlink(path) == 0);
            }
            CHECK(info(source).st_blocks > 0);
        }
        CHECK(info("/mnt/short").st_nlink == 3);
        CHECK(info("/mnt/leaf").st_nlink == (replace ? 3U : 2U));
        puts("FAULT_FIXTURE_READY");
    } else if (!strcmp(argv[1], "interrupt")) {
        int result = retirement ? rmdir(source) : rename(source, target);
        CHECK(result == -1 && errno == EIO);
        puts("NAMESPACE_COMMIT_STOP");
    } else if (!strcmp(argv[1], "read")) {
        CHECK(access(source, F_OK) == -1 && errno == ENOENT);
        CHECK(info("/mnt/short").st_nlink == 2);
        CHECK(info("/mnt/leaf").st_nlink == (retirement ? 2U : 3U));
        if (!retirement) {
            CHECK(info(target).st_nlink == 2);
            CHECK(info("/mnt/leaf/target/..").st_ino == info("/mnt/leaf").st_ino);
            for (unsigned index = 0; index < entries; index++) {
                test_path(path, sizeof(path), target, index);
                verify(path, 0x62);
            }
        }
        puts("NAMESPACE_REPLAY_OK");
    } else
        CHECK(0);
    return 0;
}
