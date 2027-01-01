/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Regression and future acceptance test for last-link unlink and
 * replacement of an open file. Run only on a disposable guest mount.
 * "guard" asserts the current EBUSY restriction leaves names/content
 * intact; "posix" asserts Linux-compatible open-unlinked semantics.
 */
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, \
            #condition, strerror(errno)); \
        exit(1); \
    } \
} while (0)
#define FIRST "/mnt/orphan-probe"
#define SECOND "/mnt/orphan-probe-link"
#define SOURCE "/mnt/orphan-source"

static int create_payload(const char *path, const char *content)
{
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0);
    size_t length = strlen(content);
    CHECK(write(fd, content, length) == (ssize_t)length);
    CHECK(fsync(fd) == 0);
    return fd;
}

static struct stat descriptor_info(int fd)
{
    struct stat info;
    CHECK(fstat(fd, &info) == 0);
    return info;
}

static void expect_payload(int fd, const char *expected)
{
    char buffer[32];
    size_t length = strlen(expected);
    CHECK(pread(fd, buffer, sizeof(buffer), 0) == (ssize_t)length);
    CHECK(memcmp(buffer, expected, length) == 0);
}

static void expect_name(const char *path, const char *expected)
{
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    expect_payload(fd, expected);
    CHECK(close(fd) == 0);
}

static void absent(const char *path)
{
    errno = 0;
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);
}

static void change_old_descriptor(int fd)
{
    CHECK(pwrite(fd, "OLD", 3, 0) == 3);
    CHECK(fsync(fd) == 0);
    expect_payload(fd, "OLD");
}

static void unlink_last(bool posix)
{
    int old_file = create_payload(FIRST, "old");
    int second_open = open(FIRST, O_RDWR);
    CHECK(second_open >= 0);
    CHECK(link(FIRST, SECOND) == 0);
    CHECK(unlink(SECOND) == 0);
    CHECK(descriptor_info(old_file).st_nlink == 1);
    absent(SECOND);

    errno = 0;
    int status = unlink(FIRST);
    if (posix) {
        CHECK(status == 0);
        absent(FIRST);
        CHECK(descriptor_info(old_file).st_nlink == 0);
        ino_t old_number = descriptor_info(old_file).st_ino;
        change_old_descriptor(old_file);
        expect_payload(second_open, "OLD");
        int fresh = create_payload(FIRST, "new");
        CHECK(descriptor_info(fresh).st_ino != old_number);
        CHECK(close(fresh) == 0);
        expect_name(FIRST, "new");
    } else {
        CHECK(status == -1 && errno == EBUSY);
        CHECK(descriptor_info(old_file).st_nlink == 1);
        expect_name(FIRST, "old");
        change_old_descriptor(old_file);
        expect_payload(second_open, "OLD");
        expect_name(FIRST, "OLD");
    }
    CHECK(close(second_open) == 0);
    CHECK(close(old_file) == 0);
    CHECK(unlink(FIRST) == 0);
    absent(FIRST);
}

static void replace_open(bool posix)
{
    int victim = create_payload(FIRST, "old");
    int source = create_payload(SOURCE, "new");
    ino_t source_number = descriptor_info(source).st_ino;
    CHECK(close(source) == 0);

    errno = 0;
    int status = rename(SOURCE, FIRST);
    if (posix) {
        CHECK(status == 0);
        absent(SOURCE);
        CHECK(descriptor_info(victim).st_nlink == 0);
        expect_name(FIRST, "new");
        change_old_descriptor(victim);
        expect_name(FIRST, "new");
        CHECK(close(victim) == 0);
    } else {
        CHECK(status == -1 && errno == EBUSY);
        CHECK(descriptor_info(victim).st_nlink == 1);
        expect_name(FIRST, "old");
        expect_name(SOURCE, "new");
        CHECK(close(victim) == 0);
        CHECK(rename(SOURCE, FIRST) == 0);
        absent(SOURCE);
        expect_name(FIRST, "new");
    }
    struct stat info;
    CHECK(stat(FIRST, &info) == 0 && info.st_ino == source_number);
    CHECK(unlink(FIRST) == 0);
    absent(FIRST);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    CHECK(!strcmp(argv[1], "guard") || !strcmp(argv[1], "posix"));
    bool posix = !strcmp(argv[1], "posix");
    unlink_last(posix);
    replace_open(posix);
    printf("OPEN_UNLINK_%s_OK\n", posix ? "POSIX" : "GUARD");
    return 0;
}
