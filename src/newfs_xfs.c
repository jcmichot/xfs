/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal XFS v5 formatter for the xfs writable profile.
 * All on-disk offsets are bytes. Addresses are 4 KiB blocks except
 * for B+ tree self pointers, which are in 512-byte sectors.
 */
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __FreeBSD__
#include <sys/disk.h>
#include <sys/ioctl.h>
#endif

enum {
  BLOCK_SIZE = 4096,
  LOG_BLOCKS = 16384,       /* 64 MiB internal log, located in AG 2. */
  ROOT_INODE = 128,
  MIN_FINAL_AG_BLOCKS = 4096 /* 16 MiB, the XFS mkfs minimum. */
};
typedef uint8_t byte;
static byte filesystem_uuid[16];
static unsigned ag_blocks, ag_block_log, ag_count;
static uint64_t filesystem_blocks;
static int image_fd;
static const char *volume_label = "";

static void put16(byte *destination, uint16_t value) {
  destination[0] = value >> 8;
  destination[1] = value;
}
static void put32(byte *destination, uint32_t value) {
  put16(destination, value >> 16);
  put16(destination + 2, value);
}
static void put64(byte *destination, uint64_t value) {
  put32(destination, value >> 32);
  put32(destination + 4, value);
}

/* CRC32C is little endian even in big endian XFS structures. */
static void seal_crc32c(byte *metadata, unsigned length, unsigned checksum_offset) {
  uint32_t checksum = ~0U;
  memset(metadata + checksum_offset, 0, 4);
  for (unsigned offset = 0; offset < length; offset++) {
    checksum ^= metadata[offset];
    for (unsigned bit = 0; bit < 8; bit++)
      checksum = (checksum >> 1) ^ ((checksum & 1) ? 0x82f63b78U : 0);
  }
  for (unsigned offset = 0; offset < 4; offset++)
    metadata[checksum_offset + offset] = (~checksum) >> (8 * offset);
}
static void write_blocks(uint64_t disk_block, const void *buffer, unsigned length) {
  if (pwrite(image_fd, buffer, length, disk_block * BLOCK_SIZE) != (long)length)
    errx(1, "write failed at block %llu", (unsigned long long)disk_block);
}

static void build_superblock(byte *superblock, int unfinished) {
  memcpy(superblock, "XFSB", 4);
  put32(superblock + 4, BLOCK_SIZE);
  put64(superblock + 8, filesystem_blocks);
  memcpy(superblock + 32, filesystem_uuid, 16);
  put64(superblock + 48, 2ULL * ag_blocks + 6);
  for (unsigned inode_index = 0; inode_index < 3; inode_index++)
    put64(superblock + 56 + inode_index * 8, ROOT_INODE + inode_index);
  put32(superblock + 80, 1);
  put32(superblock + 84, ag_blocks);
  put32(superblock + 88, ag_count);
  put32(superblock + 96, LOG_BLOCKS);
  put16(superblock + 100, 0xb4a5);
  put16(superblock + 102, 512);
  put16(superblock + 104, 512);
  put16(superblock + 106, 8);
  memcpy(superblock + 108, volume_label, strlen(volume_label));
  superblock[120] = 12;
  superblock[121] = 9;
  superblock[122] = 9;
  superblock[123] = 3;
  superblock[124] = ag_block_log;
  superblock[126] = unfinished;
  superblock[127] = 25;
  put64(superblock + 128, 64);
  put64(superblock + 136, 61);
  /* Six fixed blocks per AG. The AG freelist still counts as free. */
  put64(superblock + 144, filesystem_blocks - 6 * ag_count - LOG_BLOCKS - 8);
  put32(superblock + 180, 8);
  put32(superblock + 196, 1);
  put32(superblock + 200, 0x18a);
  put32(superblock + 204, 0x18a);
  put32(superblock + 212, 0xb);
  put32(superblock + 216, 0x2b);
  put32(superblock + 228, 4);
  seal_crc32c(superblock, 512, 224);
}
static void encode_reverse_map(byte *record, unsigned start, unsigned length, int owner) {
  put32(record, start);
  put32(record + 4, length);
  put64(record + 8, owner);
}
static void write_allocation_group(unsigned allocation_group) {
  uint64_t ag_base = (uint64_t)allocation_group * ag_blocks;
  unsigned ag_length = allocation_group == ag_count - 1 ? filesystem_blocks - ag_base : ag_blocks;
  unsigned local_log_blocks = allocation_group == 2 ? LOG_BLOCKS : 0;
  unsigned first_free_block = allocation_group ? 12 + local_log_blocks : 24, longest_extent = ag_length - first_free_block;
  byte page[BLOCK_SIZE] = {0}, *agf = page + 512, *agi = page + 1024, *agfl = page + 1536;
  build_superblock(page, allocation_group == 0);
  memcpy(agf, "XAGF", 4);
  memcpy(agi, "XAGI", 4);
  put32(agf + 4, 1);
  put32(agi + 4, 1);
  put32(agf + 8, allocation_group);
  put32(agi + 8, allocation_group);
  put32(agf + 12, ag_length);
  put32(agi + 12, ag_length);
  put32(agf + 16, 1);
  put32(agf + 20, 2);
  put32(agf + 24, 5);
  for (unsigned index = 28; index <= 40; index += 4)
    put32(agf + index, 1);
  put32(agf + 44, 6);
  put32(agf + 48, 6);
  put32(agf + 52, longest_extent + (allocation_group ? 0 : 4));
  put32(agf + 56, longest_extent);
  memcpy(agf + 64, filesystem_uuid, 16);
  put32(agf + 80, 1);
  seal_crc32c(agf, 512, 216);
  put32(agi + 20, 3);
  put32(agi + 24, 1);
  memset(agi + 32, 255, 264);
  if (!allocation_group) {
    put32(agi + 16, 64);
    put32(agi + 28, 61);
    put32(agi + 32, ROOT_INODE);
  }
  memcpy(agi + 296, filesystem_uuid, 16);
  put32(agi + 328, 4);
  put32(agi + 332, 1);
  put32(agi + 336, 1);
  put32(agi + 340, 1);
  seal_crc32c(agi, 512, 312);
  memcpy(agfl, "XAFL", 4);
  put32(agfl + 4, allocation_group);
  memcpy(agfl + 8, filesystem_uuid, 16);
  memset(agfl + 36, 255, 476);
  for (unsigned index = 1; index <= 6; index++)
    put32(agfl + 36 + index * 4, 5 + local_log_blocks + index);
  seal_crc32c(agfl, 512, 32);
  write_blocks(ag_base, page, BLOCK_SIZE);

  /* One leaf per tree. The first AG has a four-block gap before
   * the aligned inode chunk. It sorts first in both free indexes. */
  const char *tree_magic[] = {"", "AB3B", "AB3C", "IAB3", "FIB3", "RMB3"};
  for (unsigned tree_block = 1; tree_block <= 5; tree_block++) {
    memset(page, 0, BLOCK_SIZE);
    memcpy(page, tree_magic[tree_block], 4);
    memset(page + 8, 255, 8);
    put64(page + 16, (ag_base + tree_block) * 8);
    memcpy(page + 32, filesystem_uuid, 16);
    put32(page + 48, allocation_group);
    byte *record = page + 56;
    if (tree_block <= 2) {
      put16(page + 6, allocation_group ? 1 : 2);
      if (!allocation_group) {
        put32(record, 12);
        put32(record + 4, 4);
        record += 8;
      }
      put32(record, first_free_block);
      put32(record + 4, longest_extent);
    } else if (tree_block <= 4) {
      if (!allocation_group) {
        put16(page + 6, 1);
        put32(record, ROOT_INODE);
        record[6] = 64;
        record[7] = 61;
        put64(record + 8, ~7ULL);
      }
    } else {
      put16(page + 6, local_log_blocks ? 6 : allocation_group ? 4 : 5);
      encode_reverse_map(record, 0, 1, -3);
      encode_reverse_map(record + 24, 1, 2, -5);
      encode_reverse_map(record + 48, 3, 2, -6);
      encode_reverse_map(record + 72, 5, local_log_blocks ? 1 : 7, -5);
      if (!allocation_group)
        encode_reverse_map(record + 96, 16, 8, -7);
      if (local_log_blocks) {
        encode_reverse_map(record + 96, 6, LOG_BLOCKS, -4);
        encode_reverse_map(record + 120, 6 + LOG_BLOCKS, 6, -5);
      }
    }
    seal_crc32c(page, BLOCK_SIZE, 52);
    write_blocks(ag_base + tree_block, page, BLOCK_SIZE);
  }
}
static void write_initial_inodes(void) {
  byte inode_page[BLOCK_SIZE];
  uint64_t timestamp = ((uint64_t)time(NULL) + 2147483648ULL) * 1000000000;
  for (unsigned inode_index = 0; inode_index < 64; inode_index++) {
    byte *inode = inode_page + (inode_index % 8) * 512;
    memset(inode, 0, 512);
    memcpy(inode, "IN", 2);
    inode[4] = 3;
    put32(inode + 92, arc4random());
    put32(inode + 96, ~0U);
    put64(inode + 152, ROOT_INODE + inode_index);
    memcpy(inode + 160, filesystem_uuid, 16);
    if (inode_index < 3) {
      /* Shortform root and two empty realtime metadata files. */
      put16(inode + 2, inode_index ? 0100000 : 0040755);
      inode[5] = inode_index ? 2 : 1;
      put32(inode + 16, inode_index ? 1 : 2);
      put64(inode + 32, timestamp);
      put64(inode + 40, timestamp);
      put64(inode + 48, timestamp);
      put64(inode + 144, timestamp);
      inode[83] = 2;
      put64(inode + 104, 2);
      put64(inode + 120, 24);
      if (!inode_index) {
        put64(inode + 56, 6);
        put32(inode + 178, ROOT_INODE);
      }
    }
    seal_crc32c(inode, 512, 100);
    if (inode_index % 8 == 7)
      write_blocks(16 + inode_index / 8, inode_page, BLOCK_SIZE);
  }
}
static void write_initial_log(void) {
  static byte log_page[1024 * 1024];
  uint64_t log_start = 2ULL * ag_blocks + 6;
  for (unsigned offset = 0; offset < LOG_BLOCKS; offset += sizeof(log_page) / BLOCK_SIZE)
    write_blocks(log_start + offset, log_page, sizeof(log_page));
  /* Fresh cycle-one unmount record, with saved first payload word. */
  put32(log_page, 0xfeedbabe);
  put32(log_page + 4, 1);
  put32(log_page + 8, 2);
  put32(log_page + 12, 512);
  put32(log_page + 16, 1);
  put32(log_page + 24, 1);
  put32(log_page + 36, ~0U);
  put32(log_page + 40, 1);
  put32(log_page + 44, 0xb0c0d0d0);
  put32(log_page + 300, 1);
  memcpy(log_page + 304, filesystem_uuid, 16);
  put32(log_page + 320, 32768);
  put32(log_page + 512, 1);
  put32(log_page + 516, 8);
  put16(log_page + 520, 0xaa20);
  put16(log_page + 524, 0x6e55);
  write_blocks(log_start, log_page, BLOCK_SIZE);
}
static void usage(void) {
  errx(1, "newfs_xfs [-N] [-L label] (-s MiB new-image | -D /dev/provider)");
}
int main(int argc, char **argv) {
  int dry_run = 0, device_mode = 0, option;
  unsigned long long image_mib = 0;
  char *parse_end;
  while ((option = getopt(argc, argv, "NDL:s:")) != -1)
    switch (option) {
    case 'N':
      dry_run = 1;
      break;
    case 'D':
      device_mode = 1;
      break;
    case 'L':
      volume_label = optarg;
      break;
    case 's':
      image_mib = strtoull(optarg, &parse_end, 10);
      if (*parse_end || !image_mib || image_mib > 33554432)
        usage();
      break;
    default:
      usage();
    }
  if (optind + 1 != argc || strlen(volume_label) > 12 || device_mode == !!image_mib)
    usage();
  const char *target_path = argv[optind];
  if (device_mode) {
#ifdef __FreeBSD__
    if (strncmp(target_path, "/dev/", 5))
      usage();
    image_fd = open(target_path, (dry_run ? O_RDONLY : O_RDWR) | O_NOFOLLOW);
    if (image_fd < 0)
      err(1, "%s", target_path);
    unsigned sector_size;
    off_t media_bytes;
    if (ioctl(image_fd, DIOCGSECTORSIZE, &sector_size) ||
        ioctl(image_fd, DIOCGMEDIASIZE, &media_bytes))
      err(1, "geometry");
    if (sector_size != 512 || media_bytes <= 0)
      errx(1, "need a 512-byte sector provider");
    filesystem_blocks = media_bytes / BLOCK_SIZE;
#else
    errx(1, "device mode requires FreeBSD");
#endif
  } else
    filesystem_blocks = image_mib * 256;
  if (filesystem_blocks < 131072 || filesystem_blocks > (1ULL << 33))
    errx(1, "supported size 512 MiB to 32 TiB");
  ag_block_log = 15;
  while (ag_block_log < 26 && (8ULL << ag_block_log) <= filesystem_blocks)
    ag_block_log++;
  ag_blocks = 1U << ag_block_log;
  ag_count = (filesystem_blocks + ag_blocks - 1) / ag_blocks;
  if (filesystem_blocks % ag_blocks && filesystem_blocks % ag_blocks < MIN_FINAL_AG_BLOCKS) {
    /* Match the Linux mkfs minimum (XFS_AG_MIN_BYTES). The allocation
     * group contains the usual headers, indexes and AGFL; only AG 2
     * contains the log. Never silently discard a sub-minimum tail. */
    warnx("leaving %llu trailing blocks outside the filesystem",
          (unsigned long long)(filesystem_blocks % ag_blocks));
    ag_count--;
    filesystem_blocks = (uint64_t)ag_count * ag_blocks;
  }
  printf(
      "%s blocks=%llu blocksize=4096 agcount=%u agsize=%u log=64MiB label=%s\n",
      target_path, (unsigned long long)filesystem_blocks, ag_count, ag_blocks, volume_label);
  if (dry_run)
    return 0;
  if (!device_mode) {
    image_fd = open(target_path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (image_fd < 0)
      err(1, "%s", target_path);
    if (ftruncate(image_fd, image_mib * 1048576))
      err(1, "size");
  }
  arc4random_buf(filesystem_uuid, 16);
  filesystem_uuid[6] = (filesystem_uuid[6] & 15) | 64;
  filesystem_uuid[8] = (filesystem_uuid[8] & 63) | 128;
  byte superblock[512] = {0};
  build_superblock(superblock, 1);
  write_blocks(0, superblock, 512);
  if (fsync(image_fd))
    err(1, "invalidate");
  for (unsigned allocation_group = 0; allocation_group < ag_count; allocation_group++)
    write_allocation_group(allocation_group);
  write_initial_inodes();
  write_initial_log();
  if (fsync(image_fd))
    err(1, "metadata");
  build_superblock(superblock, 0);
  write_blocks(0, superblock, 512);
  if (fsync(image_fd) || close(image_fd))
    err(1, "finish");
  return 0;
}
