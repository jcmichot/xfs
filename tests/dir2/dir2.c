/* SPDX-License-Identifier: BSD-2-Clause */
/* Tests are confined to disposable guest mounts. */
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x)                                                                     \
	do {                                                                         \
		if (!(x))                                                            \
			err(1, "line %d %s", __LINE__, #x);                          \
	} while (0)
#define HIGH ((1LL << 44) + 7 * 4096 + 31)
static void
test_dir(int ag, int count, int write_mode)
{
	char dir[48], name[256], buf[64], tag[24];
	snprintf(dir, sizeof(dir), "/mnt/d%d", ag);
	CHECK(chdir(dir) == 0);
	printf("DIR %s count=%d\n", dir, count);
	for (int i = 0; i < count; i++) {
		int length = i % 3 == 0 ? 255 : (i % 3 == 1 ? 7 : 100);
		int prefix = snprintf(name, sizeof(name), "n%05d-", i);
		memset(name + prefix, 'a' + i % 26, length - prefix);
		name[length] = 0;
		int bytes = snprintf(tag, sizeof(tag), "%d/%d", ag, i);
		int fd = open(name, write_mode ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY,
			      0600);
		if (fd < 0)
			err(1, "ag=%d index=%d", ag, i);
		if (write_mode) {
			CHECK(write(fd, tag, bytes) == bytes);
			if (i == count - 1) {
				CHECK(pwrite(fd, "HIGH", 4, HIGH) == 4);
				CHECK(ftruncate(fd, HIGH + 2) == 0);
				CHECK(ftruncate(fd, HIGH + 4) == 0);
				CHECK(pwrite(fd, "GH", 2, HIGH + 2) == 2);
				CHECK(fsync(fd) == 0);
				CHECK(close(fd) == 0);
				fd = open(name, O_WRONLY | O_APPEND);
				CHECK(fd >= 0 && write(fd, "END", 3) == 3);
				CHECK(close(fd) == 0);
				fd = open(name, O_RDONLY);
				CHECK(fd >= 0);
			}
		}
		CHECK(pread(fd, buf, bytes, 0) == bytes && !memcmp(buf, tag, bytes));
		if (i == count - 1)
			CHECK(pread(fd, buf, 11, HIGH - 4) == 11 &&
			      !memcmp(buf, "\0\0\0\0HIGHEND", 11));
		CHECK(close(fd) == 0);
	}
	DIR *dp = opendir(".");
	CHECK(dp != NULL);
	struct dirent *entry;
	int seen = 0;
	errno = 0;
	while ((entry = readdir(dp)) != NULL)
		if (entry->d_name[0] == 'n')
			seen++;
	CHECK(!errno && seen == count);
	CHECK(closedir(dp) == 0);
	int fd = open("original", O_RDONLY);
	int bytes = snprintf(tag, sizeof(tag), "group%d\n", ag);
	CHECK(fd >= 0 && read(fd, buf, sizeof(buf)) == bytes &&
	      !memcmp(buf, tag, bytes));
	CHECK(close(fd) == 0);
	if (ag >= 1 && ag <= 3) {
		CHECK(access(ag == 1 ? "linux-7" : "linux-37", F_OK) < 0 &&
		      errno == ENOENT);
		CHECK(access("linux-8", F_OK) == 0);
	}
	printf("PASS d%d\n", ag);
}

int
main(int argc, char **argv)
{
	CHECK((argc == 3 || argc == 4) && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
	setbuf(stdout, NULL);
	int writing = !strcmp(argv[2], "write");
	if (argc == 4) {
		/* Start from an exhausted INOBT. Allocate three new chunks,
		 * then check that the Linux-created names are still present. */
		if (!strcmp(argv[3],"space")) { test_dir(atoi(argv[1]),1050,writing); return 0; }
		CHECK(!strcmp(argv[3], "16318") || !strcmp(argv[3], "24510"));
		test_dir(atoi(argv[1]), 130, writing);
		char name[32];
		struct stat st;
		if (writing)
			return 0;
#ifdef __linux__
		for (int i = 1; i <= atoi(argv[3]); i++) {
			snprintf(name, sizeof(name), "seed%d", i);
			CHECK(stat(name, &st) == 0 && S_ISREG(st.st_mode) &&
			      st.st_size == 0);
		}
#else
		snprintf(name, sizeof(name), "seed%s", argv[3]);
		CHECK(stat(name, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0);
#endif
		printf("SEED_OK %s\n", argv[3]);
		return 0;
	}
	test_dir(atoi(argv[1]), 1050, writing);
	test_dir(1, 28, writing);
	test_dir(2, 32, writing);
	test_dir(3, 64, writing);
	return 0;
}
