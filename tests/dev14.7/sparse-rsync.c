/* SPDX-License-Identifier: BSD-2-Clause */
/* Deterministic fixtures and independent verification for real rsync.
 * All paths are under /tmp or a disposable guest XFS mount. */
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIB ((off_t)1024 * 1024)
#define DENSE_SIZE (8 * MIB)
#define BUFFER_SIZE (128 * 1024)
#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, \
		    #condition, strerror(errno)); \
		exit(1); \
	} \
} while (0)

struct segment {
	off_t offset;
	size_t length;
	unsigned char seed;
};
static const struct segment initial[] = {
	{0, 4096, 9},
	{3 * MIB + 123, 4096, 31},
	{32 * MIB + 7, 8192, 67},
	{60 * MIB + 23, 4096, 121},
};
static const struct segment updated[] = {
	{0, 4096, 9},
	{3 * MIB + 123, 4096, 47},
	{40 * MIB + 7, 8192, 73},
	{64 * MIB + 101, 4096, 129},
};
static const unsigned segments = sizeof(initial) / sizeof(initial[0]);

static void path_join(char path[512], const char *root, const char *name)
{
	int size = snprintf(path, 512, "%s/%s", root, name);
	CHECK(size > 0 && size < 512);
}
static unsigned char pattern(off_t offset, unsigned seed)
{
	return 1 + (unsigned)(((uint64_t)offset * 37 + seed * 13) % 255);
}
static void write_data(int fd, off_t offset, size_t bytes, unsigned seed)
{
	unsigned char data[4096];
	while (bytes) {
		size_t amount = bytes > sizeof(data) ? sizeof(data) : bytes;
		for (size_t index = 0; index < amount; index++)
			data[index] = pattern(offset + index, seed);
		CHECK(pwrite(fd, data, amount, offset) == (ssize_t)amount);
		offset += amount;
		bytes -= amount;
	}
}
static void set_metadata(int fd, bool changed)
{
	const struct timespec time[2] = {
		{.tv_sec = changed ? 1700000100 : 1700000000, .tv_nsec = 0},
		{.tv_sec = changed ? 1700000100 : 1700000000, .tv_nsec = 0}
	};
	CHECK(fchmod(fd, changed ? 0640 : 0600) == 0);
	CHECK(futimens(fd, time) == 0);
	CHECK(fsync(fd) == 0);
}
static void make_dense(const char *root, bool changed)
{
	char path[512];
	path_join(path, root, "00-resume.dat");
	int fd = open(path, O_WRONLY | O_CREAT | (changed ? 0 : O_EXCL), 0600);
	CHECK(fd >= 0);
	if (changed) {
		/* A small interior change, with stable length, for delta transfer. */
		write_data(fd, 2 * MIB + 123, 4096, 84);
	} else
		write_data(fd, 0, DENSE_SIZE, 27);
	set_metadata(fd, changed);
	CHECK(close(fd) == 0);
}
static off_t sparse_size(bool changed)
{
	return changed ? 68 * MIB + 257 : 64 * MIB + 123;
}
static void make_sparse(const char *root, bool changed)
{
	char path[512];
	path_join(path, root, "01-sparse.dat");
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	const struct segment *layout = changed ? updated : initial;
	for (unsigned index = 0; index < segments; index++)
		write_data(fd, layout[index].offset, layout[index].length,
		    layout[index].seed);
	CHECK(ftruncate(fd, sparse_size(changed)) == 0);
	set_metadata(fd, changed);
	CHECK(close(fd) == 0);
}
static void make_small(const char *root, const char *name, off_t length, bool changed)
{
	char path[512];
	path_join(path, root, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	write_data(fd, 0, length, 39);
	set_metadata(fd, changed);
	CHECK(close(fd) == 0);
}
static void fixture(const char *root, bool changed)
{
	char path[512];
	if (!changed)
		CHECK(mkdir(root, 0755) == 0);
	make_dense(root, changed);
	make_sparse(root, changed);
	make_small(root, "truncate.dat", changed ? 103 : 16384, changed);
	if (changed) {
		path_join(path, root, "delete.dat");
		CHECK(unlink(path) == 0);
		make_small(root, "new.dat", 4097, true);
	} else
		make_small(root, "delete.dat", 4097, false);
	printf("SOURCE_READY changed=%d\n", changed);
}
static unsigned char expected_byte(off_t offset, const struct segment *layout,
    unsigned count)
{
	for (unsigned index = 0; index < count; index++)
		if (offset >= layout[index].offset &&
		    offset < layout[index].offset + (off_t)layout[index].length)
			return pattern(offset, layout[index].seed);
	return 0;
}
static void verify_payload(const char *root, const char *name, off_t length,
    const struct segment *layout, unsigned count, bool changed,
    bool sparse, bool partial)
{
	char path[512];
	path_join(path, root, name);
	int fd = open(path, O_RDONLY);
	CHECK(fd >= 0);
	struct stat info;
	CHECK(fstat(fd, &info) == 0 && S_ISREG(info.st_mode));
	if (partial) {
		CHECK(info.st_size > 0 && info.st_size < length);
		length = info.st_size;
	} else {
		CHECK(info.st_size == length);
		CHECK((info.st_mode & 0777) == (changed ? 0640 : 0600));
		CHECK(info.st_mtime == (changed ? 1700000100 : 1700000000));
	}
	if (sparse) {
		/* The fixture has 5–10 physical 4 KiB blocks. Allow extra
		 * tail/edge blocks, but reject dense materialization. */
		CHECK((uint64_t)info.st_blocks * 512 < (uint64_t)length / 8);
	}
	unsigned char data[BUFFER_SIZE];
	for (off_t offset = 0; offset < length;) {
		size_t amount = length - offset > BUFFER_SIZE ?
		    BUFFER_SIZE : (size_t)(length - offset);
		CHECK(pread(fd, data, amount, offset) == (ssize_t)amount);
		for (size_t index = 0; index < amount; index++) {
			unsigned char expected = expected_byte(offset + index,
			    layout, count);
			if (data[index] != expected) {
				fprintf(stderr, "%s: offset=%jd got=%u expected=%u\n",
				    path, (intmax_t)(offset + index), data[index], expected);
				exit(1);
			}
		}
		offset += amount;
	}
	CHECK(close(fd) == 0);
	printf("PAYLOAD_OK %s bytes=%jd blocks512=%jd partial=%d\n",
	    name, (intmax_t)length, (intmax_t)info.st_blocks, partial);
}
static void verify_dense(const char *root, bool changed, bool partial)
{
	const struct segment unchanged_layout[] = {{0, DENSE_SIZE, 27}};
	const struct segment changed_layout[] = {
		{0, 2 * MIB + 123, 27},
		{2 * MIB + 123, 4096, 84},
		{2 * MIB + 123 + 4096, DENSE_SIZE - (2 * MIB + 123 + 4096), 27},
	};
	verify_payload(root, "00-resume.dat", DENSE_SIZE,
	    changed ? changed_layout : unchanged_layout, changed ? 3 : 1,
	    changed, false, partial);
}
static void verify_small(const char *root, const char *name, off_t length, bool changed)
{
	const struct segment layout[] = {{0, (size_t)length, 39}};
	verify_payload(root, name, length, layout, 1, changed, false, false);
}
static void verify(const char *root, bool changed)
{
	char path[512];
	verify_dense(root, changed, false);
	verify_payload(root, "01-sparse.dat", sparse_size(changed),
	    changed ? updated : initial, segments, changed, true, false);
	verify_small(root, "truncate.dat", changed ? 103 : 16384, changed);
	if (changed) {
		path_join(path, root, "delete.dat");
		CHECK(access(path, F_OK) == -1 && errno == ENOENT);
		verify_small(root, "new.dat", 4097, true);
	} else
		verify_small(root, "delete.dat", 4097, false);
	printf("RSYNC_SPARSE_CONTENTS_OK changed=%d\n", changed);
}
int main(int argc, char **argv)
{
	CHECK(argc == 3 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
	const char *action = argv[1], *root = argv[2];
	CHECK(!strcmp(root, "/tmp/tree") || !strcmp(root, "/mnt/sync"));
	if (!strcmp(action, "source"))
		fixture(root, false);
	else if (!strcmp(action, "update-source"))
		fixture(root, true);
	else if (!strcmp(action, "partial"))
		verify_dense(root, false, true);
	else if (!strcmp(action, "initial"))
		verify(root, false);
	else if (!strcmp(action, "updated"))
		verify(root, true);
	else
		return 2;
	return 0;
}
