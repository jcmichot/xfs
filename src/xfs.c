/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * XFS v5 experimental read/write module. All disk offsets are bytes
 * unless noted. Limited opt-in journal replay. Use only trusted, cleanly unmounted media.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/acl.h>
#include <sys/extattr.h>
#include <sys/bio.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <geom/geom.h>
#include <geom/geom_vfs.h>
#include <sys/dirent.h>
#include <sys/endian.h>
#include <sys/gsb_crc32.h>
#include <sys/lockmgr.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/namei.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <vm/vm.h>
#include <vm/vm_extern.h>

static MALLOC_DEFINE(M_XRO, "xfs", "XFS nodes");
static struct vop_vector xops;
#include <sys/sysctl.h>
#include <machine/atomic.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/refcount.h>
#define BTREE 3
#define BM_LIMIT ((BS - 72) / 16)
static uint64_t tree_reads, dir_reads, holes, log_rejects, read_bytes;
SYSCTL_NODE(_vfs, OID_AUTO, xfs, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
	    "XFS V5 filesystem");
SYSCTL_U64(_vfs_xfs, OID_AUTO, tree_reads, CTLFLAG_RD, &tree_reads, 0,
	   "BMA3 block reads");
SYSCTL_U64(_vfs_xfs, OID_AUTO, dir_reads, CTLFLAG_RD, &dir_reads, 0,
	   "Directory block reads");
SYSCTL_U64(_vfs_xfs, OID_AUTO, holes, CTLFLAG_RD, &holes, 0, "Zero mappings");
SYSCTL_U64(_vfs_xfs, OID_AUTO, log_rejects, CTLFLAG_RD, &log_rejects, 0,
	   "Rejected internal logs");
SYSCTL_U64(_vfs_xfs, OID_AUTO, read_bytes, CTLFLAG_RD, &read_bytes, 0,
	   "File bytes delivered");
static unsigned io_kib = 1024;
SYSCTL_UINT(_vfs_xfs, OID_AUTO, io_kib, CTLFLAG_RW, &io_kib, 0,
	    "Read ceiling in KiB, clamped to 4..1024 and maxphys");
static uint64_t meta_hits;
SYSCTL_U64(_vfs_xfs, OID_AUTO, meta_hits, CTLFLAG_RD, &meta_hits, 0,
	   "Metadata cache hits");
static uint64_t meta_misses;
SYSCTL_U64(_vfs_xfs, OID_AUTO, meta_misses, CTLFLAG_RD, &meta_misses, 0,
	   "Metadata cache misses");
static uint64_t dir_prefetch;
SYSCTL_U64(_vfs_xfs, OID_AUTO, dir_prefetch, CTLFLAG_RD, &dir_prefetch, 0,
	   "Directory blocks prefetched");
static uint64_t async_ios, vm_bytes, dir_batches;
SYSCTL_U64(_vfs_xfs, OID_AUTO, async_ios, CTLFLAG_RD, &async_ios, 0,
	   "Async strategy reads");
SYSCTL_U64(_vfs_xfs, OID_AUTO, vm_bytes, CTLFLAG_RD, &vm_bytes, 0,
	   "Fast path bytes from resident VM pages");
SYSCTL_U64(_vfs_xfs, OID_AUTO, dir_batches, CTLFLAG_RD, &dir_batches, 0,
	   "Directory output batches");
static uint64_t data_ios;
SYSCTL_U64(_vfs_xfs, OID_AUTO, data_ios, CTLFLAG_RD, &data_ios, 0,
	   "File data GEOM reads");
static uint64_t disk_bytes;
SYSCTL_U64(_vfs_xfs, OID_AUTO, disk_bytes, CTLFLAG_RD, &disk_bytes, 0,
	   "File data bytes fetched");
static uint64_t indexed;
SYSCTL_U64(_vfs_xfs, OID_AUTO, indexed, CTLFLAG_RD, &indexed, 0,
	   "Indexed directory lookups");
static uint64_t index_blocks;
SYSCTL_U64(_vfs_xfs, OID_AUTO, index_blocks, CTLFLAG_RD, &index_blocks, 0,
	   "DA nodes and leaves examined");
#define BS 4096
#define CORE 176 /* v3 inode, first byte of data fork */
#define LOCAL 1
#define EXTENTS 2
#define XROOT 0x58465342U /* XFSB */
struct volume {
	struct sx inode_lock;
	bool failed;
	uint32_t next, prev, cycle;
	uint64_t logbase;
	bool logged;
	int stop_after, cachelarge;
	bool recovercore, recoverlayout, recoverlinux;
	const uint8_t *replay, *chain, *decoded, *replay_summary;
	unsigned chain_bytes, decoded_bytes, chain_ops;

	unsigned bs, dirbs;
	bool reflink;
	struct cache *cache;
	struct g_consumer *cp;
	struct vnode *dev;
	uint64_t root, blocks, freeblocks, logstart;
	uint32_t logblocks;
	uint32_t agsize, agcount, isize;
 uint32_t dir_ag; /* Directory placement, protected by inode_lock. */
	unsigned aglog, inoplog;
	uint8_t uuid[16], log_uuid[16];
};
struct node {
	struct timespec pending_time;
	unsigned pending, dirty_count;
	bool removed, home_dirty;
	uint64_t dirty_first, dirty_disk;
	uint64_t ino, size;
	uint64_t count;
	unsigned forklen;
	uint8_t data[]; /* complete inode; extents start at CORE */
};
#define NODE(v) ((struct node *)(v)->v_data)
#define VOL(v) ((struct volume *)(v)->v_mount->mnt_data)

/* Each successful read returns a private GEOM buffer owned by the caller. */
static int
read_block(struct volume *fs, uint64_t block, uint8_t **out)
{
	int error = 0;
	if (block >= fs->blocks)
		return EIO;
	*out = g_read_data(fs->cp, block * fs->bs, fs->bs, &error);
	return *out ? 0 : (error ? error : EIO);
}

#include "cache.inc"

/* Shared metadata must stay immutable while checking its CRC. */
static bool
valid_crc(const uint8_t *p, unsigned length, unsigned off)
{
	static const uint8_t zero[4];
	uint32_t crc = calculate_crc32c(~0U, p, off);
	crc = calculate_crc32c(crc, zero, 4);
	return ~calculate_crc32c(crc, p + off + 4, length - off - 4) ==
	       le32dec(p + off);
}

static int
superblock(struct volume *fs, bool rw)
{
	uint8_t *s;
	int e;
	fs->bs = BS;
	fs->blocks = fs->cp->provider->mediasize / BS;
	if (fs->cp->provider->sectorsize == 0 ||
	    BS % fs->cp->provider->sectorsize)
		return EINVAL;
	if ((e = read_block(fs, 0, &s)))
		return e;
	e = EINVAL;
	if (be32dec(s) != XROOT || (be16dec(s + 100) & 15) != 5 || s[126] != 0)
		goto out;
	unsigned sec = be16dec(s + 102);
	if (sec < 512 || sec > BS || !powerof2(sec) || !valid_crc(s, sec, 224))
		goto out;
	e = EOPNOTSUPP;
	/* Require ftype, internal log, power-of-two directory blocks.
	 * Allow sparse inodes, bigtime and large extent counters. */
	uint32_t incompat = be32dec(s + 216);
	fs->bs = be32dec(s + 4);
	if (!powerof2(fs->bs) || fs->bs < 1024 || fs->bs > 4096 ||
	    sec > fs->bs || fs->bs % fs->cp->provider->sectorsize || s[192] > 6)
		goto out;
	fs->blocks = fs->cp->provider->mediasize / fs->bs;
	fs->dirbs = fs->bs << s[192];
	if (fs->dirbs > 65536 || !(incompat & 1) || (incompat & ~0x2fU) ||
	    be32dec(s + 220) || be64dec(s + 16) || !be64dec(s + 48) ||
	    (be16dec(s + 100) & 0x4000))
		goto out;
	e = EINVAL;
	/* RW uses fixed-size sectors, v3 inodes, an internal log and
	 * single-level free-space trees. Never gate reads on write features. */
	if (rw &&
	    (fs->dirbs != BS || fs->bs != BS || sec != 512 ||
	     fs->cp->provider->sectorsize != 512 || be16dec(s + 104) != 512 ||
	     be64dec(s + 56) != 128 || be16dec(s + 176) || be32dec(s + 208) ||
	     (be32dec(s + 212) & ~4U) != 0xb || (incompat & ~4U) != 0x2b ||
	     be32dec(s + 196) > 1 || !powerof2(be32dec(s + 84)) ||
	     be32dec(s + 84) < 16384 || be32dec(s + 88) < 2 ||
	     be64dec(s + 8) < 2ULL * be32dec(s + 84) ||
	     be64dec(s + 144) > be64dec(s + 8))) {
		e = EOPNOTSUPP;
		printf("xfs: unsupported write geometry or features, try -o "
		       "ro\n");
		goto out;
	}
	fs->reflink = (be32dec(s + 212) & 4) != 0;
	fs->root = be64dec(s + 56);
	fs->agsize = be32dec(s + 84);
	fs->agcount = be32dec(s + 88);
	fs->isize = be16dec(s + 104);
	fs->aglog = s[124];
	fs->inoplog = s[123];
	uint64_t blocks = be64dec(s + 8);
	if (!fs->root || !fs->agcount || !blocks || blocks > fs->blocks ||
	    fs->aglog < 1 || fs->aglog > 31 || fs->inoplog > 3 ||
	    fs->isize < 512 || fs->isize != (fs->bs >> fs->inoplog) ||
	    fs->agsize <= (1U << (fs->aglog - 1)) ||
	    fs->agsize > (1U << fs->aglog) ||
	    (blocks - 1) / fs->agsize + 1 != fs->agcount)
		goto out;
	fs->logstart = be64dec(s + 48);
	fs->logblocks = be32dec(s + 96);
	fs->blocks = blocks;
	fs->freeblocks = MIN(blocks, be64dec(s + 144));
	/* A UUID change preserves the original metadata identity.
	 * The internal journal follows the new filesystem UUID. */
	memcpy(fs->log_uuid, s + 32, 16);
	memcpy(fs->uuid, s + ((incompat & 4) ? 248 : 32), 16);
	e = 0;
out:
	g_free(s);
	return e;
}

/* XFS encodes block numbers as AG number and AG-relative block.
 * Allocation groups need not be a power of two in length. */
static int
physical(struct volume *fs, uint64_t encoded, uint64_t *block)
{
	uint64_t ag = encoded >> fs->aglog;
	uint32_t rel = encoded & ((1U << fs->aglog) - 1);
	if (ag >= fs->agcount || rel >= fs->agsize)
		return EIO;
	*block = ag * fs->agsize + rel;
	return *block < fs->blocks ? 0 : EIO;
}

static int linux_recover(struct volume *,const uint8_t *);
static int replay_core(struct volume *, const uint8_t *);
static int replay_layout(struct volume *, const uint8_t *);
static int replay_chain(struct volume *, const uint8_t *);
#include "journal.inc"

static int
load_inode(struct volume *fs, uint64_t ino, struct node **out)
{
	uint64_t block;
	struct line *line;
	const uint8_t *p;
	int e = physical(fs, ino >> fs->inoplog, &block);
	if (e || !ino)
		return EIO;
	sx_slock(&fs->inode_lock);
	e = pin_metadata(fs, block, &line, 1);
	sx_sunlock(&fs->inode_lock);
	if (e)
		return e;
	p = line->data + (ino & ((1U << fs->inoplog) - 1)) * fs->isize;
	e = EIO;
	if (be16dec(p) != 0x494e || p[4] != 3 || be64dec(p + 152) != ino ||
	    memcmp(p + 160, fs->uuid, 16) || !valid_crc(p, fs->isize, 100))
		goto done;
	unsigned mode = be16dec(p + 2) & S_IFMT;
	uint64_t size = be64dec(p + 56);
	unsigned end = p[82] ? CORE + 8U * p[82] : fs->isize;
	if (end > fs->isize || size > INT64_MAX || !be32dec(p + 16))
		goto done;
	e = EOPNOTSUPP;
	if ((mode != S_IFDIR && mode != S_IFREG && mode != S_IFLNK) ||
	    (be16dec(p + 90) & 1))
		goto done;
	/* Keep the on-disk extent count independent of the writable leaf
	 * capacity. Readers descend a single path, even with NREXT64. */
	bool large = be64dec(p + 120) & 16;
	uint64_t count = large ? be64dec(p + 24) : be32dec(p + 76);
	if (count >= (1ULL << (large ? 48 : 31)))
		goto done;
	if (mode == S_IFLNK && size >= MAXPATHLEN)
		goto done;
	if (p[5] == LOCAL) {
		if (mode == S_IFREG || size > end - CORE || count)
			goto done;
	} else if (p[5] == BTREE) {
		if (end - CORE < 20 || !count)
			goto done;
	} else if (p[5] == EXTENTS) {
		if (count > (end - CORE) / 16)
			goto done;
	} else
		goto done;
	struct node *n = malloc(sizeof(*n) + fs->isize, M_XRO, M_WAITOK);
	n->pending = n->dirty_count = 0;
	n->removed = n->home_dirty = false;
	n->ino = ino;
	n->size = size;
	n->count = count;
	n->forklen = end - CORE;
	memcpy(n->data, p, fs->isize);
	*out = n;
	e = 0;
done:
	drop_line(line);
	return e;
}

#include "bmap.inc"

/* A single iterator serves lookup and readdir. Shortform cookies use indices,
 * other directories use byte positions. */
struct walk {
	struct componentname *name;
	struct uio *uio;
	uint64_t found;
	off_t index;
	bool full;
	uint8_t *batch;
	unsigned used, capacity;
	off_t cookie;
	/* Valid only for this readdir call and this initialized extent. */
	uint64_t next_lbn, next_disk;
	unsigned remaining;
};
static int
flush_dir(struct walk *w)
{
	if (!w->used)
		return 0;
	int e = uiomove(w->batch, w->used, w->uio);
	if (!e)
		w->uio->uio_offset = w->cookie;
	w->used = 0;
	atomic_add_64(&dir_batches, 1);
	return e;
}
static int
emit(struct walk *w, uint64_t ino, const uint8_t *name, unsigned len,
     unsigned type)
{
	static const uint8_t types[] = {DT_UNKNOWN, DT_REG, DT_DIR,
					DT_CHR,	    DT_BLK, DT_FIFO,
					DT_SOCK,    DT_LNK, DT_WHT};
	if (!ino || !len || len > MAXNAMLEN || type >= nitems(types) ||
	    memchr(name, 0, len) || memchr(name, '/', len))
		return EIO;
	if (w->name) {
		if (w->name->cn_namelen == len &&
		    !memcmp(name, w->name->cn_nameptr, len))
			w->found = ino;
		return 0;
	}
	if (w->index++ < w->uio->uio_offset || w->full)
		return 0;
	/* Keep complete, aligned dirents together. A cookie becomes visible
	 * only when its batch has reached the caller. */
	unsigned size = _GENERIC_DIRLEN(len);
	if (w->used + size > w->uio->uio_resid) {
		w->full = true;
		return 0;
	}
	if (w->used + size > w->capacity) {
		int e = flush_dir(w);
		if (e)
			return e;
	}
	struct dirent *d = (struct dirent *)(w->batch + w->used);
	memset(d, 0, size);
	d->d_fileno = ino;
	d->d_type = types[type];
	d->d_namlen = len;
	d->d_off = w->cookie = w->index;
	memcpy(d->d_name, name, len);
	d->d_reclen = size;
	w->used += size;
	return 0;
}

static int
short_dir(struct node *n, struct walk *w)
{
	const uint8_t *p = n->data + CORE, *end = p + n->size;
	if (n->size < 2)
		return EIO;
	unsigned count = p[0], width = p[1] ? 8 : 4;
	p += 2;
	if (end - p < width)
		return EIO;
	uint64_t parent = width == 8 ? be64dec(p) : be32dec(p);
	p += width;
	int e = emit(w, n->ino, (const uint8_t *)".", 1, 2);
	if (!e)
		e = emit(w, parent, (const uint8_t *)"..", 2, 2);
	for (unsigned i = 0; !e && i < count; i++) {
		if (end - p < 3)
			return EIO;
		unsigned len = p[0];
		p += 3; /* skip length and virtual offset */
		if (end - p < len + 1 + width)
			return EIO;
		const uint8_t *id = p + len + 1;
		e = emit(w, width == 8 ? be64dec(id) : be32dec(id), p, len,
			 p[len]);
		p = id + width;
	}
	return e;
}

static int
data_dir(struct volume *fs, struct node *n, struct walk *w, uint64_t lbn)
{

	uint64_t disk;
	uint8_t *p = NULL;
	int e = 0;
	struct line *line = NULL;
	if (fs->bs < fs->dirbs) {
		/* Directory blocks span multiple smaller filesystem blocks. */
		unsigned ratio = fs->dirbs / fs->bs;
		p = g_malloc(fs->dirbs, M_WAITOK);
		for (unsigned j = 0; j < ratio; j++) {
			uint64_t phys;
			e = map_block(fs, n, lbn * ratio + j, &phys);
			if (e || !phys) {
				if (!e && j)
					e = EIO;
				goto out;
			}
			if (!j)
				disk = phys;
			struct line *piece;
			if ((e = pin_metadata(fs, phys, &piece, 1)))
				goto out;
			memcpy(p + j * fs->bs, piece->data, fs->bs);
			drop_line(piece);
		}
	} else {

		unsigned run = 1;

		if (!w->name && w->remaining && lbn == w->next_lbn) {
			disk = w->next_disk;
			run = w->remaining;
		} else
			e = map_run(fs, n, lbn, &disk, &run);
		if (e || !disk)
			return e;
		if (!w->name) {
			w->next_lbn = lbn + 1;
			w->next_disk = disk + 1;
			w->remaining = run - 1;
		}

		if ((e = pin_metadata(
			 fs, disk, &line,
			 w->name ? 1 : MIN(run, n->size / fs->dirbs - lbn))))
			return e;
		p = line->data;
	}
	e = EIO;
	atomic_add_64(&dir_reads, 1);
	bool single = be32dec(p) == 0x58444233;
	if ((single ? n->size != fs->dirbs : be32dec(p) != 0x58444433) ||
	    !valid_crc(p, fs->dirbs, 4) ||
	    be64dec(p + 8) != disk * (fs->bs / 512) ||
	    memcmp(p + 24, fs->uuid, 16) || be64dec(p + 40) != n->ino)
		goto out;
	/* XDB3: data entries followed by leaf records and an eight-byte tail.
	 */
	unsigned leaves = single ? be32dec(p + fs->dirbs - 8) : 0;
	if (leaves > (fs->dirbs - 72) / 8)
		goto out;
	unsigned end = single ? fs->dirbs - 8 - leaves * 8 : fs->dirbs;
	for (unsigned pos = 64; pos < end;) {
		uint8_t *r = p + pos;
		bool unused = be16dec(r) == 0xffff;
		if (!unused && end - pos < 16)
			goto out;
		unsigned step =
		    unused ? be16dec(r + 2) : roundup2(12U + r[8], 8);
		if (step < 8 || step % 8 || step > end - pos ||
		    be16dec(r + step - 2) != pos)
			goto out;
		if (!unused) {
			w->index = lbn * fs->dirbs + pos;
			int err = emit(w, be64dec(r), r + 9, r[8], r[9 + r[8]]);
			if (err) {
				e = err;
				goto out;
			}
		}
		if (w->found || w->full)
			break;
		pos += step;
	}
	e = 0;
out:
	if (line)
		drop_line(line);
	else
		g_free(p);
	return e;
}

#include "index.inc"

/* Enumerate data blocks sequentially. Only name lookups use the index. */
static int
block_dir(struct volume *fs, struct node *n, struct walk *w)
{
	if (!n->size || n->size % fs->dirbs || n->size > (1ULL << 35))
		return EOPNOTSUPP;
	if (w->name && n->size > fs->dirbs)
		return index_lookup(fs, n, w);
	uint64_t first = w->uio ? w->uio->uio_offset / fs->dirbs : 0;
	for (uint64_t i = first; i < n->size / fs->dirbs; i++) {
		int e = data_dir(fs, n, w, i);
		if (e || w->found || w->full)
			return e;
	}
	return 0;
}

static int
iterate(struct vnode *vp, struct walk *w)
{
	if (vp->v_type != VDIR)
		return ENOTDIR;
	struct node *n = NODE(vp);
	return n->data[5] == LOCAL ? short_dir(n, w) : block_dir(VOL(vp), n, w);
}

static int
xreaddir(struct vop_readdir_args *ap)
{
	if (ap->a_ncookies)
		return EOPNOTSUPP;
	if (ap->a_uio->uio_offset < 0)
		return EINVAL;
	struct walk w = {.uio = ap->a_uio};
	ssize_t before = w.uio->uio_resid;
	w.capacity = MAX(sizeof(struct dirent), MIN(32768, before));
	w.batch = malloc(w.capacity, M_XRO, M_WAITOK);
	int e = iterate(ap->a_vp, &w);
	if (!e)
		e = flush_dir(&w);
	free(w.batch, M_XRO);
	if (ap->a_eofflag)
		*ap->a_eofflag = !e && !w.full;
	if (!e && w.full && w.uio->uio_resid == before)
		return EINVAL;
	return e;
}

/* Large directories can edit existing data and index blocks without
 * rewriting their BMAP fork. Keep the growth path separate. */
static bool
large_dir(struct node *n)
{
 return n->data[5]==BTREE && n->size && n->size<=(1ULL<<35) &&
 !(n->size%BS) && n->count>21 &&
 (n->count>BM_LIMIT || n->size>2015ULL*BS || be32dec(n->data+CORE)!=0x10001);
}
static bool
writable_dir(struct node *n)
{
	return n->data[5] == LOCAL ||
	       ((n->data[5] == EXTENTS ||
		 (n->data[5] == BTREE && n->count > 21 &&
		  n->count <= BM_LIMIT && n->forklen == 336 &&
		  be32dec(n->data + CORE) == 0x10001)) &&
		n->size && n->size <= ((BS - 64) / 2 - 1) * BS &&
		!(n->size % BS) && n->count &&
		(n->data[5] == BTREE || n->count <= n->forklen / 16));
}
static int
xlookup(struct vop_cachedlookup_args *ap)
{
	struct vnode *dir = ap->a_dvp;
	struct componentname *c = ap->a_cnp;
	*ap->a_vpp = NULL;
	/* Each operation checks its supported directory formats
	 * separately. */
	bool existing = (c->cn_nameiop == CREATE || c->cn_nameiop == DELETE ||
			 c->cn_nameiop == RENAME) &&
			!(dir->v_mount->mnt_flag & MNT_RDONLY);
	if (!existing && c->cn_nameiop != LOOKUP && (c->cn_flags & ISLASTCN))
		return EROFS;
	int e; /* vfs_cache_lookup already checked directory search permissions.
		*/
	struct walk w = {.name = c};
	if ((e = iterate(dir, &w)))
		return e;
	if (!w.found) {
		if (existing &&
		    (c->cn_nameiop == CREATE || c->cn_nameiop == RENAME) &&
		    (c->cn_flags & ISLASTCN)) {
			if (c->cn_cred->cr_uid || (!writable_dir(NODE(dir)) && !large_dir(NODE(dir))))
				return EROFS;
			return EJUSTRETURN;
		}
		if ((c->cn_flags & MAKEENTRY) && !(c->cn_flags & ISDOTDOT))
			cache_enter(dir, NULL, c);
		return ENOENT;
	}
	if (w.found == NODE(dir)->ino) {
		vref(dir);
		*ap->a_vpp = dir;
		return 0;
	}
	if (c->cn_flags & ISDOTDOT)
		return vn_vget_ino(dir, w.found, c->cn_lkflags, ap->a_vpp);
	e = VFS_VGET(dir->v_mount, w.found, c->cn_lkflags, ap->a_vpp);
	if (!e && (c->cn_flags & MAKEENTRY))
		cache_enter(dir, *ap->a_vpp, c);
	return e;
}

#include "write.inc"
#include "punch.inc"
#include "create.inc"
#include "recover.inc"
#include "linuxredo.inc"
#include "vmio.inc"

#include "attributes.inc"
#include "attrwrite.inc"
static int
xreadlink(struct vop_readlink_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct node *n = NODE(vp);
	struct volume *fs = VOL(vp);
	if (vp->v_type != VLNK)
		return EINVAL;
	if (n->data[5] == LOCAL)
		return uiomove(n->data + CORE, n->size, ap->a_uio);
	/* Validate the complete XSLM chain before exposing any bytes. */
	uint8_t *target = malloc(n->size + 1, M_XRO, M_WAITOK);
	unsigned pos = 0;
	int e = 0;
	for (unsigned i = 0; pos < n->size; i++) {
		uint64_t block;
		uint8_t *p;
		e = map_block(fs, n, i, &block);
		if (e || !block) {
			e = EIO;
			break;
		}
		if ((e = read_block(fs, block, &p)))
			break;
		unsigned len = be32dec(p + 8);
		if (be32dec(p) != 0x58534c4d || be32dec(p + 4) != pos || !len ||
		    len > fs->bs - 56 || len > n->size - pos ||
		    !valid_crc(p, fs->bs, 12) || memcmp(p + 16, fs->uuid, 16) ||
		    be64dec(p + 32) != n->ino ||
		    be64dec(p + 40) != block * (fs->bs / 512) ||
		    memchr(p + 56, 0, len))
			e = EIO;
		if (!e) {
			memcpy(target + pos, p + 56, len);
			pos += len;
		}
		g_free(p);
		if (e)
			break;
	}
	if (!e)
		e = uiomove(target, pos, ap->a_uio);
	free(target, M_XRO);
	return e;
}

static int
xaccess(struct vop_access_args *ap)
{
	uint8_t *p = NODE(ap->a_vp)->data;
	if ((ap->a_accmode & VWRITE) &&
	    ((!write_slot(ap->a_vp) &&
	      !(ap->a_vp->v_type == VDIR && writable_dir(NODE(ap->a_vp)) &&
		!(ap->a_vp->v_mount->mnt_flag & MNT_RDONLY))) ||
	     ap->a_cred->cr_uid != 0))
		return EROFS;
	if (p[82]) {
		struct acl *acl =
		    malloc(sizeof(*acl), M_XRO, M_WAITOK | M_ZERO);
		int err = decode_acl(ap->a_vp, ACL_TYPE_ACCESS, acl);
		if (!err)
			err = vaccess_acl_posix1e(
			    ap->a_vp->v_type, be32dec(p + 8), be32dec(p + 12),
			    acl, ap->a_accmode, ap->a_cred);
		free(acl, M_XRO);
		if (err != ENOATTR)
			return err;
	}
	return vaccess(ap->a_vp->v_type, be16dec(p + 2) & 07777, be32dec(p + 8),
		       be32dec(p + 12), ap->a_accmode, ap->a_cred);
}

static struct timespec
xtime(const uint8_t *p, unsigned offset)
{
	struct timespec t;
	if (be64dec(p + 120) & 8) {
		uint64_t ns = be64dec(p + offset);
		t.tv_sec = (int64_t)(ns / 1000000000) + INT32_MIN;
		t.tv_nsec = ns % 1000000000;
	} else {
		t.tv_sec = (int32_t)be32dec(p + offset);
		t.tv_nsec = be32dec(p + offset + 4);
	}
	return t;
}

static int
xgetattr(struct vop_getattr_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct node *n = NODE(vp);
	uint8_t *p = n->data;
	struct vattr *a = ap->a_vap;
	VATTR_NULL(a);
	a->va_type = vp->v_type;
	a->va_mode = be16dec(p + 2) & 07777;
	a->va_nlink = be32dec(p + 16);
	a->va_uid = be32dec(p + 8);
	a->va_gid = be32dec(p + 12);
	a->va_fsid = vp->v_mount->mnt_stat.f_fsid.val[0];
	a->va_fileid = n->ino;
	a->va_size = n->size;
	a->va_blocksize = VOL(vp)->bs;
	a->va_bytes = be64dec(p + 64) * VOL(vp)->bs;
	a->va_gen = be32dec(p + 92);
	a->va_flags = 0;
	a->va_rdev = NODEV;
	a->va_atime = xtime(p, 32);
	a->va_mtime = xtime(p, 40);
	a->va_ctime = xtime(p, 48);
	a->va_birthtime = xtime(p, 144);
	if (n->pending)
		a->va_mtime = a->va_ctime = n->pending_time;
	return 0;
}

static int
xcmp(struct vnode *vp, void *arg)
{
	return NODE(vp)->ino != *(ino_t *)arg;
}

static int
xget(struct mount *mp, ino_t ino, int flags, struct vnode **vpp)
{
	struct volume *fs = mp->mnt_data;
	struct node *n;
	struct vnode *vp;
	unsigned hash = (unsigned)(ino ^ (ino >> 32));
	*vpp = NULL;
	int e = vfs_hash_get(mp, hash, flags, curthread, vpp, xcmp, &ino);
	if (e || *vpp)
		return e;
	if ((e = load_inode(fs, ino, &n)))
		return e;
	if ((e = getnewvnode("xfs", mp, &xops, &vp))) {
		free(n, M_XRO);
		return e;
	}
	lockmgr(vp->v_vnlock, LK_EXCLUSIVE, NULL);
	vp->v_data = n;
	vp->v_type = IFTOVT(be16dec(n->data + 2));
	if (ino == fs->root)
		vp->v_vflag |= VV_ROOT;
	if ((e = insmntque(vp, mp))) {
		free(n, M_XRO);
		return e;
	}
	e = vfs_hash_insert(vp, hash, flags, curthread, vpp, xcmp, &ino);
	if (e || *vpp)
		return e;
	*vpp = vp;
	return 0;
}

static int
xroot(struct mount *mp, int flags, struct vnode **vpp)
{
	struct volume *fs = mp->mnt_data;
	return xget(mp, fs->root, flags, vpp);
}

static int
xreclaim(struct vop_reclaim_args *ap)
{
	struct vnode *vp = ap->a_vp;
	if (!NODE(vp)->removed)
		vfs_hash_remove(vp);
	free(vp->v_data, M_XRO);
	vp->v_data = NULL;
	return 0;
}

static int
xstat(struct mount *mp, struct statfs *s)
{
	struct volume *fs = mp->mnt_data;
	s->f_bsize = s->f_iosize = fs->bs;
	s->f_blocks = fs->blocks;
	s->f_bfree = s->f_bavail = fs->freeblocks;
	s->f_files = s->f_ffree = 0;
	s->f_namemax = 255;
	return 0;
}

static void
close_device(struct volume *fs)
{
#if __FreeBSD_version >= 1500000
	g_vfs_close_unlocked(fs->cp);
#else
	g_topology_lock();
	g_vfs_close(fs->cp);
	g_topology_unlock();
#endif
}

static int
xmount(struct mount *mp)
{
	static const char *opts[] = {"from",	    "cachelarge",
				     "recovercore", "recoverlayout", "recoverlinux",
#ifdef XFS_FAULT_INJECTION
				     "stopcommit",
#endif
				     NULL};
	struct nameidata nd;
	struct vnode *dev;
	struct volume *fs;
	struct node *root;
	int e;
	if (mp->mnt_flag & MNT_UPDATE)
		return EOPNOTSUPP;
	bool rw = !(mp->mnt_flag & MNT_RDONLY);

	if ((e = priv_check(curthread, PRIV_VFS_MOUNT)))
		return e;
	if ((e = vfs_filteropt(mp->mnt_optnew, opts)))
		return e;
	char *path = vfs_getopts(mp->mnt_optnew, "from", &e);
	if (!path)
		return e;
	NDINIT(&nd, LOOKUP, FOLLOW | LOCKLEAF, UIO_SYSSPACE, path);
	if ((e = namei(&nd)))
		return e;
	NDFREE_PNBUF(&nd);
	dev = nd.ni_vp;
	if (!vn_isdisk_error(dev, &e)) {
		vput(dev);
		return e;
	}
	if ((e = VOP_ACCESS(dev, VREAD | (rw ? VWRITE : 0), curthread->td_ucred,
			    curthread))) {
		vput(dev);
		return e;
	}
	fs = malloc(sizeof(*fs), M_XRO, M_WAITOK | M_ZERO);
	fs->dev = dev;

	fs->recoverlinux = rw && !vfs_getopt(mp->mnt_optnew, "recoverlinux", NULL, NULL);
	fs->recoverlayout =
	    rw && !vfs_getopt(mp->mnt_optnew, "recoverlayout", NULL, NULL);
	fs->recovercore =
	    rw && !vfs_getopt(mp->mnt_optnew, "recovercore", NULL, NULL);
	fs->cachelarge = !vfs_getopt(mp->mnt_optnew, "cachelarge", NULL, NULL);
#ifdef XFS_FAULT_INJECTION
	fs->stop_after = !vfs_getopt(mp->mnt_optnew, "stopcommit", NULL, NULL);
#endif
	sx_init(&fs->inode_lock, "xfs inode updates");
	fs->cache = malloc(sizeof(*fs->cache), M_XRO, M_WAITOK | M_ZERO);
	mtx_init(&fs->cache->lock, "xfs cache", NULL, MTX_DEF);
	g_topology_lock();
	e = g_vfs_open(dev, &fs->cp, "xfs", rw);
	g_topology_unlock();
	VOP_UNLOCK(dev);
	if (e)
		goto fail;
	e = superblock(fs, rw);
	if (!e && (e = log_check(fs)) != 0) {
		atomic_add_64(&log_rejects, 1);
		printf("xfs: refusing %s: dirty, unsupported or invalid "
		       "internal log (error %d)\n",
		       path, e);
	}
	if (!e)
		e = load_inode(fs, fs->root, &root);
	if (!e) {
		if ((be16dec(root->data + 2) & S_IFMT) != S_IFDIR)
			e = EINVAL;
		else if (root->data[5] != LOCAL &&
			 (root->size % fs->dirbs || root->size > (1ULL << 35)))
			e = EOPNOTSUPP;
		free(root, M_XRO);
	}
	if (e) {
		close_device(fs);
		goto fail;
	}
	mp->mnt_iosize_max = MIN(maxphys, 1024UL * 1024);
	if (dev->v_rdev->si_iosize_max)
		mp->mnt_iosize_max =
		    MIN(mp->mnt_iosize_max, dev->v_rdev->si_iosize_max);
	mp->mnt_data = fs;
	mp->mnt_flag |= MNT_ACLS | MNT_NOSUID | MNT_NOEXEC;
	vfs_getnewfsid(mp);
	vfs_mountedfrom(mp, path);
	return xstat(mp, &mp->mnt_stat);
fail:
	vrele(dev);
	sx_destroy(&fs->inode_lock);
	destroy_cache(fs->cache);
	free(fs, M_XRO);
	return e;
}

/* The last reader can still be releasing vnode references when
 * umount begins. Retry only ordinary busy flushes, never force a
 * close or tear down GEOM while any vnode is still in use. */
static uint64_t flush_retries;
SYSCTL_U64(_vfs_xfs, OID_AUTO, flush_retries, CTLFLAG_RD, &flush_retries, 0,
	   "Additional non-forced vnode flush attempts");

static int
xunmount(struct mount *mp, int flags)
{
	struct volume *fs = mp->mnt_data;
	int e = vflush(mp, 0, (flags & MNT_FORCE) ? FORCECLOSE : 0, curthread);
	for (unsigned retry = 0;
	     e == EBUSY && !(flags & MNT_FORCE) && retry < 4; retry++) {
		atomic_add_64(&flush_retries, 1);
		pause("xfsdrain", MAX(1, hz / 100));
		e = vflush(mp, 0, 0, curthread);
	}
	if (e)
		return e;
	if (fs->logged && !fs->failed) {
		e = xw_record(fs, NULL, 0);
		if (e) {
			fs->failed = true;
			return e;
		}
	}
	close_device(fs);
	vrele(fs->dev);
	sx_destroy(&fs->inode_lock);
	destroy_cache(fs->cache);
	free(fs, M_XRO);
	mp->mnt_data = NULL;
	return 0;
}

static struct vop_vector xops = {.vop_default = &default_vnodeops,
				 .vop_access = xaccess,
				 .vop_getacl = xgetacl,
				 .vop_getextattr = xattr_get,
				 .vop_setextattr = xattr_set,
				 .vop_deleteextattr = xattr_delete,
				 .vop_listextattr = xattr_list,
				 .vop_getattr = xgetattr,
				 .vop_lookup = vfs_cache_lookup,
				 .vop_cachedlookup = xlookup,
				 .vop_create = xw_create,
				 .vop_rename = xrename,
				 .vop_remove = xw_remove,
				 .vop_mkdir = xw_mkdir,
				 .vop_rmdir = xw_rmdir,
				 .vop_setattr = xw_setattr,
				 .vop_open = xopen,
				 .vop_close = xw_close,
				 .vop_write = xw_write,
				 .vop_deallocate = xfs_deallocate,
				 .vop_fsync = xw_fsync,
				 .vop_bmap = xbmap,
				 .vop_strategy = xstrategy,
				 .vop_read_pgcache = xpgread,
				 .vop_read = xread,
				 .vop_readlink = xreadlink,
				 .vop_readdir = xreaddir,
				 .vop_reclaim = xreclaim};
VFS_VOP_VECTOR_REGISTER(xops);
static struct vfsops xfsops = {.vfs_mount = xmount,
			       .vfs_unmount = xunmount,
			       .vfs_root = xroot,
			       .vfs_statfs = xstat,
			       .vfs_vget = xget};
VFS_SET(xfsops, xfs, 0);
MODULE_VERSION(xfs, 1);
