/* SPDX-License-Identifier: BSD-2-Clause
 * Regression for mkstemp/fchmod and rsync-style metadata preservation.
 * Run as root only on the disposable /mnt filesystem in the guest.
 */
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const struct timespec dates[2] = {
    {1700000000, 123456789}, {1700000010, 987654321}
};
static const char data[] = "XFS metadata regression\n";

static void
check(const char *path, mode_t mode, uid_t uid, gid_t gid)
{
    struct stat st;
    if (stat(path, &st) < 0)
        err(1, "stat %s", path);
    if ((st.st_mode & 07777) != mode || st.st_uid != uid || st.st_gid != gid ||
        st.st_atim.tv_sec != dates[0].tv_sec || st.st_atim.tv_nsec != dates[0].tv_nsec ||
        st.st_mtim.tv_sec != dates[1].tv_sec || st.st_mtim.tv_nsec != dates[1].tv_nsec)
        errx(1, "%s: mode=%o uid=%u gid=%u atime=%lld.%09ld mtime=%lld.%09ld",
            path, st.st_mode & 07777, st.st_uid, st.st_gid,
            (long long)st.st_atim.tv_sec, st.st_atim.tv_nsec,
            (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
}

static uint64_t
used_inodes(void)
{
    struct statfs st;
    if (statfs("/mnt", &st) < 0)
        err(1, "statfs");
    if (!st.f_files || st.f_ffree < 0 || (uint64_t)st.f_ffree > st.f_files)
        errx(1, "invalid inode counters");
    uint64_t used = st.f_files - st.f_ffree;
    printf("INODES total=%ju used=%ju free=%jd\n",
        (uintmax_t)st.f_files, (uintmax_t)used, (intmax_t)st.f_ffree);
    return used;
}

static void
inode_growth(void)
{
    uint64_t first = used_inodes();
    char path[64];
    for (unsigned i = 0; i < 66; i++) {
        snprintf(path, sizeof(path), "/mnt/dir/f%02u", i);
        int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0 || close(fd) < 0)
            err(1, "inode growth %s", path);
    }
    if (used_inodes() != first + 66)
        errx(1, "inode count after create");
    if (unlink("/mnt/dir/f00") < 0)
        err(1, "unlink");
    if (used_inodes() != first + 65)
        errx(1, "inode count after unlink");
    puts("INODE_COUNTS_OK");
}

int
main(int argc, char **argv)
{
    if (argc != 2)
        errx(1, "use write, read, fault or recover");
    if (!strcmp(argv[1], "write")) {
        char tmp[] = "/mnt/.test.XXXXXX";
        int fd = mkstemp(tmp);
        if (fd < 0)
            err(1, "mkstemp");
        if (fchmod(fd, 0644) < 0)
            err(1, "fchmod");
        if (write(fd, data, sizeof(data)) != sizeof(data))
            err(1, "write");
        if (fchown(fd, 1234, 2345) < 0 || fchmod(fd, 0640) < 0 ||
            futimens(fd, dates) < 0 || close(fd) < 0)
            err(1, "file metadata");
        if (rename(tmp, "/mnt/file") < 0)
            err(1, "rename");
        if (mkdir("/mnt/dir", 0700) < 0)
            err(1, "mkdir");
        inode_growth();
        if (chown("/mnt/dir", 3456, 4567) < 0 ||
            chmod("/mnt/dir", 0750) < 0 ||
            utimensat(AT_FDCWD, "/mnt/dir", dates, 0) < 0 ||
            utimensat(AT_FDCWD, "/mnt", dates, 0) < 0)
            err(1, "directory metadata");
    } else if (!strcmp(argv[1], "fault")) {
        /* Stop after durable inode-core COMMIT, before the home write. */
        if (chmod("/mnt/file", 0604) == 0)
            errx(1, "fault injection did not stop");
        puts("METADATA_FAULT_OK");
        return 0;
    } else if (!strcmp(argv[1], "recover")) {
        check("/mnt/file", 0604, 1234, 2345);
        puts("METADATA_RECOVER_OK");
        return 0;
    } else if (strcmp(argv[1], "read")) {
        errx(1, "unknown test");
    }
    if (used_inodes() != 70)
        errx(1, "unexpected final inode count");
    check("/mnt/file", 0640, 1234, 2345);
    check("/mnt/dir", 0750, 3456, 4567);
    check("/mnt", 0755, 0, 0);
    int fd = open("/mnt/file", O_RDONLY);
    char buf[sizeof(data)];
    if (fd < 0 || read(fd, buf, sizeof(buf)) != sizeof(buf) ||
        memcmp(buf, data, sizeof(data)) || close(fd) < 0)
        errx(1, "data mismatch");
    puts("METADATA_OK");
    return 0;
}
