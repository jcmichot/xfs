/* SPDX-License-Identifier: BSD-2-Clause */
/* Interrupt one DIR2 replacement transaction after its durable log
 * commit, before any home writes. Linux must replay dotdot, the child
 * inode, both parent link counts, and the released victim inode. */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    const char *source = "/mnt/short/source", *target = "/mnt/leaf/victim";
    char path[512];
    if (!strcmp(argv[1], "prepare")) {
        CHECK(mkdir(source, 0755) == 0);
        CHECK(mkdir(target, 0755) == 0);
        for (unsigned index = 0; index < 12; index++) {
            CHECK(snprintf(path, sizeof(path), "%s/child-%03u-abcdefghijklmnopqrstuvwxyz", source, index) < (int)sizeof(path));
            put(path, 0x62, 0);
        }
        CHECK(info(source).st_size == 4096);
        CHECK(info("/mnt/short").st_nlink == 3 && info("/mnt/leaf").st_nlink == 3);
    } else if (!strcmp(argv[1], "interrupt")) {
        CHECK(rename(source, target) == -1 && errno == EIO);
        puts("DIRECTORY_COMMIT_STOP");
    } else if (!strcmp(argv[1], "read")) {
        CHECK(access(source, F_OK) == -1 && errno == ENOENT);
        CHECK(info("/mnt/short").st_nlink == 2 && info("/mnt/leaf").st_nlink == 3);
        CHECK(info(target).st_nlink == 2);
        CHECK(info("/mnt/leaf/victim/..").st_ino == info("/mnt/leaf").st_ino);
        for (unsigned index = 0; index < 12; index++) {
            CHECK(snprintf(path, sizeof(path), "%s/child-%03u-abcdefghijklmnopqrstuvwxyz", target, index) < (int)sizeof(path));
            verify(path, 0x62);
        }
        puts("DIRECTORY_REPLAY_OK");
    } else
        CHECK(0);
    return 0;
}
