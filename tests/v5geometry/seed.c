/* SPDX-License-Identifier: BSD-2-Clause */
/* Linux guest only: select a directory and regular inodes in the last AG.
 * The inode encoding is independent of the AG's physical stride. */
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) \
    err(1, "line %d: %s", __LINE__, #condition); } while (0)

int
main(int argc, char **argv)
{
    CHECK(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    unsigned inode_ag_shift = (unsigned)strtoul(argv[1], NULL, 10);
    unsigned last_ag = (unsigned)strtoul(argv[2], NULL, 10);
    CHECK(inode_ag_shift < 64 && last_ag > 0);
    CHECK(chdir("/mnt") == 0);
    char directory[32];
    struct stat status;
    unsigned match = 0;
    for (unsigned index = 0; index < 512; index++) {
        snprintf(directory, sizeof(directory), "seed-%04u", index);
        CHECK(mkdir(directory, 0700) == 0);
        CHECK(stat(directory, &status) == 0);
        if ((uint64_t)status.st_ino >> inode_ag_shift == last_ag) {
            match = 1;
            break;
        }
    }
    CHECK(match);
    CHECK(rename(directory, "last-ag") == 0);
    CHECK(chdir("last-ag") == 0);
    const char *names[] = {"fragment", "truncate", "fault"};
    unsigned char data[4096];
    for (unsigned index = 0; index < sizeof(data); index++)
        data[index] = (index * 13 + 19) % 251;
    for (unsigned index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
        int descriptor = open(names[index], O_CREAT | O_EXCL | O_RDWR, 0600);
        CHECK(descriptor >= 0);
        CHECK(fstat(descriptor, &status) == 0);
        CHECK((uint64_t)status.st_ino >> inode_ag_shift == last_ag);
        CHECK(write(descriptor, data, sizeof(data)) == sizeof(data));
        CHECK(fsync(descriptor) == 0);
        CHECK(close(descriptor) == 0);
        printf("SEEDED %s inode %ju in AG %u\n", names[index],
            (uintmax_t)status.st_ino, last_ag);
    }
    return 0;
}
