/* SPDX-License-Identifier: BSD-2-Clause */
/* Disposable FreeBSD guest. Inspect data and hole boundaries on both mounts. */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x)                                                                     \
	do {                                                                         \
		if (!(x))                                                            \
			err(1, "line %d, %s", __LINE__, #x);                         \
	} while (0)
#define BS 4096
#define HIGH ((1LL << 44) + 7 * BS + 31)

static void
check_data(int fd, off_t off, const char *want, size_t len)
{
	char data[BS];
	CHECK(len <= sizeof(data));
	CHECK(pread(fd, data, len, off) == (ssize_t)len);
	if (memcmp(data, want, len))
		errx(1, "data mismatch at %lld", (long long)off);
}

static void
linux_file(int write_test)
{
	int fd = open("original", write_test ? O_RDWR : O_RDONLY);
	CHECK(fd >= 0);
	if (write_test) {
		check_data(fd, 20 * BS, "LINUX", 5);
		check_data(fd, 21 * BS, "\0\0\0\0\0", 5);
		CHECK(pwrite(fd, "BSD", 3, 20 * BS) == 3);
		CHECK(pwrite(fd, "INIT", 4, 21 * BS + 17) == 4);
		CHECK(pwrite(fd, "HIGH", 4, HIGH) == 4);
		CHECK(fsync(fd) == 0);
		CHECK(close(fd) == 0);
		fd = open("original", O_WRONLY | O_APPEND);
		CHECK(fd >= 0 && write(fd, "TAIL", 4) == 4);
		CHECK(close(fd) == 0);
		fd = open("original", O_RDONLY);
		CHECK(fd >= 0);
	}
	for (int i = 1; i < 300; i++)
		check_data(fd, 2 * i * BS, i == 10 ? "BSDUX" : "LINUX", 5);
	char block[BS] = {0};
	memcpy(block + 17, "INIT", 4);
	check_data(fd, 21 * BS, block, BS);
	check_data(fd, HIGH - 4, "\0\0\0\0HIGHTAIL", 12);
	CHECK(close(fd) == 0);
	puts("LINUX_BMAP_OK");
}

static void
new_file(int write_test, int count)
{
	int fd =
	    open("fragment", write_test ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
	CHECK(fd >= 0);
	if (write_test) {
		for (int i = 0; i < count; i++) {
			if (pwrite(fd, "DATA", 4, 2 * i * BS) != 4)
				err(1, "extent %d", i + 1);
		}
		CHECK(fsync(fd) == 0);
	}
	for (int i = 0; i < count; i++) {
		check_data(fd, 2 * i * BS, "DATA", 4);
		if (i)
			check_data(fd, (2 * i - 1) * BS, "\0\0\0\0", 4);
	}
	CHECK(close(fd) == 0);
	printf("NEW_BMAP_OK %d\n", count);
}

static void
collapse(int write_test)
{
	int fd =
	    open("collapse", write_test ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY, 0600);
	CHECK(fd >= 0);
	if (write_test) {
		for (int i = 0; i < 260; i++)
			CHECK(pwrite(fd, "TEST", 4, 2 * i * BS) == 4);
		CHECK(ftruncate(fd, 60 * BS + 2) == 0);
		check_data(fd, 60 * BS, "TE", 2);
		CHECK(ftruncate(fd, 2 * BS + 2) == 0);
		CHECK(ftruncate(fd, 4 * BS) == 0);
		CHECK(fsync(fd) == 0);
	}
	check_data(fd, 0, "TEST", 4);
	check_data(fd, 2 * BS, "TE\0\0", 4);
	CHECK(close(fd) == 0);
	puts("COLLAPSE_OK");
}

static void
deep_file(int wr)
{
	int fd = open("original", wr ? O_RDWR : O_RDONLY);
	CHECK(fd >= 0);
	if (wr) {
		check_data(fd, 3600 * BS, "DEEP", 4);
		CHECK(pwrite(fd, "EDIT", 4, 3600 * BS) == 4);
		CHECK(pwrite(fd, "FILL", 4, 3601 * BS + 11) == 4);
		for (int i = 0; i < 300; i++)
			CHECK(pwrite(fd, "TAIL", 4, HIGH + 2 * i * BS) == 4);
		CHECK(close(fd) == 0);
		fd = open("original", O_WRONLY | O_APPEND);
		CHECK(fd >= 0 && write(fd, "END", 3) == 3);
		CHECK(close(fd) == 0);
		fd = open("original", O_RDWR);
		CHECK(fd >= 0);
		off_t last = HIGH + 598 * BS;
		check_data(fd, last, "TAILEND", 7);
		CHECK(ftruncate(fd, last + 2) == 0);
		CHECK(ftruncate(fd, last + 7) == 0);
		CHECK(fsync(fd) == 0);
	}
	check_data(fd, 3600 * BS, "EDIT", 4);
	check_data(fd, 3601 * BS + 9, "\0\0FILL\0\0", 8);
	check_data(fd, 7198 * BS, "DEEP", 4);
	for (int i = 0; i < 299; i++)
		check_data(fd, HIGH + 2 * i * BS, "TAIL", 4);
	check_data(fd, HIGH + 598 * BS, "TA\0\0\0\0\0", 7);
	CHECK(close(fd) == 0);
	puts("DEEP_OK");
}

int
main(int argc, char **argv)
{
	CHECK(argc == 4 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
	CHECK(chdir(argv[1]) == 0);
	setbuf(stdout, NULL);
	int wr = !strcmp(argv[2], "write");
	if (!strcmp(argv[3], "deep"))
		deep_file(wr);
	else if (!strcmp(argv[3], "v4")) {
		linux_file(wr);
		new_file(wr, 521);
		collapse(wr);
	} else
		new_file(wr, 40);
	return 0;
}
