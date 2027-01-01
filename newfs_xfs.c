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

enum { BS = 4096, LOG = 16384, ROOT = 128 };
typedef uint8_t byte;
static byte uuid[16];
static unsigned agsize, aglog, groups;
static uint64_t blocks;
static int fd;
static const char *label = "";

static void put16(byte *p, uint16_t v) {
  p[0] = v >> 8;
  p[1] = v;
}
static void put32(byte *p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}
static void put64(byte *p, uint64_t v) {
  put32(p, v >> 32);
  put32(p + 4, v);
}

/* CRC32C is little endian even in big endian XFS structures. */
static void seal(byte *p, unsigned size, unsigned off) {
  uint32_t c = ~0U;
  memset(p + off, 0, 4);
  for (unsigned i = 0; i < size; i++) {
    c ^= p[i];
    for (unsigned j = 0; j < 8; j++)
      c = (c >> 1) ^ ((c & 1) ? 0x82f63b78U : 0);
  }
  for (unsigned i = 0; i < 4; i++)
    p[off + i] = (~c) >> (8 * i);
}
static void emit(uint64_t block, const void *p, unsigned n) {
  if (pwrite(fd, p, n, block * BS) != (long)n)
    errx(1, "write failed at block %llu", (unsigned long long)block);
}

static void super(byte *s, int unfinished) {
  memcpy(s, "XFSB", 4);
  put32(s + 4, BS);
  put64(s + 8, blocks);
  memcpy(s + 32, uuid, 16);
  put64(s + 48, 2ULL * agsize + 6);
  for (unsigned i = 0; i < 3; i++)
    put64(s + 56 + i * 8, ROOT + i);
  put32(s + 80, 1);
  put32(s + 84, agsize);
  put32(s + 88, groups);
  put32(s + 96, LOG);
  put16(s + 100, 0xb4a5);
  put16(s + 102, 512);
  put16(s + 104, 512);
  put16(s + 106, 8);
  memcpy(s + 108, label, strlen(label));
  s[120] = 12;
  s[121] = 9;
  s[122] = 9;
  s[123] = 3;
  s[124] = aglog;
  s[126] = unfinished;
  s[127] = 25;
  put64(s + 128, 64);
  put64(s + 136, 61);
  /* Six fixed blocks per AG. The AG freelist still counts as free. */
  put64(s + 144, blocks - 6 * groups - LOG - 8);
  put32(s + 180, 8);
  put32(s + 196, 1);
  put32(s + 200, 0x18a);
  put32(s + 204, 0x18a);
  put32(s + 212, 0xb);
  put32(s + 216, 0x2b);
  put32(s + 228, 4);
  seal(s, 512, 224);
}
static void rmap(byte *p, unsigned start, unsigned len, int owner) {
  put32(p, start);
  put32(p + 4, len);
  put64(p + 8, owner);
}
static void group(unsigned ag) {
  uint64_t base = (uint64_t)ag * agsize;
  unsigned size = ag == groups - 1 ? blocks - base : agsize;
  unsigned log = ag == 2 ? LOG : 0;
  unsigned first = ag ? 12 + log : 24, longest = size - first;
  byte b[BS] = {0}, *f = b + 512, *i = b + 1024, *l = b + 1536;
  super(b, ag == 0);
  memcpy(f, "XAGF", 4);
  memcpy(i, "XAGI", 4);
  put32(f + 4, 1);
  put32(i + 4, 1);
  put32(f + 8, ag);
  put32(i + 8, ag);
  put32(f + 12, size);
  put32(i + 12, size);
  put32(f + 16, 1);
  put32(f + 20, 2);
  put32(f + 24, 5);
  for (unsigned j = 28; j <= 40; j += 4)
    put32(f + j, 1);
  put32(f + 44, 6);
  put32(f + 48, 6);
  put32(f + 52, longest + (ag ? 0 : 4));
  put32(f + 56, longest);
  memcpy(f + 64, uuid, 16);
  put32(f + 80, 1);
  seal(f, 512, 216);
  put32(i + 20, 3);
  put32(i + 24, 1);
  memset(i + 32, 255, 264);
  if (!ag) {
    put32(i + 16, 64);
    put32(i + 28, 61);
    put32(i + 32, ROOT);
  }
  memcpy(i + 296, uuid, 16);
  put32(i + 328, 4);
  put32(i + 332, 1);
  put32(i + 336, 1);
  put32(i + 340, 1);
  seal(i, 512, 312);
  memcpy(l, "XAFL", 4);
  put32(l + 4, ag);
  memcpy(l + 8, uuid, 16);
  memset(l + 36, 255, 476);
  for (unsigned j = 1; j <= 6; j++)
    put32(l + 36 + j * 4, 5 + log + j);
  seal(l, 512, 32);
  emit(base, b, BS);

  /* One leaf per tree. The first AG has a four-block gap before
   * the aligned inode chunk. It sorts first in both free indexes. */
  const char *magic[] = {"", "AB3B", "AB3C", "IAB3", "FIB3", "RMB3"};
  for (unsigned n = 1; n <= 5; n++) {
    memset(b, 0, BS);
    memcpy(b, magic[n], 4);
    memset(b + 8, 255, 8);
    put64(b + 16, (base + n) * 8);
    memcpy(b + 32, uuid, 16);
    put32(b + 48, ag);
    byte *r = b + 56;
    if (n <= 2) {
      put16(b + 6, ag ? 1 : 2);
      if (!ag) {
        put32(r, 12);
        put32(r + 4, 4);
        r += 8;
      }
      put32(r, first);
      put32(r + 4, longest);
    } else if (n <= 4) {
      if (!ag) {
        put16(b + 6, 1);
        put32(r, ROOT);
        r[6] = 64;
        r[7] = 61;
        put64(r + 8, ~7ULL);
      }
    } else {
      put16(b + 6, log ? 6 : ag ? 4 : 5);
      rmap(r, 0, 1, -3);
      rmap(r + 24, 1, 2, -5);
      rmap(r + 48, 3, 2, -6);
      rmap(r + 72, 5, log ? 1 : 7, -5);
      if (!ag)
        rmap(r + 96, 16, 8, -7);
      if (log) {
        rmap(r + 96, 6, LOG, -4);
        rmap(r + 120, 6 + LOG, 6, -5);
      }
    }
    seal(b, BS, 52);
    emit(base + n, b, BS);
  }
}
static void inodes(void) {
  byte b[BS];
  uint64_t now = ((uint64_t)time(NULL) + 2147483648ULL) * 1000000000;
  for (unsigned n = 0; n < 64; n++) {
    byte *p = b + (n % 8) * 512;
    memset(p, 0, 512);
    memcpy(p, "IN", 2);
    p[4] = 3;
    put32(p + 92, arc4random());
    put32(p + 96, ~0U);
    put64(p + 152, ROOT + n);
    memcpy(p + 160, uuid, 16);
    if (n < 3) {
      /* Shortform root and two empty realtime metadata files. */
      put16(p + 2, n ? 0100000 : 0040755);
      p[5] = n ? 2 : 1;
      put32(p + 16, n ? 1 : 2);
      put64(p + 32, now);
      put64(p + 40, now);
      put64(p + 48, now);
      put64(p + 144, now);
      p[83] = 2;
      put64(p + 104, 2);
      put64(p + 120, 24);
      if (!n) {
        put64(p + 56, 6);
        put32(p + 178, ROOT);
      }
    }
    seal(p, 512, 100);
    if (n % 8 == 7)
      emit(16 + n / 8, b, BS);
  }
}
static void journal(void) {
  static byte b[1024 * 1024];
  uint64_t start = 2ULL * agsize + 6;
  for (unsigned j = 0; j < LOG; j += sizeof(b) / BS)
    emit(start + j, b, sizeof(b));
  /* Fresh cycle-one unmount record, with saved first payload word. */
  put32(b, 0xfeedbabe);
  put32(b + 4, 1);
  put32(b + 8, 2);
  put32(b + 12, 512);
  put32(b + 16, 1);
  put32(b + 24, 1);
  put32(b + 36, ~0U);
  put32(b + 40, 1);
  put32(b + 44, 0xb0c0d0d0);
  put32(b + 300, 1);
  memcpy(b + 304, uuid, 16);
  put32(b + 320, 32768);
  put32(b + 512, 1);
  put32(b + 516, 8);
  put16(b + 520, 0xaa20);
  put16(b + 524, 0x6e55);
  emit(start, b, BS);
}
static void usage(void) {
  errx(1, "newfs_xfs [-N] [-L label] (-s MiB new-image | -D /dev/provider)");
}
int main(int argc, char **argv) {
  int dry = 0, device = 0, opt;
  unsigned long long mib = 0;
  char *end;
  while ((opt = getopt(argc, argv, "NDL:s:")) != -1)
    switch (opt) {
    case 'N':
      dry = 1;
      break;
    case 'D':
      device = 1;
      break;
    case 'L':
      label = optarg;
      break;
    case 's':
      mib = strtoull(optarg, &end, 10);
      if (*end || !mib || mib > 4194304)
        usage();
      break;
    default:
      usage();
    }
  if (optind + 1 != argc || strlen(label) > 12 || device == !!mib)
    usage();
  const char *name = argv[optind];
  if (device) {
#ifdef __FreeBSD__
    if (strncmp(name, "/dev/", 5))
      usage();
    fd = open(name, (dry ? O_RDONLY : O_RDWR) | O_NOFOLLOW);
    if (fd < 0)
      err(1, "%s", name);
    unsigned sector;
    off_t bytes;
    if (ioctl(fd, DIOCGSECTORSIZE, &sector) ||
        ioctl(fd, DIOCGMEDIASIZE, &bytes))
      err(1, "geometry");
    if (sector != 512 || bytes <= 0)
      errx(1, "need a 512-byte sector provider");
    blocks = bytes / BS;
#else
    errx(1, "device mode requires FreeBSD");
#endif
  } else
    blocks = mib * 256;
  if (blocks < 131072 || blocks > (1ULL << 30))
    errx(1, "supported size 512 MiB to 4 TiB");
  aglog = 15;
  while (aglog < 26 && (8ULL << aglog) <= blocks)
    aglog++;
  agsize = 1U << aglog;
  groups = (blocks + agsize - 1) / agsize;
  if (blocks % agsize && blocks % agsize < 32768) {
    groups--;
    blocks = (uint64_t)groups * agsize;
  }
  printf(
      "%s blocks=%llu blocksize=4096 agcount=%u agsize=%u log=64MiB label=%s\n",
      name, (unsigned long long)blocks, groups, agsize, label);
  if (dry)
    return 0;
  if (!device) {
    fd = open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0)
      err(1, "%s", name);
    if (ftruncate(fd, mib * 1048576))
      err(1, "size");
  }
  arc4random_buf(uuid, 16);
  uuid[6] = (uuid[6] & 15) | 64;
  uuid[8] = (uuid[8] & 63) | 128;
  byte s[512] = {0};
  super(s, 1);
  emit(0, s, 512);
  if (fsync(fd))
    err(1, "invalidate");
  for (unsigned ag = 0; ag < groups; ag++)
    group(ag);
  inodes();
  journal();
  if (fsync(fd))
    err(1, "metadata");
  super(s, 0);
  emit(0, s, 512);
  if (fsync(fd) || close(fd))
    err(1, "finish");
  return 0;
}
