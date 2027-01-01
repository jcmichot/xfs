/* SPDX-License-Identifier: BSD-2-Clause */
/* Prepare fragmented AGs inside a disposable Linux guest. */
#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) err(1,"%s",#x); } while(0)
int main(int argc,char **argv)
{
    CHECK(argc==3 && access("/XFS_DISPOSABLE_GUEST",F_OK)==0);
    int last=atoi(argv[1]),n=atoi(argv[2]);
    char name[80];
    snprintf(name,sizeof name,"/mnt/d%d/anchor",last);
    int fd=open(name,O_CREAT|O_RDWR,0600);
    CHECK(fd>=0);
    if (!n) CHECK(fallocate(fd,0,0,4096LL*4*1600)==0);
    else {
        for(int i=0;i<n;i++)
            CHECK(fallocate(fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,
                            4096LL*(4*i+1),4096LL*(1+i%3))==0);
    }
    CHECK(fsync(fd)==0 && close(fd)==0);
    return 0;
}
