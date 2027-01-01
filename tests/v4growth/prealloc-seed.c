/* SPDX-License-Identifier: BSD-2-Clause */
/* Debian guest: make unwritten extents beyond EOF in the final AG. */
#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#define HIGH ((1LL << 44) + 32 * 4096LL)
#define REQUIRE(condition) do { if (!(condition)) err(1, "%s", #condition); } while (0)
int main(int argc, char **argv)
{
    REQUIRE(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    REQUIRE(chdir(argv[1]) == 0);
    const char *names[] = {"prealloc-keep", "prealloc-truncate"};
    for (unsigned index = 0; index < 2; index++) {
        int descriptor = open(names[index], O_RDWR | O_CREAT | O_EXCL, 0600);
        REQUIRE(descriptor >= 0);
        REQUIRE(write(descriptor, "BASE", 4) == 4);
        REQUIRE(fallocate(descriptor, FALLOC_FL_KEEP_SIZE, 4096, 8 * 4096) == 0);
        REQUIRE(fallocate(descriptor, FALLOC_FL_KEEP_SIZE, HIGH, 16 * 4096) == 0);
        struct stat inode_status;
        REQUIRE(fstat(descriptor, &inode_status) == 0 && inode_status.st_size == 4);
        REQUIRE(fsync(descriptor) == 0 && close(descriptor) == 0);
    }
    puts("LINUX_PREALLOC_READY");
    return 0;
}
