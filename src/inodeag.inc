/* SPDX-License-Identifier: BSD-2-Clause
 * Linux can omit fully occupied chunks from FINOBT. Look for an AG
 * compatible with the paired-tree writer before reserving directory
 * space. A bad checksum is an error, never a reason to skip a group. */
static int choose_inode_ag(struct volume *fs, unsigned shift,
			   unsigned *selected)
{
	if (shift >= 64)
		return EOPNOTSUPP;
	unsigned limit = fs->agcount;
	for (unsigned cursor = limit; cursor;) {
		unsigned ag = --cursor;
		uint64_t base = (uint64_t)ag * fs->agsize;
		if (base >= fs->blocks || fs->blocks - base < 24)
			continue;
		uint8_t *header;
		int e = read_block(fs, base, &header);
		if (e)
			return e;
		uint8_t *agi = header + 1024;
		if (!valid_crc(agi, 512, 312) || be32dec(agi) != 0x58414749 ||
		    be32dec(agi + 8) != ag || memcmp(agi + 296, fs->uuid, 16)) {
			g_free(header);
			return EIO;
		}
		unsigned level = be32dec(agi + 24);
		bool usable =
		    level && level <= 16 && be32dec(agi + 20) == 3 &&
		    be32dec(agi + 328) == 4 && be32dec(agi + 332) == level &&
		    be32dec(agi + 336) == be32dec(agi + 340) &&
		    (be32dec(agi + 28) > 1 || be32dec(header + 512 + 56) >= 16);
		g_free(header);
		if (!usable)
			continue;
		uint8_t *a, *b;
		if ((e = read_block(fs, base + 3, &a)))
			return e;
		e = read_block(fs, base + 4, &b);
		if (e) {
			g_free(a);
			return e;
		}
		if (!valid_crc(a, BS, 52) || !valid_crc(b, BS, 52))
			e = EIO;
		unsigned count = be16dec(a + 6);
		unsigned free_count;
		bool independent;
		usable = be16dec(a + 4) == level - 1 &&
			 be16dec(b + 4) == level - 1 &&
			 (level > 1 ? be16dec(b + 6) == count :
			 (count <= MAX_CHUNKS && (count || ag) &&
			 !inode_leaf_validate(a, b, &free_count, &independent)));
		g_free(a);
		g_free(b);
		if (e)
			return e;
		if (usable) {
			*selected = ag;
			return 0;
		}
	}
	return EOPNOTSUPP;
}
