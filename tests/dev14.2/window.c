/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * V4 boundary regression: Linux creates initialized data followed by
 * unwritten extents and holes beyond EOF, then FreeBSD writes across
 * them. Only run inside a disposable guest with its test image at /mnt.
 */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <sys/types.h>
#include <sys/stat.h>
#ifdef __linux__
#include <linux/falloc.h>
#include <sys/statvfs.h>
#else
#include <sys/mount.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK 4096
#define HIGH (INT64_C(1) << 44)

static void require(int ok, const char *description)
{
    if (!ok) {
        fprintf(stderr, "%s: %s\n", description, strerror(errno));
        exit(1);
    }
}

static void write_at(int fd, const void *buf, size_t length, off_t offset)
{
    require(pwrite(fd, buf, length, offset) == (ssize_t)length, "pwrite");
}

static void expect_at(int fd, const void *expected, size_t length, off_t offset)
{
    unsigned char *actual = malloc(length);
    require(actual != NULL, "malloc");
    require(pread(fd, actual, length, offset) == (ssize_t)length, "pread");
    require(!memcmp(actual, expected, length), "content mismatch");
    free(actual);
}

static void expect_zero(int fd, size_t length, off_t offset)
{
    void *zeros = calloc(1, length);
    require(zeros != NULL, "calloc");
    expect_at(fd, zeros, length, offset);
    free(zeros);
}

static int open_file(const char *name, int flags, unsigned group, unsigned shift)
{
    int fd = open(name, flags, 0644);
    struct stat status;
    require(fd >= 0, name);
    require(fstat(fd, &status) == 0, "fstat");
    require((uint64_t)status.st_ino >> shift == group, "inode not in expected AG");
    return fd;
}

#ifdef __linux__
static void seed(unsigned group, unsigned shift)
{
    char path[64];
    for (unsigned i = 0; i <= group; i++) {
        snprintf(path, sizeof(path), "/mnt/d%u", i);
        require(mkdir(path, 0755) == 0, "mkdir");
    }
    require(chdir(path) == 0, "chdir");
    int fd = open_file("window-inline", O_RDWR | O_CREAT | O_EXCL, group, shift);
    write_at(fd, "HEAD", 4, 0);
    require(fallocate(fd, FALLOC_FL_KEEP_SIZE, HIGH + 2 * BLOCK, 2 * BLOCK) == 0,
        "inline preallocation 1");
    require(fallocate(fd, FALLOC_FL_KEEP_SIZE, HIGH + 7 * BLOCK, 3 * BLOCK) == 0,
        "inline preallocation 2");
    require(fsync(fd) == 0 && close(fd) == 0, "sync inline");

    fd = open_file("window-tree", O_RDWR | O_CREAT | O_EXCL, group, shift);
    write_at(fd, "HEAD", 4, 0);
    for (unsigned i = 0; i < 600; i++)
        require(fallocate(fd, FALLOC_FL_KEEP_SIZE,
            HIGH + (off_t)i * 4 * BLOCK, 2 * BLOCK) == 0, "tree preallocation");
    require(fsync(fd) == 0 && close(fd) == 0, "sync tree");
    puts("WINDOW_SEED_PASS");
}
#endif

static void span(const char *name, off_t start, size_t length, unsigned group,
    unsigned shift, int mutate)
{
    unsigned char *expected = malloc(length);
    require(expected != NULL, "malloc span");
    for (size_t i = 0; i < length; i++)
        expected[i] = (unsigned char)((i * 7 + 31) % 251);
    int fd = open_file(name, mutate ? O_RDWR : O_RDONLY, group, shift);
    size_t change = 3 * BLOCK - 11, change_length = 2 * BLOCK + 19;
    if (mutate) {
        write_at(fd, expected, length, start);
        expect_at(fd, expected, length, start);
    }
    memset(expected + change, 0x5a, change_length);
    if (mutate) {
        write_at(fd, expected + change, change_length, start + change);
        require(fsync(fd) == 0 && close(fd) == 0, "sync span");
        fd = open_file(name, O_WRONLY | O_APPEND, group, shift);
        require(write(fd, "APPEND!", 7) == 7, "append");
        require(fsync(fd) == 0 && close(fd) == 0, "sync append");
        fd = open_file(name, O_RDONLY, group, shift);
    }
    struct stat status;
    require(fstat(fd, &status) == 0 && status.st_size == start + (off_t)length + 7,
        "span size");
    expect_at(fd, "HEAD", 4, 0);
    expect_zero(fd, 32, start - 32);
    expect_at(fd, expected, length, start);
    expect_at(fd, "APPEND!", 7, start + length);
    require(close(fd) == 0, "close span");
    free(expected);
}

static void new_file(unsigned group, unsigned shift, int mutate)
{
    unsigned char data[2 * BLOCK];
    memset(data, 0x43, sizeof(data));
    if (mutate) {
        int fd = open_file("window-new", O_RDWR | O_CREAT | O_EXCL, group, shift);
        write_at(fd, data, sizeof(data), 0);
        write_at(fd, "CROSS", 5, sizeof(data) - 2);
        require(close(fd) == 0, "close before append");
        fd = open_file("window-new", O_RDWR | O_APPEND, group, shift);
        require(write(fd, "END", 3) == 3, "new append");
        expect_at(fd, "CROSSEND", 8, sizeof(data) - 2);
        require(ftruncate(fd, 123) == 0 && ftruncate(fd, sizeof(data)) == 0,
            "shrink and regrow");
        require(close(fd) == 0, "close append");
        fd = open_file("window-new", O_RDWR, group, shift);
        write_at(fd, "HIGH", 4, HIGH + 33);
        require(fsync(fd) == 0 && close(fd) == 0, "sync sparse");
    }
    int fd = open_file("window-new", O_RDONLY, group, shift);
    struct stat status;
    require(fstat(fd, &status) == 0 && status.st_size == HIGH + 37, "sparse size");
    expect_at(fd, data, 123, 0);
    expect_zero(fd, sizeof(data) - 123, 123);
    expect_zero(fd, 4, HIGH + 29);
    expect_at(fd, "HIGH", 4, HIGH + 33);
    require(close(fd) == 0, "close new");
}

int main(int argc, char **argv)
{
    require(access("/XFS_DISPOSABLE_GUEST", F_OK) == 0, "disposable guest only");
    require(argc >= 4, "usage: seed|write|read AG inode_shift [boundary]");
    unsigned group = (unsigned)strtoul(argv[2], NULL, 10);
    unsigned shift = (unsigned)strtoul(argv[3], NULL, 10);
    require(shift < 64, "inode shift");
#ifdef __linux__
    if (!strcmp(argv[1], "seed")) {
        seed(group, shift);
        return 0;
    }
#endif
    require(argc == 5, "boundary key required");
    uint64_t boundary = strtoull(argv[4], NULL, 10);
    require(boundary >= (uint64_t)HIGH / BLOCK + 3 &&
        boundary < INT64_MAX / BLOCK, "boundary range");
    int mutate = !strcmp(argv[1], "write");
    require(mutate || !strcmp(argv[1], "read"), "command");
    char path[64];
    snprintf(path, sizeof(path), "/mnt/d%u", group);
    require(chdir(path) == 0, "chdir");
#ifndef __linux__
    struct statfs before, after;
    require(statfs(".", &before) == 0, "statfs before");
#endif
    span("window-inline", HIGH + BLOCK - 17, 14 * BLOCK + 51, group, shift, mutate);
    span("window-tree", (off_t)(boundary - 3) * BLOCK + 17, 12 * BLOCK + 101,
        group, shift, mutate);
    new_file(group, shift, mutate);
#ifndef __linux__
    require(statfs(".", &after) == 0, "statfs after");
    require(after.f_ffree >= 0 && before.f_ffree >= 0 &&
        after.f_files >= (uint64_t)after.f_ffree && before.f_files >= (uint64_t)before.f_ffree,
        "statfs inode counts");
    if (mutate)
        require(after.f_files - after.f_ffree == before.f_files - before.f_ffree + 1,
            "allocated inode count");
    printf("STATFS total=%ju used=%ju free_blocks=%ju\n",
        (uintmax_t)after.f_files, (uintmax_t)(after.f_files - after.f_ffree),
        (uintmax_t)after.f_bfree);
#endif
    puts("WINDOW_PASS");
    return 0;
}
