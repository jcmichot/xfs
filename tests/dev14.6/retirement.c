/* SPDX-License-Identifier: BSD-2-Clause */
/* Construct fragmented V5 forks on Linux, retire them on FreeBSD, and
 * check the result after remounting with either operating system. */
#define main dev14_rename_main
#include "../dev14/rename.c"
#undef main

#define MNT "/mnt/"
#define ENTRIES 1200U

static void
entry_path(char *path, size_t capacity, const char *directory, unsigned i)
{
    char suffix[181];
    int prefix = snprintf(suffix, sizeof(suffix), "entry-%05u-", i);
    CHECK(prefix > 0 && prefix < 180);
    memset(suffix + prefix, 'a' + i % 26, 180 - prefix);
    suffix[180] = 0;
    CHECK(snprintf(path, capacity, "%s/%s", directory, suffix) < (int)capacity);
}

static void
fragmented_dir(const char *directory)
{
    CHECK(mkdir(directory, 0755) == 0);
    for (unsigned i = 0; i < ENTRIES; i++) {
        char path[512];
        entry_path(path, sizeof(path), directory, i);
        put(path, 0x11, 0);
    }
    printf("SEED_DIR %s size=%jd blocks=%jd\n", directory,
        (intmax_t)info(directory).st_size, (intmax_t)info(directory).st_blocks);
}

static void
fragmented_file(const char *path, unsigned records)
{
    unsigned char data[4096];
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    CHECK(fd >= 0);
    memset(data, 0x79, sizeof(data));
    for (unsigned i = 0; i < records; i++) {
        CHECK(pwrite(fd, data, sizeof(data), (off_t)i * 1024 * 1024) ==
            sizeof(data));
        CHECK(fsync(fd) == 0);
    }
    CHECK(ftruncate(fd, (off_t)(records - 1) * 1024 * 1024 + sizeof(data)) == 0);
    CHECK(close(fd) == 0);
    printf("SEED_FILE %s blocks=%jd\n", path, (intmax_t)info(path).st_blocks);
}

static void
seed_retirement(void)
{
    CHECK(mkdir(MNT "a", 0755) == 0);
    CHECK(mkdir(MNT "b", 0755) == 0);
    fragmented_dir(MNT "a/fragmented");
    fragmented_dir(MNT "b/replacement");
    fragmented_file(MNT "a/single-leaf", 64);
    fragmented_file(MNT "a/multi-leaf", 520);
    fragmented_file(MNT "b/replace-file", 64);
    fragmented_file(MNT "b/hardlinks", 64);
    CHECK(link(MNT "b/hardlinks", MNT "a/alias") == 0);
    puts("SEED_RETIREMENT_OK");
}

static void
absent(const char *path)
{
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);
}

static void
check_payload(const char *path)
{
    unsigned char data[4096];
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(pread(fd, data, sizeof(data), 31 * 1024 * 1024) == sizeof(data));
    for (unsigned i = 0; i < sizeof(data); i++)
        CHECK(data[i] == 0x79);
    CHECK(close(fd) == 0);
}

static void
retire_regular(void)
{
    CHECK(unlink(MNT "a/single-leaf") == 0);
    absent(MNT "a/single-leaf");
    puts("SINGLE_BMAP_FILE_OK");
    CHECK(unlink(MNT "a/multi-leaf") == 0);
    absent(MNT "a/multi-leaf");
    puts("MULTI_BMAP_FILE_OK");
    CHECK(info(MNT "a/alias").st_nlink == 2);
    CHECK(unlink(MNT "b/hardlinks") == 0);
    CHECK(info(MNT "a/alias").st_nlink == 1);
    check_payload(MNT "a/alias");
    CHECK(unlink(MNT "a/alias") == 0);
    puts("BMAP_LAST_LINK_OK");
    put(MNT "a/source", 0x62, 0);
    moved(MNT "a/source", MNT "b/replace-file");
    verify(MNT "b/replace-file", 0x62);
    puts("BMAP_FILE_REPLACE_OK");
}

static void
nonempty(void)
{
    CHECK(rmdir(MNT "a/fragmented") == -1 && errno == ENOTEMPTY);
    CHECK(mkdir(MNT "a/source-dir", 0755) == 0);
    CHECK(rename(MNT "a/source-dir", MNT "b/replacement") == -1 &&
        errno == ENOTEMPTY);
    puts("BMAP_NONEMPTY_OK");
}

static void
retire_dirs(void)
{
    CHECK(rmdir(MNT "a/fragmented") == 0);
    absent(MNT "a/fragmented");
    puts("BMAP_DIR_RMDIR_OK");
    put(MNT "a/source-dir/payload", 0x63, 0);
    moved(MNT "a/source-dir", MNT "b/replacement");
    CHECK(info(MNT "b/replacement/..").st_ino == info(MNT "b").st_ino);
    verify(MNT "b/replacement/payload", 0x63);
    puts("BMAP_DIR_REPLACE_OK");
}

static void
verify_retirement(void)
{
    absent(MNT "a/single-leaf");
    absent(MNT "a/multi-leaf");
    absent(MNT "a/alias");
    absent(MNT "b/hardlinks");
    absent(MNT "a/fragmented");
    absent(MNT "a/source-dir");
    absent(MNT "a/source");
    verify(MNT "b/replacement/payload", 0x63);
    verify(MNT "b/replace-file", 0x62);
    CHECK(info(MNT "b/replacement/..").st_ino == info(MNT "b").st_ino);
    struct stat original = info(MNT "a/copied/file");
    struct stat alias = info(MNT "a/copied/sub/hard");
    CHECK(original.st_ino == alias.st_ino && original.st_nlink == 2);
    CHECK((original.st_mode & 0777) == 0640 && original.st_size == 8);
    char text[32] = {0};
    CHECK(readlink(MNT "a/copied/sub/sym", text, sizeof(text)) == 7);
    CHECK(!strcmp(text, "../file"));
    int fd = open(MNT "a/copied/sub/sym", O_RDONLY);
    CHECK(fd >= 0);
    CHECK(read(fd, text, sizeof(text)) == 8 && !memcmp(text, "changed\n", 8));
    CHECK(close(fd) == 0);
    puts("VERIFY_RETIREMENT_OK");
}

/* Only the diagnostic kernel module accepts stopcommit. The operation
 * returns EIO after committing to the log but before home writes. */
static void
fault_file(void)
{
    CHECK(unlink(MNT "a/multi-leaf") == -1 && errno == EIO);
    puts("BMAP_COMMIT_STOP");
}

static void
replay_file(void)
{
    absent(MNT "a/multi-leaf");
    check_payload(MNT "a/single-leaf");
    CHECK(info(MNT "a/alias").st_nlink == 2);
    puts("BMAP_REPLAY_OK");
}

int
main(int argc, char **argv)
{
    CHECK(argc == 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    setbuf(stdout, NULL);
    if (!strcmp(argv[1], "seed"))
        seed_retirement();
    else if (!strcmp(argv[1], "files"))
        retire_regular();
    else if (!strcmp(argv[1], "nonempty"))
        nonempty();
    else if (!strcmp(argv[1], "directories"))
        retire_dirs();
    else if (!strcmp(argv[1], "verify"))
        verify_retirement();
    else if (!strcmp(argv[1], "fault-file"))
        fault_file();
    else if (!strcmp(argv[1], "replay-file"))
        replay_file();
    else
        errx(1, "unknown test mode");
    return 0;
}
