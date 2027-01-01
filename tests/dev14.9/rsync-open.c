/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Run upstream rsync against destination files whose last links will
 * disappear while the parent retains open descriptors. The Linux probe
 * independently verifies the persisted result without needing rsync.
 */
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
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

static int create_payload(const char *path, const char *content)
{
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0640);
    CHECK(fd >= 0);
    size_t length = strlen(content);
    CHECK(write(fd, content, length) == (ssize_t)length);
    CHECK(fsync(fd) == 0);
    return fd;
}

static struct stat descriptor_stat(int fd)
{
    struct stat status;
    CHECK(fstat(fd, &status) == 0);
    return status;
}

static void expect(int fd, const char *content)
{
    char bytes[64] = {0};
    size_t length = strlen(content);
    CHECK(pread(fd, bytes, sizeof(bytes), 0) == (ssize_t)length);
    CHECK(memcmp(content, bytes, length) == 0);
}

static void run_rsync(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        execl("/usr/bin/rsync", "rsync", "-avH", "--delete",
            "/tmp/source/", "/mnt/destination/", (char *)NULL);
        perror("exec rsync");
        _exit(127);
    }
    int status;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void verify(void)
{
    int fd = open("/mnt/destination/replace", O_RDONLY);
    CHECK(fd >= 0);
    expect(fd, "new rsync content");
    struct stat info = descriptor_stat(fd), alias;
    CHECK((info.st_mode & 0777) == 0640 && info.st_nlink == 2);
    CHECK(stat("/mnt/destination/alias", &alias) == 0 && alias.st_ino == info.st_ino);
    CHECK(close(fd) == 0);
    errno = 0;
    CHECK(access("/mnt/destination/delete", F_OK) == -1 && errno == ENOENT);
    puts("RSYNC_OPEN_VERIFY_OK");
}

static void exercise(void)
{
    CHECK(mkdir("/tmp/source", 0755) == 0);
    CHECK(mkdir("/mnt/destination", 0755) == 0);
    int replaced = create_payload("/mnt/destination/replace", "old");
    int deleted = create_payload("/mnt/destination/delete", "gone");
    ino_t old_inode = descriptor_stat(replaced).st_ino;
    int source = create_payload("/tmp/source/replace", "new rsync content");
    CHECK(close(source) == 0);
    CHECK(link("/tmp/source/replace", "/tmp/source/alias") == 0);
    run_rsync();
    CHECK(descriptor_stat(replaced).st_nlink == 0);
    CHECK(descriptor_stat(deleted).st_nlink == 0);
    expect(replaced, "old");
    expect(deleted, "gone");
    CHECK(pwrite(replaced, "OLD", 3, 0) == 3 && fsync(replaced) == 0);
    CHECK(pwrite(deleted, "GONE", 4, 0) == 4 && fsync(deleted) == 0);
    expect(replaced, "OLD");
    expect(deleted, "GONE");
    struct stat info;
    CHECK(stat("/mnt/destination/replace", &info) == 0 && info.st_ino != old_inode);
    verify();
    CHECK(close(replaced) == 0 && close(deleted) == 0);
    /* A second transfer must not resurrect the removed inode. */
    run_rsync();
    verify();
    puts("RSYNC_OPEN_POSIX_OK");
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    if (!strcmp(argv[1], "exercise"))
        exercise();
    else if (!strcmp(argv[1], "verify"))
        verify();
    else
        CHECK(0);
    return 0;
}
