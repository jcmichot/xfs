/* SPDX-License-Identifier: BSD-2-Clause
 * Test on a freshly formatted, disposable image mounted at /mnt. */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define CHECK(x) do { if (!(x)) err(1, "%s", #x); } while (0)
#define BIG (2*1024*1024+53)
static unsigned char in[BIG],out[BIG];

int main(int argc, char **argv)
{
	CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
	CHECK(chdir(argv[1]) == 0);
	setbuf(stdout, NULL);
	int initial = open("data", O_RDWR);
	CHECK(initial >= 0);
	CHECK(pwrite(initial, "GROUP", 5, 0) == 5);
	CHECK(pread(initial, out, 5, 0) == 5 && !memcmp(out, "GROUP", 5));
	CHECK(close(initial) == 0);
	puts("OVERWRITE_EXISTING_OK");
	const off_t far = (1LL << 44) + 4096 + 31;
	for (unsigned j = 0; j < BIG; j++)
		in[j] = (j * 13 + 19) % 251;
	int fd = open("check", O_RDWR|O_CREAT|O_EXCL, 0600);
	CHECK(fd >= 0);
	CHECK(write(fd,in,BIG)==BIG);
	CHECK(fsync(fd)==0);
	CHECK(pread(fd,out,BIG,0)==BIG && !memcmp(in,out,BIG));
	puts("CREATE_OK");
	CHECK(pwrite(fd,"CROSS",5,BIG-2)==5);
	CHECK(fsync(fd)==0);
	CHECK(pread(fd,out,5,BIG-2)==5 && !memcmp(out,"CROSS",5));
	CHECK(close(fd)==0);
	fd=open("check",O_WRONLY|O_APPEND);
	CHECK(fd>=0);
	CHECK(write(fd,"tail",4)==4);
	CHECK(close(fd)==0);
	puts("APPEND_OK");
	fd=open("check",O_RDWR);
	CHECK(fd>=0);
	CHECK(pread(fd,out,4,BIG+3)==4 && !memcmp(out,"tail",4));
	CHECK(ftruncate(fd,123)==0);
	CHECK(ftruncate(fd,8192)==0);
	CHECK(pread(fd,out,8192,0)==8192);
	CHECK(!memcmp(in,out,123));
	for(int i=123;i<8192;i++) CHECK(!out[i]);
	puts("TRUNCATE_OK");
	CHECK(pwrite(fd,"HIGH",4,far)==4);
	CHECK(fsync(fd)==0);
	CHECK(pread(fd,out,8,far-4)==8 && !memcmp(out,"\0\0\0\0HIGH",8));
	CHECK(pread(fd,out,8,4096+27)==8);
	for(int i=0;i<8;i++) CHECK(!out[i]);
	CHECK(close(fd)==0);
	puts("SPARSE_OK");
	fd = open("reuse", O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0);
	CHECK(pwrite(fd, "END", 3, 5 * 4096) == 3);
	CHECK(pwrite(fd, "MID", 3, 2 * 4096) == 3);
	CHECK(pwrite(fd, "BEG", 3, 0) == 3);
	CHECK(ftruncate(fd, 0) == 0);
	CHECK(write(fd, "REUSED", 6) == 6);
	CHECK(fsync(fd) == 0);
	CHECK(close(fd) == 0);
	puts("REUSE_OK");
	return 0;
}
