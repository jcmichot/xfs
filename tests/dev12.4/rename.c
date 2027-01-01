/* SPDX-License-Identifier: BSD-2-Clause
 * Verify rename(2) directly: never allow mv's copy/unlink fallback.
 * Only run as root in the disposable XFS test guest.
 */
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
put(const char *path, unsigned char byte, size_t length)
{
    char buf[4096];
    memset(buf, byte, sizeof(buf));
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0)
        err(1, "create %s", path);
    while (length) {
        size_t n = length < sizeof(buf) ? length : sizeof(buf);
        if (write(fd, buf, n) != (ssize_t)n)
            err(1, "write %s", path);
        length -= n;
    }
    if (close(fd) < 0)
        err(1, "close %s", path);
}

static struct stat
info(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0)
        err(1, "stat %s", path);
    return st;
}

static void
verify(const char *path, unsigned char byte, size_t length)
{
    char buf[4096];
    struct stat st = info(path);
    if ((uint64_t)st.st_size != length)
        errx(1, "%s size %jd expected %zu", path, (intmax_t)st.st_size, length);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        err(1, "open %s", path);
    while (length) {
        size_t n = length < sizeof(buf) ? length : sizeof(buf);
        if (read(fd, buf, n) != (ssize_t)n)
            err(1, "read %s", path);
        for (size_t j = 0; j < n; j++)
            if ((unsigned char)buf[j] != byte)
                errx(1, "content mismatch %s", path);
        length -= n;
    }
    if (close(fd) < 0)
        err(1, "close %s", path);
}

static uint64_t
used_inodes(void)
{
    struct statfs st;
    if (statfs("/mnt", &st) < 0)
        err(1, "statfs");
    return st.f_files - st.f_ffree;
}

static void
path_join(char *out, size_t n, const char *dir, const char *file)
{
    if (snprintf(out, n, "%s/%s", dir, file) >= (int)n)
        errx(1, "path too long");
}

static void
rename_case(const char *dir, unsigned filler_count, int writing)
{
    char target[256], src[256], absent[256], tmp[256], filler[256];
    path_join(target, sizeof(target), dir, "var.c");
    path_join(src, sizeof(src), dir, ".var.c.CgUTbw");
    path_join(absent, sizeof(absent), dir, "var.h");
    path_join(tmp, sizeof(tmp), dir, ".var.h.pweAAo");
    if (writing) {
        if (mkdir(dir, 0755) < 0)
            err(1, "mkdir %s", dir);
        put(target, 'O', 4096);
        for (unsigned j = 0; j < filler_count; j++) {
            snprintf(filler, sizeof(filler),
                "%s/filler-%05u-abcdefghijklmnopqrstuv", dir, j);
            put(filler, 0, 0);
        }
        put(src, 'N', 8192);
        put(tmp, 'H', 15);
        printf("RENAME_CASE %s size=%jd inode=%ju\n", dir,
            (intmax_t)info(dir).st_size, (uintmax_t)info(dir).st_ino);
        fflush(stdout);
        uint64_t used = used_inodes(), srcino = info(src).st_ino;
        if (rename(src, target) < 0)
            err(1, "replace %s -> %s", src, target);
        if (info(target).st_ino != srcino || access(src, F_OK) == 0 ||
            used_inodes() != used - 1)
            errx(1, "replacement inode accounting %s", dir);
        printf("REPLACE_OK %s\n", dir);
        fflush(stdout);
        used = used_inodes();
        srcino = info(tmp).st_ino;
        if (rename(tmp, absent) < 0)
            err(1, "rename %s -> %s", tmp, absent);
        if (info(absent).st_ino != srcino || access(tmp, F_OK) == 0 ||
            used_inodes() != used)
            errx(1, "rename inode accounting %s", dir);
        printf("RENAME_OK %s\n", dir);
        fflush(stdout);
        /* Also cover an empty destination and a source created nearby. */
        path_join(tmp, sizeof(tmp), dir, ".empty.abcdef");
        path_join(absent, sizeof(absent), dir, "empty");
        put(absent, 0, 0);
        put(tmp, 'E', 3);
        used = used_inodes();
        srcino = info(tmp).st_ino;
        if (rename(tmp, absent) < 0)
            err(1, "replace empty %s", dir);
        if (info(absent).st_ino != srcino || used_inodes() != used - 1)
            errx(1, "empty replacement mismatch %s", dir);
        printf("EMPTY_REPLACE_OK %s\n", dir);
    }
    path_join(absent, sizeof(absent), dir, "var.h");
    verify(target, 'N', 8192);
    verify(absent, 'H', 15);
    path_join(absent, sizeof(absent), dir, "empty");
    verify(absent, 'E', 3);
    printf("CONTENTS_OK %s\n", dir);
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "write") && strcmp(argv[1], "read")))
        errx(1, "use write or read");
    int writing = !strcmp(argv[1], "write");
    rename_case("/mnt/short", 0, writing);
    rename_case("/mnt/block", 20, writing);
    rename_case("/mnt/leaf", 140, writing);
    rename_case("/mnt/node", 475, writing);
    puts(writing ? "WRITE_RENAME_OK" : "READ_RENAME_OK");
    return 0;
}
