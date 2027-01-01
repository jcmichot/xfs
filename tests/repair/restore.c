/* Restore sparse regular image from trusted lab fixture stream. */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/endian.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <err.h>

int main(int argc, char **argv)
{
    FILE *f;
    uint64_t size, offset, prior = 0;
    uint32_t len;
    unsigned char buf[65536];
    int fd;
    if (argc != 3) errx(1, "usage: restore stream new-image");
    if (!(f = fopen(argv[1], "rb"))) err(1, "open stream");
    if (fread(&size, 8, 1, f) != 1) errx(1, "missing size");
    size = le64toh(size);
    if (!size || size > INT64_MAX) errx(1, "invalid size");
    if ((fd = open(argv[2], O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW, 0600)) < 0)
        err(1, "create image");
    if (ftruncate(fd, size)) err(1, "ftruncate");
    for (;;) {
        if (fread(&offset, 8, 1, f) != 1 || fread(&len, 4, 1, f) != 1)
            errx(1, "truncated record");
        offset = le64toh(offset);
        len = le32toh(len);
        if (!len) break;
        if (len > sizeof(buf) || offset < prior || offset > size || len > size-offset)
            errx(1, "invalid record");
        if (fread(buf, len, 1, f) != 1) errx(1, "truncated payload");
        if (pwrite(fd, buf, len, offset) != len) err(1, "pwrite");
        prior = offset + len;
    }
    if (fgetc(f) != EOF) errx(1, "trailing data");
    if (fsync(fd) || close(fd)) err(1, "close image");
    fclose(f);
    return 0;
}
