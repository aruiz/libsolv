/*
 * This program is licensed under the BSD license, read LICENSE.BSD
 * for further information
 */

/*
 * repo_rpmmd_update.c
 *
 * Update a repo to a new version of a zchunk compressed primary.xml by
 * only parsing the chunks that are new.
 *
 * This works because the metadata creators start a new chunk at a package
 * boundary, so that each chunk contains complete <package> elements. We
 * store the checksum and the number of packages of every chunk in the
 * REPOSITORY_ZCHUNKINDEX meta attribute. As solv files keep the order of
 * the solvables, that is enough to find the solvables of a chunk.
 */

#define LIBSOLV_INTERNAL

#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pool.h"
#include "repo.h"
#include "util.h"
#include "solvversion.h"
#include "repo_rpmmd.h"

#ifdef ENABLE_ZCHUNK_COMPRESSION

#include "solv_xfopen.h"
#include "solv_zchunk.h"

#define INDEX_VERSION 1

/* Do a complete parse after that many updates in a row. Solv files have no
 * checksum, this makes sure that a damaged package does not stay forever. */
#define MAX_UPDATES 30

/* do a complete parse if less than a third of the data can be kept */
#define WORTH_UPDATING(reused, total) ((reused) >= (total) / 3)

struct chunk {
  const unsigned char *chksum;
  unsigned int len;		/* uncompressed length */
  int first;			/* offset of first solvable */
  int count;			/* number of solvables */
  int used;			/* already matched / taken from the old data */
};

struct update {
  struct solv_zchunk *zck;
  struct chunk *chunks;
  int nchunks;
  int current;			/* next chunk */
  const unsigned char *buf;
  unsigned int avail;
  int nparsed;			/* number of packages in the parsed chunks */
  int bad_layout;		/* chunks are not split at package boundaries */
  int error;
};

static inline int
is_space(char c)
{
  return c == ' ' || c == '\n' || c == '\t' || c == '\r';
}

static inline int
is_package_start(const char *p, const char *end)
{
  return end - p > 8 && !memcmp(p, "<package", 8) && (is_space(p[8]) || p[8] == '>');
}

/* Count the packages of a chunk and check if it only consists of complete
 * packages. The caller verifies the sum with the number of packages the xml
 * parser saw, so this does not need to understand things like CDATA. */
static int
scan_chunk(struct update *up, const char *p, unsigned int len, int isfirst, int islast)
{
  const char *end = p + len;
  const char *s;
  int count = 0;

  while (p < end && is_space(*p))
    p++;
  while (end > p && is_space(end[-1]))
    end--;
  for (s = p; s < end && (s = memchr(s, '<', end - s)) != 0; s++)
    if (is_package_start(s, end))
      count++;
  if (isfirst)
    {
      /* just the start of the document */
      if (count || p == end || end[-1] != '>')
	up->bad_layout = 1;
      return count;
    }
  if (islast)
    {
      if (end - p < 11 || memcmp(end - 11, "</metadata>", 11) != 0)
	up->bad_layout = 1;
      else
	end -= 11;
      while (end > p && is_space(end[-1]))
	end--;
    }
  if (p == end)
    return count;
  if (!is_package_start(p, end) || end - p < 10 || memcmp(end - 10, "</package>", 10) != 0)
    up->bad_layout = 1;
  return count;
}

/* feed the chunks we need into the xml parser */
static ssize_t
update_read(void *cookie, char *buf, size_t len)
{
  struct update *up = cookie;
  static const char closing[] = "</metadata>\n";

  while (!up->avail)
    {
      struct chunk *c;
      int islast;
      if (up->error)
	return -1;
      if (up->current == up->nchunks)
	return 0;
      c = up->chunks + up->current++;
      islast = up->current == up->nchunks;
      up->buf = solv_zchunk_nextchunk(up->zck, c->used, &up->avail);
      if (!up->buf)
	{
	  up->avail = 0;
	  up->error = 1;
	  return -1;
	}
      if (c->used)
	{
	  up->avail = 0;
	  if (islast)
	    {
	      /* the end of the document was in a chunk that we skipped */
	      up->buf = (const unsigned char *)closing;
	      up->avail = sizeof(closing) - 1;
	    }
	  continue;
	}
      c->count = scan_chunk(up, (const char *)up->buf, up->avail, c == up->chunks, islast);
      c->first = up->nparsed;
      up->nparsed += c->count;
    }
  if (len > up->avail)
    len = up->avail;
  memcpy(buf, up->buf, len);
  up->buf += len;
  up->avail -= len;
  return len;
}

static int
update_close(void *cookie)
{
  return 0;
}

static unsigned char *
index_header(const char *language, unsigned int chksumtype, unsigned int chksumlen, const unsigned char *dictchksum, int *lenp)
{
  int langlen = language ? strlen(language) : 0;
  int verlen = strlen(solv_version);
  unsigned char *hdr, *p;

  if (langlen > 255)
    langlen = 255;
  p = hdr = solv_malloc(5 + verlen + langlen + chksumlen);
  *p++ = INDEX_VERSION;
  *p++ = chksumtype;
  *p++ = chksumlen;
  /* a different libsolv version may create different data */
  *p++ = verlen;
  memcpy(p, solv_version, verlen);
  p += verlen;
  *p++ = langlen;
  if (langlen)
    memcpy(p, language, langlen);
  p += langlen;
  /* the chunk checksums are about the compressed data, so they are
   * only comparable if the same dictionary is used */
  memcpy(p, dictchksum, chksumlen);
  p += chksumlen;
  *lenp = p - hdr;
  return hdr;
}

static void
write_index(Repodata *data, const unsigned char *hdr, int hdrlen, int nupdates, struct chunk *chunks, int nchunks, unsigned int chksumlen)
{
  int i;
  unsigned char *index, *p;

  if (nchunks > (0x3fffffff - hdrlen - 1) / (int)(chksumlen + 4))
    return;
  p = index = solv_malloc(hdrlen + 1 + nchunks * (chksumlen + 4));
  memcpy(p, hdr, hdrlen);
  p += hdrlen;
  *p++ = nupdates;
  for (i = 0; i < nchunks; i++)
    {
      unsigned int count = chunks[i].count;
      memcpy(p, chunks[i].chksum, chksumlen);
      p += chksumlen;
      *p++ = count >> 24;
      *p++ = count >> 16;
      *p++ = count >> 8;
      *p++ = count;
    }
  repodata_set_binary(data, SOLVID_META, REPOSITORY_ZCHUNKINDEX, index, p - index);
  solv_free(index);
}

/* returns the old chunks if the index is usable and matches the repo */
static struct chunk *
read_index(Repo *repo, const unsigned char *hdr, int hdrlen, unsigned int chksumlen, unsigned char **indexp, int *nchunksp, int *nupdatesp)
{
  Repodata *data;
  const unsigned char *blob, *p;
  struct chunk *chunks;
  int i, len, nchunks;
  int count = repo->end - repo->start;
  int sum = 0;

  *indexp = 0;
  *nchunksp = 0;
  if (repo->nrepodata != 2 || !count || count != repo->nsolvables || repo->end != repo->pool->nsolvables)
    return 0;
  data = repo_id2repodata(repo, 1);
  if (data->localpool)
    return 0;
  blob = repodata_lookup_binary(data, SOLVID_META, REPOSITORY_ZCHUNKINDEX, &len);
  if (!blob || len <= hdrlen + 1 || memcmp(blob, hdr, hdrlen) != 0 || (len - hdrlen - 1) % (chksumlen + 4) != 0)
    return 0;
  *nupdatesp = blob[hdrlen++];
  if (*nupdatesp >= MAX_UPDATES)
    return 0;
  /* the lookup result is only valid until the next lookup */
  *indexp = solv_memdup(blob, len);
  nchunks = (len - hdrlen) / (chksumlen + 4);
  chunks = solv_calloc(nchunks, sizeof(*chunks));
  for (i = 0, p = *indexp + hdrlen; i < nchunks; i++, p += 4)
    {
      unsigned int n;
      chunks[i].chksum = p;
      p += chksumlen;
      n = (unsigned int)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
      if (n > (unsigned int)(count - sum))
	break;
      chunks[i].first = sum;
      chunks[i].count = n;
      sum += n;
    }
  if (i < nchunks || sum != count)
    {
      solv_free(chunks);
      *indexp = solv_free(*indexp);
      return 0;
    }
  *nchunksp = nchunks;
  return chunks;
}

static int
cmp_chunk(const void *ap, const void *bp, void *dp)
{
  const struct chunk *a = *(struct chunk **)ap, *b = *(struct chunk **)bp;
  int r = memcmp(a->chksum, b->chksum, *(unsigned int *)dp);
  return r ? r : a->first - b->first;
}

/* find the new chunks in the old data. Returns true if it is worth it. */
static int
match_chunks(struct chunk *chunks, int nchunks, struct chunk *old, int nold, unsigned int chksumlen)
{
  struct chunk **sorted = solv_calloc(nold, sizeof(*sorted));
  unsigned long long total = 0, reused = 0;
  int i;

  for (i = 0; i < nold; i++)
    sorted[i] = old + i;
  solv_sort(sorted, nold, sizeof(*sorted), cmp_chunk, &chksumlen);
  /* the first chunk is the start of the document, it's always needed */
  for (i = 1; i < nchunks; i++)
    {
      int l = 0, h = nold;
      total += chunks[i].len;
      while (l < h)
	{
	  int m = l + (h - l) / 2;
	  if (memcmp(sorted[m]->chksum, chunks[i].chksum, chksumlen) < 0)
	    l = m + 1;
	  else
	    h = m;
	}
      while (l < nold && sorted[l]->used && !memcmp(sorted[l]->chksum, chunks[i].chksum, chksumlen))
	l++;
      if (l == nold || memcmp(sorted[l]->chksum, chunks[i].chksum, chksumlen) != 0)
	continue;
      sorted[l]->used = 1;
      chunks[i].used = 1;
      chunks[i].first = sorted[l]->first;
      chunks[i].count = sorted[l]->count;
      reused += chunks[i].len;
    }
  solv_free(sorted);
  return reused && WORTH_UPDATING(reused, total);
}

/* remove everything that is not from the primary.xml */
static void
strip_old_data(Repo *repo)
{
  Id p;
  Solvable *s;

  /* contains the old repomd.xml data and the list of added file provides */
  repodata_free_meta(repo_id2repodata(repo, 1));
  /* now that the list is gone, we also need to remove the added provides */
  FOR_REPO_SOLVABLES(repo, p, s)
    {
      Id *idp;
      if (!s->provides)
	continue;
      for (idp = repo->idarraydata + s->provides; *idp; idp++)
	if (*idp == SOLVABLE_FILEMARKER)
	  {
	    *idp = 0;
	    break;
	  }
      if (repo->idarraydata[s->provides] == 0)
	s->provides = 0;
    }
  repo->lastoff = 0;		/* we may have truncated the last array */
}

/* returns 1 on success, 0 if a complete parse should be tried, -1 on error */
static int
do_update(Repo *repo, FILE *fp, const char *language, int flags, int full, int *reusedp)
{
  Pool *pool = repo->pool;
  struct solv_zchunk_info *infos = 0;
  struct update up;
  struct chunk *old = 0;
  unsigned char *hdr = 0, *index = 0;
  const unsigned char *dictchksum;
  unsigned int chksumtype, chksumlen;
  int i, j, fd, nold, hdrlen, nupdates = 0, nreused = 0, ret = -1;
  int start, oldcount;
  Repodata *data;
  Queue order;
  FILE *zfp, *xfp;

  memset(&up, 0, sizeof(up));
  if (full)
    repo_empty(repo, 1);

  /* the zchunk code closes the file, so work on a duplicate */
  if (fseek(fp, 0, SEEK_SET) != 0 || (fd = dup(fileno(fp))) == -1)
    return pool_error(pool, -1, "repo_update_rpmmd: need a seekable file");
  solv_setcloexec(fd, 1);
  if ((zfp = fdopen(fd, "r")) == 0)
    {
      close(fd);
      return pool_error(pool, -1, "repo_update_rpmmd: fdopen failed");
    }
  if (fseek(zfp, 0, SEEK_SET) != 0 || (up.zck = solv_zchunk_open(zfp, 1)) == 0)
    {
      fclose(zfp);
      return pool_error(pool, -1, "repo_update_rpmmd: not a valid zchunk file");
    }
  infos = solv_zchunk_getchunks(up.zck, &up.nchunks, &chksumtype, &chksumlen, &dictchksum);
  if (!infos)
    {
      ret = pool_error(pool, -1, "repo_update_rpmmd: unsupported zchunk file");
      goto out;
    }
  up.chunks = solv_calloc(up.nchunks, sizeof(struct chunk));
  for (i = 0; i < up.nchunks; i++)
    {
      up.chunks[i].chksum = infos[i].chksum;
      up.chunks[i].len = infos[i].uncompressed_len;
    }
  hdr = index_header(language, chksumtype, chksumlen, dictchksum, &hdrlen);

  if (!full)
    {
      old = read_index(repo, hdr, hdrlen, chksumlen, &index, &nold, &nupdates);
      if (!old || !match_chunks(up.chunks, up.nchunks, old, nold, chksumlen))
	{
	  ret = 0;
	  goto out;
	}
      strip_old_data(repo);
    }
  start = repo->start;
  oldcount = repo->nsolvables;

  if ((xfp = solv_cookieopen(&up, "r", update_read, 0, update_close)) == 0)
    {
      ret = pool_error(pool, -1, "repo_update_rpmmd: could not open stream");
      goto out;
    }
  ret = repo_add_rpmmd(repo, xfp, language, flags | REPO_NO_INTERNALIZE);
  fclose(xfp);
  data = repo_last_repodata(repo);
  repodata_internalize(data);
  if (up.error)
    ret = pool_error(pool, -1, "repo_update_rpmmd: corrupt zchunk file");
  if (ret)
    goto out;
  if (up.nparsed != repo->nsolvables - oldcount || up.current != up.nchunks)
    up.bad_layout = 1;		/* we do not understand this file */

  if (!full)
    {
      ret = 0;
      if (up.bad_layout || repo->start != start || repo->end - repo->start != repo->nsolvables)
	goto out;
      queue_init(&order);
      for (i = 0; i < up.nchunks; i++)
	{
	  struct chunk *c = up.chunks + i;
	  Id first = start + c->first + (c->used ? 0 : oldcount);
	  for (j = 0; j < c->count; j++)
	    queue_push(&order, first + j);
	  if (c->used)
	    nreused += c->count;
	}
      i = repo_reorder_solvables(repo, &order);
      queue_free(&order);
      if (i)
	goto out;
      /* repo_add_rpmmd does not set this if there was no new package */
      if (repo->nsolvables)
	repodata_set_void(data, SOLVID_META, REPOSITORY_FILTEREDFILELIST);
    }
  if (!up.bad_layout)
    write_index(data, hdr, hdrlen, full ? 0 : nupdates + 1, up.chunks, up.nchunks, chksumlen);
  repodata_internalize(data);
  if (reusedp)
    *reusedp = nreused;
  ret = 1;

out:
  solv_free(infos);
  solv_free(up.chunks);
  solv_free(old);
  solv_free(index);
  solv_free(hdr);
  solv_zchunk_close(up.zck);
  return ret;
}

int
repo_update_rpmmd(Repo *repo, FILE *fp, const char *language, int flags, int *reusedp)
{
  int ret = 0;

  if (reusedp)
    *reusedp = 0;
  if ((flags & (REPO_EXTEND_SOLVABLES | REPO_REUSE_REPODATA | REPO_LOCALPOOL | REPO_NO_INTERNALIZE)) != 0)
    return pool_error(repo->pool, -1, "repo_update_rpmmd: unsupported flags");
  if (repo->nsolvables)
    ret = do_update(repo, fp, language, flags, 0, reusedp);
  if (ret <= 0)
    ret = do_update(repo, fp, language, flags, 1, reusedp);
  if (ret <= 0)
    {
      repo_empty(repo, 1);
      return -1;
    }
  return 0;
}

#else

int
repo_update_rpmmd(Repo *repo, FILE *fp, const char *language, int flags, int *reusedp)
{
  if (reusedp)
    *reusedp = 0;
  repo_empty(repo, 1);
  return pool_error(repo->pool, -1, "repo_update_rpmmd: no zchunk support compiled in");
}

#endif
