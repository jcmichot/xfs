/* SPDX-License-Identifier: BSD-2-Clause
 * Direct syscall regression for rsync-style temporary-file replacement.
 * Build on FreeBSD or Linux. Run only on a disposable image at /mnt. */
#include <sys/stat.h>
#ifdef __FreeBSD__
#include <sys/param.h>
#include <sys/mount.h>
#else
#include <sys/vfs.h>
#endif
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) err(1, "line %d %s", __LINE__, #expr); } while (0)
static const char *names[] = {"short", "block", "leaf", "node", "large"};
static const unsigned population[] = {2, 20, 140, 475, 2400};

static void
name(char *path, size_t capacity, unsigned dir, const char *suffix)
{
    CHECK(snprintf(path, capacity, "/mnt/%s/%s", names[dir], suffix) <
        (int)capacity);
}

static struct stat
info(const char *path)
{
    struct stat st;
    if (stat(path, &st))
        err(1, "stat %s", path);
    return st;
}

/* Linux and FreeBSD both use POSIX rename semantics; inode identity must
 * follow the new name and the original source name must disappear. */
static void
moved(const char *from, const char *to)
{
    ino_t ino = info(from).st_ino;
    if (rename(from, to))
        err(1, "rename %s -> %s", from, to);
    CHECK(info(to).st_ino == ino);
    CHECK(access(from, F_OK) == -1 && errno == ENOENT);
}

static void
put(char *path, unsigned value, int temp)
{
    unsigned char buf[8192];
    memset(buf, value, sizeof(buf));
    int fd;
    if (temp) {
        /* mkstemp(3), fchmod(2), futimens(2): typical rsync sequence. */
        fd = mkstemp(path);
    } else {
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    }
    if (fd < 0)
        err(1, "create %s", path);
    if (value) {
        CHECK(write(fd, buf, sizeof(buf)) == sizeof(buf));
        /* Force Linux's delayed allocation for fragmented fixtures. */
        if (value == 0x11)
            CHECK(fsync(fd) == 0);
        if (temp) {
            struct timespec ts[2] = {{1700000000, 123000000}, {1700000000, 123000000}};
            CHECK(fchmod(fd, 0644) == 0);
            CHECK(futimens(fd, ts) == 0);
        }
    }
    CHECK(close(fd) == 0);
}

static void
verify(const char *path, unsigned value)
{
    unsigned char buf[8192];
    struct stat st = info(path);
    CHECK(st.st_size == (off_t)sizeof(buf));
    CHECK((st.st_mode & 0777) == 0644);
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(read(fd, buf, sizeof(buf)) == sizeof(buf));
    for (size_t j = 0; j < sizeof(buf); j++)
        CHECK(buf[j] == value);
    CHECK(close(fd) == 0);
}

static void
seed(int fragmented)
{
    char path[512], suffix[256];
    for (unsigned d = 0; d < sizeof(names) / sizeof(*names); d++) {
        name(path, sizeof(path), d, "");
        CHECK(mkdir(path, 0755) == 0);
        for (unsigned i = 0; i < population[d]; i++) {
            int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", i);
            unsigned len = d == 4 ? 180 : 40;
            memset(suffix + prefix, 'a' + i % 26, len - prefix);
            suffix[len] = 0;
            name(path, sizeof(path), d, suffix);
            put(path, fragmented && d == 4 ? 0x11 : 0, 0);
        }
        name(path, sizeof(path), d, "");
        printf("SEEDED %s size=%jd inode=%ju\n", names[d],
            (intmax_t)info(path).st_size, (uintmax_t)info(path).st_ino);
    }
}

/* Extend the Linux-created directory until its BMAP root necessarily
 * refers to multiple leaves (more than 251 extent records). */
static void
extend(void)
{
    char path[512], suffix[256];
    for (unsigned i = population[4]; i < 6500; i++) {
        int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", i);
        memset(suffix + prefix, 'a' + i % 26, 180 - prefix);
        suffix[180] = 0;
        name(path, sizeof(path), 4, suffix);
        put(path, 0x11, 0);
    }
    name(path, sizeof(path), 4, "");
    printf("EXTEND_OK size=%jd\n", (intmax_t)info(path).st_size);
}

static void
run(void)
{
    char src[512], dst[512], suffix[64];
    unsigned n = sizeof(names) / sizeof(*names);
    for (unsigned d = 0; d < n; d++) {
        /* First copy, then update existing files repeatedly. */
        unsigned copies = d == 0 ? 2 : 25;
        for (unsigned j = 0; j < copies; j++) {
            snprintf(suffix, sizeof(suffix), "rsync-%03u", j);
            name(dst, sizeof(dst), d, suffix);
            for (unsigned pass = 0; pass < 2; pass++) {
                snprintf(suffix, sizeof(suffix), ".rsync-%03u.XXXXXX", j);
                name(src, sizeof(src), d, suffix);
                put(src, pass ? 0x72 : 0x41, 1);
                moved(src, dst);
                verify(dst, pass ? 0x72 : 0x41);
            }
        }
        printf("LOCAL_OK %s count=%u\n", names[d], copies);
    }
    for (unsigned d = 0; d < n; d++) {
        unsigned other = (d + 1) % n;
        snprintf(suffix, sizeof(suffix), "into-%s", names[other]);
        name(src, sizeof(src), d, suffix);
        snprintf(suffix, sizeof(suffix), "from-%s", names[d]);
        name(dst, sizeof(dst), other, suffix);
        put(src, 0x33, 0);
        moved(src, dst);
        verify(dst, 0x33);
        put(src, 0x55, 0);
        moved(src, dst);
        verify(dst, 0x55);
        printf("CROSS_OK %s -> %s\n", names[d], names[other]);
    }
}

static void
readback(void)
{
    char path[512], suffix[64];
    unsigned n = sizeof(names) / sizeof(*names);
    for (unsigned d = 0; d < n; d++) {
        unsigned copies = d == 0 ? 2 : 25;
        for (unsigned j = 0; j < copies; j++) {
            snprintf(suffix, sizeof(suffix), "rsync-%03u", j);
            name(path, sizeof(path), d, suffix);
            verify(path, 0x72);
        }
        snprintf(suffix, sizeof(suffix), "from-%s", names[(d + n - 1) % n]);
        name(path, sizeof(path), d, suffix);
        verify(path, 0x55);
    }
    puts("READBACK_OK");
}

/* Verify every original populated filler after FreeBSD's namespace
 * transactions and after Linux remount, not just the newly copied data. */
static void
read_fragmented(void)
{
    char path[512], suffix[256];
    for (unsigned i = 0; i < 6500; i++) {
        int prefix = snprintf(suffix, sizeof(suffix), "filler-%05u-", i);
        memset(suffix + prefix, 'a' + i % 26, 180 - prefix);
        suffix[180] = 0;
        name(path, sizeof(path), 4, suffix);
        verify(path, 0x11);
    }
    puts("ORIGINAL_CONTENTS_OK 6500");
    readback();
}

/* A separate fixture exercises the durable rename commit before any
 * home metadata writes. The guest is mounted with stopcommit. */
static void
fault_prepare(void)
{
    char from[] = "/mnt/short/fault-source";
    char to[] = "/mnt/leaf/fault-target";
    put(from, 0x61, 0);
    put(to, 0x62, 0);
}

static void
fault_rename(void)
{
    CHECK(rename("/mnt/short/fault-source", "/mnt/leaf/fault-target") == -1);
    CHECK(errno == EIO);
    puts("FAULT_COMMIT_RETURNED_EIO");
}

static void
fault_read(void)
{
    verify("/mnt/leaf/fault-target", 0x61);
    CHECK(access("/mnt/short/fault-source", F_OK) == -1 && errno == ENOENT);
    puts("FAULT_REPLAY_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed"))
        seed(0);
    else if (!strcmp(argv[1], "seed-fragmented"))
        seed(1);
    else if (!strcmp(argv[1], "extend"))
        extend();
    else if (!strcmp(argv[1], "run"))
        run();
    else if (!strcmp(argv[1], "read"))
        readback();
    else if (!strcmp(argv[1], "read-fragmented"))
        read_fragmented();
    else if (!strcmp(argv[1], "fault-prepare"))
        fault_prepare();
    else if (!strcmp(argv[1], "fault-rename"))
        fault_rename();
    else if (!strcmp(argv[1], "fault-read"))
        fault_read();
    else
        errx(1, "use seed, run, or read");
    return 0;
}
