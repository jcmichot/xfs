/* SPDX-License-Identifier: BSD-2-Clause */
/* Force one file to leave its home AG and then shrink across both AGs. */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) err(1, "%s", #x); } while (0)
#define MIB (1024 * 1024)
static unsigned char buf[MIB];

int main(void)
{
	CHECK(access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
	int fd = open("/mnt/span", O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0);
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < 105; i++) {
			memset(buf, pass * 110 + i, sizeof(buf));
			CHECK(write(fd, buf, sizeof(buf)) == sizeof(buf));
		}
		CHECK(fsync(fd) == 0);
		for (int i = 104; i >= 0; i--) {
			CHECK(pread(fd, buf, MIB, (off_t)i * MIB) == MIB);
			for (int j = 0; j < MIB; j++)
				CHECK(buf[j] == pass * 110 + i);
		}
		if (pass == 0) {
			CHECK(ftruncate(fd, 0) == 0);
			CHECK(lseek(fd, 0, SEEK_SET) == 0);
		}
	}
	CHECK(close(fd) == 0);
	puts("SPAN_OK");
	return 0;
}
