/* SPDX-License-Identifier: BSD-2-Clause */
/* Independent persisted-content check for tests/large/exercise.c. */
#define _FILE_OFFSET_BITS 64
#include <sys/stat.h>
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) err(1, "%s", #x); } while (0)

int main(void)
{
    CHECK(access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    const off_t far = (INT64_C(1) << 44) + 4096 + 31;
    unsigned char data[8192];
    struct stat status;
    int fd = open("/mnt/check", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(fstat(fd, &status) == 0 && status.st_size == far + 4);
    CHECK(pread(fd, data, sizeof(data), 0) == sizeof(data));
    for (unsigned i = 0; i < sizeof(data); i++)
        CHECK(data[i] == (i < 123 ? (i * 13 + 19) % 251 : 0));
    CHECK(pread(fd, data, 8, far - 4) == 8);
    CHECK(!memcmp(data, "\0\0\0\0HIGH", 8));
    CHECK(close(fd) == 0);
    for (unsigned i = 0; i < 55; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/mnt/g%u", i);
        fd = open(path, O_RDONLY);
        CHECK(fd >= 0);
        CHECK(fstat(fd, &status) == 0 && status.st_size == 4096);
        CHECK(read(fd, data, 4096) == 4096);
        for (unsigned j = 0; j < 4096; j++)
            CHECK(data[j] == (j * 13 + 19) % 251);
        CHECK(close(fd) == 0);
    }
    puts("V5_READ_PASS 55 files, sparse and truncated payload");
    return 0;
}
