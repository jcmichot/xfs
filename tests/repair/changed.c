/* Report complete changed 4 KiB blocks on two disposable regular images. */
#include <sys/stat.h>
#include <stdint.h>
#include <inttypes.h>
#include <err.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
int main(int argc, char **argv)
{
    struct stat s, t;
    int a, b;
    unsigned char src[4096], dst[4096];
    if (argc != 3) errx(1, "usage: changed before after");
    a = open(argv[1], O_RDONLY | O_NOFOLLOW);
    b = open(argv[2], O_RDONLY | O_NOFOLLOW);
    if (a < 0 || b < 0 || fstat(a, &s) || fstat(b, &t) ||
        !S_ISREG(s.st_mode) || !S_ISREG(t.st_mode) ||
        s.st_size != t.st_size || s.st_size % sizeof(src) != 0)
        errx(1, "invalid image(s)");
    for (off_t pos=0; pos < s.st_size; pos += sizeof(src)) {
        if (pread(a,src,sizeof(src),pos) != sizeof(src) ||
            pread(b,dst,sizeof(dst),pos) != sizeof(dst)) err(1,"pread");
        if (!memcmp(src,dst,sizeof(src))) continue;
        printf("BLOCK %" PRIu64 " ", (uint64_t)pos);
        for (size_t i=0; i<sizeof(dst); i++) printf("%02x",dst[i]);
        puts("");
    }
    close(a); close(b);
    return 0;
}
