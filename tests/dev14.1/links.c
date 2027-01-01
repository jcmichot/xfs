/* SPDX-License-Identifier: BSD-2-Clause
 * Namespace and shared-inode regression for a disposable XFS image.
 * The same test is built on FreeBSD and Linux for interoperability. */
#include <sys/stat.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) err(1, "line %d %s", __LINE__, #expr); } while (0)
static const char *dirs[] = {"short", "block", "leaf", "node", "large"};

static void
path(char *out, size_t capacity, unsigned d, const char *name)
{
    CHECK(snprintf(out, capacity, "/mnt/%s/%s", dirs[d], name) < (int)capacity);
}

static struct stat
info(const char *name)
{
    struct stat s;
    if (lstat(name, &s))
        err(1, "lstat %s", name);
    return s;
}

static void
check_link(const char *name, const char *target, nlink_t count)
{
    char buf[1024];
    struct stat s = info(name);
    CHECK(S_ISLNK(s.st_mode));
    CHECK(s.st_nlink == count);
    CHECK(s.st_size == (off_t)strlen(target));
    CHECK(readlink(name, buf, sizeof(buf)) == s.st_size);
    CHECK(!memcmp(buf, target, s.st_size));
}

static void
write_file(const char *name, const char *content, int flags)
{
    int fd = open(name, flags | O_WRONLY, 0644);
    if (fd < 0)
        err(1, "open %s", name);
    CHECK(write(fd, content, strlen(content)) == (ssize_t)strlen(content));
    CHECK(fsync(fd) == 0);
    CHECK(close(fd) == 0);
}

static void
check_file(const char *name, const char *content, nlink_t count)
{
    char buf[64];
    struct stat s = info(name);
    CHECK(S_ISREG(s.st_mode));
    CHECK(s.st_nlink == count);
    CHECK(s.st_size == (off_t)strlen(content));
    int fd = open(name, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(read(fd, buf, sizeof(buf)) == s.st_size);
    CHECK(!memcmp(buf, content, s.st_size));
    CHECK(close(fd) == 0);
}

static void
run(unsigned d)
{
    char a[512], b[512], c[512], x[512], y[512], suffix[64];
    unsigned other = (d + 1) % 5;
    path(a, sizeof(a), d, "links-source");
    path(b, sizeof(b), d, "links-alias");
    path(c, sizeof(c), d, "links-final");
    snprintf(suffix, sizeof(suffix), "links-from-%u", d);
    path(x, sizeof(x), other, suffix);
    snprintf(suffix, sizeof(suffix), "links-persist-%u", d);
    path(y, sizeof(y), other, suffix);

    /* A relative dangling symlink, including rsync's metadata operations. */
    CHECK(symlink("../missing-target", a) == 0);
    check_link(a, "../missing-target", 1);
    struct timespec ts[2] = {{1700000000, 0}, {1700000001, 0}};
    CHECK(utimensat(AT_FDCWD, a, ts, AT_SYMLINK_NOFOLLOW) == 0);
    CHECK(fchownat(AT_FDCWD, a, 123, 456, AT_SYMLINK_NOFOLLOW) == 0);
    CHECK(info(a).st_uid == 123 && info(a).st_gid == 456);
    CHECK(info(a).st_mtime == 1700000001);
    ino_t ino = info(a).st_ino;
    CHECK(linkat(AT_FDCWD, a, AT_FDCWD, b, 0) == 0);
    check_link(a, "../missing-target", 2);
    CHECK(info(b).st_ino == ino);
    CHECK(rename(a, x) == 0);
    CHECK(info(x).st_ino == ino);
    CHECK(unlink(b) == 0);
    check_link(x, "../missing-target", 1);
    /* Replace a regular file with a symlink, across parents. */
    write_file(c, "", O_CREAT | O_EXCL);
    CHECK(rename(x, c) == 0);
    check_link(c, "../missing-target", 1);
    CHECK(info(c).st_ino == ino);
    CHECK(unlink(c) == 0);

    /* Multiple names, a cross-parent alias, shared write/truncate metadata,
     * non-final unlink while another descriptor is open. */
    write_file(a, "first", O_CREAT | O_EXCL);
    ino = info(a).st_ino;
    CHECK(link(a, b) == 0);
    CHECK(link(a, x) == 0);
    CHECK(info(x).st_ino == ino && info(b).st_ino == ino);
    check_file(a, "first", 3);
    write_file(x, "-second", O_APPEND);
    check_file(b, "first-second", 3);
    CHECK(truncate(b, 5) == 0);
    CHECK(chmod(x, 0600) == 0);
    CHECK((info(a).st_mode & 0777) == 0600);
    int fd = open(a, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(unlink(b) == 0);
    check_file(x, "first", 2);
    CHECK(close(fd) == 0);
    /* Replace a multiply-linked victim; preserve the other name and inode. */
    CHECK(symlink("/absolute/dangling", c) == 0);
    CHECK(rename(c, a) == 0);
    check_link(a, "/absolute/dangling", 1);
    check_file(x, "first", 1);
    CHECK(info(x).st_ino == ino);
    CHECK(unlink(a) == 0);
    CHECK(link(x, y) == 0);

    /* Persist a symlink and two hard-link names for later Linux readback. */
    char target[1024];
    memset(target, 'z', sizeof(target) - 1);
    target[sizeof(target) - 1] = 0;
    target[336] = 0;
    CHECK(symlink(target, a) == 0);
    check_link(a, target, 1);
    CHECK(unlink(a) == 0);
    target[336] = 'z';
    target[337] = 0;
    CHECK(symlink(target, a) == 0);
    check_link(a, target, 1);
    CHECK(unlink(a) == 0);
    target[337] = 'z';
    CHECK(symlink(target, a) == 0);
    check_link(a, target, 1);
    CHECK(linkat(AT_FDCWD, a, AT_FDCWD, b, 0) == 0);
    check_link(b, target, 2);
    CHECK(unlink(b) == 0);
    CHECK(rename(a, c) == 0);
    check_link(c, target, 1);
    printf("LINKS_OK %s\n", dirs[d]);
    fflush(stdout);
}

static void
readback(int modify)
{
    char c[512], x[512], y[512], suffix[64], target[1024];
    memset(target, 'z', sizeof(target) - 1);
    target[sizeof(target) - 1] = 0;
    for (unsigned d = 0; d < 5; d++) {
        unsigned other = (d + 1) % 5;
        path(c, sizeof(c), d, "links-final");
        snprintf(suffix, sizeof(suffix), "links-from-%u", d);
        path(x, sizeof(x), other, suffix);
        snprintf(suffix, sizeof(suffix), "links-persist-%u", d);
        path(y, sizeof(y), other, suffix);
        check_link(c, target, 1);
        CHECK(info(x).st_ino == info(y).st_ino);
        check_file(x, "first", 2);
        check_file(y, "first", 2);
        if (modify) {
            CHECK(unlink(x) == 0);
            check_file(y, "first", 1);
            CHECK(unlink(y) == 0);
            CHECK(unlink(c) == 0);
        }
    }
    puts(modify ? "LINKS_LINUX_RW_OK" : "LINKS_READBACK_OK");
}

/* Exercise a remote target and shortform -> block promotion in the same
 * transaction. Also exercise promotion with no inode allocation at all. */
static void
promotion(void)
{
    char target[1024], longname[141], filler[201], path1[512], path2[512];
    memset(target, 'x', sizeof(target) - 1);
    target[sizeof(target) - 1] = 0;
    memset(longname, 'n', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    memset(filler, 'f', sizeof(filler) - 1);
    filler[sizeof(filler) - 1] = 0;
    CHECK(mkdir("/mnt/promote", 0755) == 0);
    CHECK(mkdir("/mnt/hardpromote", 0755) == 0);
    CHECK(snprintf(path1, sizeof(path1), "/mnt/promote/%s", filler) < (int)sizeof(path1));
    write_file(path1, "", O_CREAT | O_EXCL);
    CHECK(snprintf(path2, sizeof(path2), "/mnt/promote/%s", longname) < (int)sizeof(path2));
    CHECK(symlink(target, path2) == 0);
    CHECK(info("/mnt/promote").st_size == 4096);
    check_link(path2, target, 1);
    CHECK(snprintf(path1, sizeof(path1), "/mnt/hardpromote/%s", filler) < (int)sizeof(path1));
    write_file(path1, "", O_CREAT | O_EXCL);
    CHECK(snprintf(path1, sizeof(path1), "/mnt/hardpromote/%s", longname) < (int)sizeof(path1));
    CHECK(linkat(AT_FDCWD, path2, AT_FDCWD, path1, 0) == 0);
    CHECK(info("/mnt/hardpromote").st_size == 4096);
    CHECK(info(path1).st_ino == info(path2).st_ino);
    check_link(path1, target, 2);
    CHECK(unlink(path2) == 0);
    check_link(path1, target, 1);
    CHECK(unlink(path1) == 0);
    puts("PROMOTION_OK");
}

/* Stop after COMMIT using a fault-injection module, then verify Linux
 * replay. The ordered remote payload must survive with the name. */
static void
fault_remote(int readback)
{
    char target[1024];
    memset(target, 'r', sizeof(target) - 1);
    target[sizeof(target) - 1] = 0;
    const char *name = "/mnt/short/fault-remote";
    if (readback) {
        check_link(name, target, 1);
        CHECK(unlink(name) == 0);
        puts("REMOTE_REPLAY_OK");
    } else {
        CHECK(symlink(target, name) == -1 && errno == EIO);
        puts("REMOTE_COMMIT_STOP");
    }
}

static void
fault_hardlink(int readback)
{
    const char *source = "/mnt/short/fault-source";
    const char *alias = "/mnt/short/fault-alias";
    if (readback) {
        check_file(source, "fault", 2);
        check_file(alias, "fault", 2);
        CHECK(info(source).st_ino == info(alias).st_ino);
        CHECK(unlink(alias) == 0);
        CHECK(unlink(source) == 0);
        puts("HARDLINK_REPLAY_OK");
    } else {
        CHECK(link(source, alias) == -1 && errno == EIO);
        puts("HARDLINK_COMMIT_STOP");
    }
}

int
main(int argc, char **argv)
{
    CHECK(access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    CHECK(argc == 2);
    if (!strcmp(argv[1], "run"))
        for (unsigned d = 0; d < 5; d++)
            run(d);
    else if (!strcmp(argv[1], "promotion"))
        promotion();
    else if (!strcmp(argv[1], "read"))
        readback(0);
    else if (!strcmp(argv[1], "fault-remote"))
        fault_remote(0);
    else if (!strcmp(argv[1], "remote-replay"))
        fault_remote(1);
    else if (!strcmp(argv[1], "fault-hardlink"))
        fault_hardlink(0);
    else if (!strcmp(argv[1], "hardlink-replay"))
        fault_hardlink(1);
    else if (!strcmp(argv[1], "fault-source"))
        write_file("/mnt/short/fault-source", "fault", O_CREAT | O_EXCL);
    else if (!strcmp(argv[1], "linux-rw"))
        readback(1);
    else
        errx(1, "unknown mode");
    return 0;
}
