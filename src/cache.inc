/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Per-mount read-only caches. A line owns its GEOM allocation. Readers take
 * a reference while holding the table lock and release it after copying.
 * No disk operation, memory allocation or uiomove runs under that lock.
 */
#define META_LINES 512
struct line {
	unsigned refs;
	uint64_t start;
	unsigned bytes;
	uint8_t *data;
};
struct cache {
	struct mtx lock;
	struct line *meta[META_LINES];
};
static void
drop_line(struct line *line)
{
	if (line && refcount_release(&line->refs)) {
		g_free(line->data);
		free(line, M_XRO);
	}
}

static void
destroy_cache(struct cache *cache)
{
	/* No vnodes remain after vflush. */
	for (unsigned i = 0; i < META_LINES; i++)
		drop_line(cache->meta[i]);

	mtx_destroy(&cache->lock);
	free(cache, M_XRO);
}

static struct line *
probe(struct cache *c, struct line **slot, uint64_t block)
{
	mtx_lock(&c->lock);
	struct line *l = *slot;
	if (l && block == l->start)
		refcount_acquire(&l->refs);
	else
		l = NULL;
	mtx_unlock(&c->lock);
	return l;
}

static struct line *
publish(struct cache *c, struct line **slot, uint64_t block, unsigned bytes,
	uint8_t *data)
{
	struct line *l = malloc(sizeof(*l), M_XRO, M_WAITOK);
	refcount_init(&l->refs, 2); /* table and current caller */
	l->start = block;
	l->bytes = bytes;
	l->data = data;
	mtx_lock(&c->lock);
	struct line *old = *slot;
	*slot = l;
	mtx_unlock(&c->lock);
	drop_line(old);
	return l;
}

/* Pin a metadata line. Drop the reference after reading immutable bytes. */
static int
pin_metadata(struct volume *fs, uint64_t block, struct line **out, unsigned run)
{
	struct cache *c = fs->cache;
	struct line **slot = &c->meta[(block ^ (block >> 9)) % META_LINES];
	struct line *l = probe(c, slot, block);
	if (!l) {
		/* For directory enumeration fetch adjacent physical blocks in
		 * one request. The caller supplies the initialized extent
		 * length. Each block is independently CRC/owner checked before
		 * use. */
		unsigned count = MIN(run, MIN(32U, maxphys / fs->bs));
		if (!count || block >= fs->blocks || count > fs->blocks - block)
			return EIO;
		int e = 0;
		uint8_t *p =
		    g_read_data(fs->cp, block * fs->bs, count * fs->bs, &e);
		if (!p)
			return e ? e : EIO;
		for (unsigned i = 1; i < count; i++) {
			uint64_t next = block + i;
			struct line **other =
			    &c->meta[(next ^ (next >> 9)) % META_LINES];
			uint8_t *copy = g_malloc(fs->bs, M_WAITOK);
			memcpy(copy, p + i * fs->bs, fs->bs);
			drop_line(publish(c, other, next, fs->bs, copy));
		}
		if (count > 1) {
			atomic_add_64(&dir_prefetch, count - 1);
			uint8_t *first = g_malloc(fs->bs, M_WAITOK);
			memcpy(first, p, fs->bs);
			g_free(p);
			p = first;
		}
		l = publish(c, slot, block, fs->bs, p);
		atomic_add_64(&meta_misses, 1);
	} else
		atomic_add_64(&meta_hits, 1);
	*out = l;
	return 0;
}

static int
metadata_run(struct volume *fs, uint64_t block, uint8_t **out, unsigned run)
{
	struct line *l;
	int e = pin_metadata(fs, block, &l, run);
	if (e)
		return e;
	*out = g_malloc(fs->bs, M_WAITOK);
	memcpy(*out, l->data, fs->bs);
	drop_line(l);
	return 0;
}

static int
metadata(struct volume *fs, uint64_t block, uint8_t **out)
{
	return metadata_run(fs, block, out, 1);
}
