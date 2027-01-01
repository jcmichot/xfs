/* SPDX-License-Identifier: BSD-2-Clause
 * The data block and its existing summary can reach home before the
 * mapping and inode. Recognize this exact state only. The caller operates
 * on a private page. Recover the old header fields for log regeneration,
 * leaving the newly allocated entry to be reconstructed by reserve_data. */
static bool undo_summary_append(struct volume *fs, uint8_t *p, unsigned before)
{
	const uint8_t *log = fs->replay_summary;
	if (!fs->replay || !log || before >= DA_BESTS ||
	    be32dec(p + 52) != before + 1 || !be32dec(p + 56) ||
	    be32dec(p + 56) > before + 1 ||
	    be16dec(p + 64 + 2 * before) != BS - 64 ||
	    be64dec(p + 16) != be64dec(fs->replay + 16) ||
	    !valid_crc(p, BS, 4) || memcmp(p, log, 4) ||
	    memcmp(p + 8, log + 8, 8) || memcmp(p + 24, log + 24, BS - 24))
		return false;
	memcpy(p + 4, log + 4, 4);
	memcpy(p + 16, log + 16, 8);
	be32enc(p + 52, before);
	be32enc(p + 56, be32dec(p + 56) - 1);
	return true;
}
