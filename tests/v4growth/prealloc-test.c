/* SPDX-License-Identifier: BSD-2-Clause */
/* FreeBSD / Linux verification of writes to an existing unwritten extent
 * beyond the Linux-created EOF, followed by append and truncate. */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#define HIGH ((1LL << 44) + 32 * 4096LL)
#define REQUIRE(condition) do { if (!(condition)) err(1, "%s", #condition); } while (0)

static void
verify_bytes(int descriptor, off_t offset, const char *expected, size_t length)
{
    char buffer[32];
    REQUIRE(length <= sizeof(buffer));
    REQUIRE(pread(descriptor, buffer, length, offset) == (ssize_t)length);
    REQUIRE(!memcmp(buffer, expected, length));
}
int main(int argc, char **argv)
{
    REQUIRE(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    int writing = !strcmp(argv[2], "write");
    REQUIRE(writing || !strcmp(argv[2], "read"));
    REQUIRE(chdir(argv[1]) == 0);
    const char *names[] = {"prealloc-keep", "prealloc-truncate"};
    for (unsigned index = 0; index < 2; index++) {
        int descriptor = open(names[index], writing ? O_RDWR : O_RDONLY);
        REQUIRE(descriptor >= 0);
        if (writing) {
            struct stat inode_status;
            REQUIRE(fstat(descriptor, &inode_status) == 0 && inode_status.st_size == 4);
            verify_bytes(descriptor, 0, "BASE", 4);
            REQUIRE(pwrite(descriptor, "DATA", 4, HIGH + 11) == 4);
            verify_bytes(descriptor, HIGH + 7, "\0\0\0\0DATA", 8);
            REQUIRE(close(descriptor) == 0);
            descriptor = open(names[index], O_WRONLY | O_APPEND);
            REQUIRE(descriptor >= 0 && write(descriptor, "END", 3) == 3);
            REQUIRE(close(descriptor) == 0);
            descriptor = open(names[index], O_RDWR);
            REQUIRE(descriptor >= 0);
            if (index) {
                REQUIRE(ftruncate(descriptor, 2) == 0);
                REQUIRE(ftruncate(descriptor, 8192) == 0);
            }
            REQUIRE(fsync(descriptor) == 0);
        }
        if (index) {
            verify_bytes(descriptor, 0, "BA\0\0", 4);
            verify_bytes(descriptor, 4096, "\0\0\0\0", 4);
            struct stat inode_status;
            REQUIRE(fstat(descriptor, &inode_status) == 0 && inode_status.st_size == 8192);
        } else {
            verify_bytes(descriptor, 0, "BASE", 4);
            verify_bytes(descriptor, 4096, "\0\0\0\0", 4);
            verify_bytes(descriptor, HIGH + 7, "\0\0\0\0DATAEND", 11);
        }
        REQUIRE(close(descriptor) == 0);
    }
    puts("PREALLOC_PASS");
    return 0;
}
