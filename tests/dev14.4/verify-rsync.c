/* SPDX-License-Identifier: BSD-2-Clause */
/* Independent verifier, shared by the FreeBSD and Linux guests. */
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #condition, strerror(errno)); \
    exit(1); } } while (0)
#define BASE "/mnt/large/rsync-copy"
static const char name_suffix[] =
    "abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz";

static void payload(const char *path, const char *expected)
{
    char buffer[128];
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    ssize_t length = read(fd, buffer, sizeof(buffer));
    CHECK(length == (ssize_t)strlen(expected));
    CHECK(memcmp(buffer, expected, (size_t)length) == 0);
    CHECK(close(fd) == 0);
}
static struct stat attributes(const char *path)
{
    struct stat value;
    CHECK(lstat(path, &value) == 0);
    return value;
}
static void link_target(const char *path, const char *expected)
{
    char buffer[1024];
    ssize_t length = readlink(path, buffer, sizeof(buffer));
    CHECK(length == (ssize_t)strlen(expected));
    CHECK(memcmp(buffer, expected, (size_t)length) == 0);
}
static void verify_tree(int hardlinks, int updated)
{
    const char *tree = hardlinks ? "avH" : "av";
    char root[128], path[512], expected[128], long_target[1024];
    CHECK(snprintf(root, sizeof(root), BASE "/%s", tree) < (int)sizeof(root));
    CHECK(snprintf(path, sizeof(path), "%s/file", root) < (int)sizeof(path));
    const char *contents = updated ? "updated payload with a different size\n" : "initial payload\n";
    payload(path, contents);
    struct stat file = attributes(path);
    CHECK((file.st_mode & 0777) == 0640);
    CHECK(file.st_uid == 1234 && file.st_gid == 2345);
    CHECK(file.st_mtime == (updated ? 1731622400 : 1700000000));
    CHECK(snprintf(path, sizeof(path), "%s/dir/hard", root) < (int)sizeof(path));
    struct stat alias = attributes(path);
    payload(path, contents);
    if (hardlinks)
        CHECK(alias.st_ino == file.st_ino && file.st_nlink == 2);
    else
        CHECK(alias.st_ino != file.st_ino && file.st_nlink == 1);
    CHECK(snprintf(path, sizeof(path), "%s/dir/relative", root) < (int)sizeof(path));
    link_target(path, "../file");
    CHECK(snprintf(path, sizeof(path), "%s/dangling", root) < (int)sizeof(path));
    link_target(path, updated ? "/other-missing" : "/missing");
    memset(long_target, 'z', sizeof(long_target) - 1);
    long_target[sizeof(long_target) - 1] = 0;
    CHECK(snprintf(path, sizeof(path), "%s/long", root) < (int)sizeof(path));
    link_target(path, long_target);
    for (unsigned index = 0; index < 800; index++) {
        CHECK(snprintf(path, sizeof(path), "%s/large/entry-%05u-%s",
            root, index, name_suffix) < (int)sizeof(path));
        if (updated && index == 0) {
            CHECK(access(path, F_OK) == -1 && errno == ENOENT);
            continue;
        }
        CHECK(snprintf(expected, sizeof(expected), "%u\n", index) < (int)sizeof(expected));
        payload(path, expected);
    }
    if (updated) {
        CHECK(snprintf(path, sizeof(path), "%s/large/new-entry", root) < (int)sizeof(path));
        payload(path, "new entry\n");
    }
}
int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    CHECK(strcmp(argv[1], "initial") == 0 || strcmp(argv[1], "updated") == 0);
    verify_tree(0, 0);
    verify_tree(1, strcmp(argv[1], "updated") == 0);
    puts("RSYNC_CONTENTS_OK");
    return 0;
}
