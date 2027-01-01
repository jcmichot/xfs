/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Select three members of a real AGI bucket, then inject failure after
 * the middle member's final retirement COMMIT. The other members remain
 * allocated until Linux replays the journal and processes the chain.
 */
#define main normal_orphan_main
#include "orphan.c"
#undef main

static const char *names[] = {
    "/mnt/orphan-chain/first",
    "/mnt/orphan-chain/middle",
    "/mnt/orphan-chain/last"
};

static void seed_chain(unsigned inode_shift)
{
    uint64_t numbers[ENTRIES];
    int selected[3] = {-1, -1, -1};
    char name[64];
    CHECK(mkdir("/mnt/orphan-chain", 0700) == 0);
    for (int i = 0; i < ENTRIES; i++) {
        entry_name(name, sizeof(name), i);
        int fd = create_file(name);
        numbers[i] = descriptor_info(fd).st_ino;
        CHECK(close(fd) == 0);
    }
    for (int i = 0; i < ENTRIES && selected[2] == -1; i++) {
        int count = 1;
        selected[0] = i;
        for (int j = i + 1; j < ENTRIES && count < 3; j++) {
            if ((numbers[i] >> inode_shift) == (numbers[j] >> inode_shift) &&
                numbers[i] % 64 == numbers[j] % 64)
                selected[count++] = j;
        }
    }
    CHECK(selected[2] >= 0);
    for (int index = 0; index < ENTRIES; index++) {
        entry_name(name, sizeof(name), index);
        int match = -1;
        for (int member = 0; member < 3; member++)
            if (selected[member] == index)
                match = member;
        if (match >= 0)
            CHECK(rename(name, names[match]) == 0);
        /* Keep the other names. Removing almost all names from a
         * V4 indexed directory is a separate reclamation test; it
         * must not mask the targeted journal replay result. */
    }
    int fd = create_file(SURVIVOR);
    write_payload(fd, 'S');
    CHECK(close(fd) == 0);
    printf("ORPHAN_RETIRE_SEED AG=%" PRIu64 " bucket=%" PRIu64 "\n",
        numbers[selected[0]] >> inode_shift, numbers[selected[0]] % 64);
}

static void interrupt_retirement(void)
{
    int descriptors[3];
    for (int member = 0; member < 3; member++) {
        descriptors[member] = open(names[member], O_RDWR);
        CHECK(descriptors[member] >= 0);
        write_payload(descriptors[member], (char)('A' + member));
        CHECK(unlink(names[member]) == 0);
        CHECK(descriptor_info(descriptors[member]).st_nlink == 0);
    }
    /* Chain head=last, middle=middle, tail=first. This close must
     * trigger the diagnostic fault, not either namespace operation. */
    int result = close(descriptors[1]);
    CHECK(result == 0 || (result == -1 && errno == EIO));
    puts("ORPHAN_RETIRE_COMMIT_STOP");
    /* Leave the surviving entries on disk. A failed mount must not
     * mark the log clean when these descriptors are closed. */
    (void)close(descriptors[0]);
    (void)close(descriptors[2]);
}

static void verify_retirement(void)
{
    for (int member = 0; member < 3; member++)
        expect_absent(names[member]);
    unsigned surviving_names = 0;
    char name[64];
    for (int index = 0; index < ENTRIES; index++) {
        entry_name(name, sizeof(name), index);
        int fd = open(name, O_RDONLY);
        if (fd < 0) {
            CHECK(errno == ENOENT);
            continue;
        }
        CHECK(descriptor_info(fd).st_size == 0 && close(fd) == 0);
        surviving_names++;
    }
    CHECK(surviving_names == ENTRIES - 3);
    int fd = open(SURVIVOR, O_RDONLY);
    CHECK(fd >= 0);
    verify_payload(fd, 'S');
    CHECK(close(fd) == 0);
    puts("ORPHAN_RETIRE_REPLAY_OK");
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2 && access("/XFS_DISPOSABLE_GUEST", F_OK) == 0);
    if (!strcmp(argv[1], "seed")) {
        CHECK(argc == 3);
        seed_chain((unsigned)strtoul(argv[2], NULL, 10));
    } else if (!strcmp(argv[1], "fault"))
        interrupt_retirement();
    else if (!strcmp(argv[1], "verify"))
        verify_retirement();
    else
        CHECK(0);
    return 0;
}
