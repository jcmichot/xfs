/* SPDX-License-Identifier: BSD-2-Clause */
/* Construct an existing multi-level BMAP tree inside a disposable Linux VM. */
#define _FILE_OFFSET_BITS 64
#include <err.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
int main(int argc, char **argv)
{
	if (argc != 2 || access("/XFS_DISPOSABLE_GUEST", F_OK))
		return 99;
	int fd = open(argv[1], O_WRONLY);
	if (fd < 0)
		err(1, "open");
	for (int i = 300; i < 3600; i++)
		if (pwrite(fd, "DEEP", 4, (off_t)i * 8192) != 4)
			err(1, "write");
	if (fsync(fd) || close(fd))
		err(1, "flush");
	puts("DEEP_READY");
	return 0;
}
