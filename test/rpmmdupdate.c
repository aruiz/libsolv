/*
 * Test repo_update_rpmmd: the result of an update must always be the same
 * as the result of a complete parse.
 *
 * usage: rpmmdupdate <tmpdir> [rounds] [seed]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <zck.h>

#include "pool.h"
#include "repo.h"
#include "repo_solv.h"
#include "repo_write.h"
#include "repo_rpmmd.h"
#include "solv_xfopen.h"

#define MAXPKG 400
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, " (seed %d, round %d)\n", seed, roundno); exit(1); } while (0)

static int seed, roundno;
static char *tmpdir;

/* a repo is a list of package numbers + versions, the xml only depends on them */
struct pkg { int num; int ver; };
struct state { struct pkg p[MAXPKG]; int n; };

enum { MISALIGNED = 1, DICT = 2, OTHERHDR = 4, DECOY = 8, ONECHUNK = 16, EMPTYCHUNK = 32 };

static char *path(const char *n)
{
  size_t l = strlen(tmpdir) + strlen(n) + 2;
  static char *ring[8];
  static int i;
  char *r;
  i = (i + 1) % 8;
  free(ring[i]);
  r = ring[i] = malloc(l);
  snprintf(r, l, "%s/%s", tmpdir, n);
  return r;
}

static void pkgxml(char *o, struct pkg *p, int flags)
{
  int i, h = p->num * 7919 + p->ver * 104729;
  o += sprintf(o, "<package type=\"rpm\">\n<name>pkg%d</name><arch>%s</arch><version epoch=\"%d\" ver=\"%d.%d\" rel=\"1\"/>\n", p->num, p->num % 5 ? "x86_64" : "noarch", p->num % 7 ? 0 : 1, p->ver, p->num % 3);
  o += sprintf(o, "<checksum type=\"sha256\" pkgid=\"YES\">%064x</checksum><summary>Summary %d</summary><description>%s text %d</description><packager>Me</packager><url>http://x/%d</url>\n", h, p->num, (flags & DECOY) && p->num % 4 == 0 ? "<![CDATA[ <package x> ]]>" : "Some", h, p->num % 10);
  o += sprintf(o, "<time file=\"%d\" build=\"%d\"/><size package=\"%d\" installed=\"%d\" archive=\"9\"/><location href=\"%c/pkg%d-%d.rpm\"/>\n<format><rpm:license>GPL</rpm:license><rpm:vendor>V%d</rpm:vendor><rpm:group>G</rpm:group><rpm:buildhost>b%d</rpm:buildhost><rpm:sourcerpm>pkg%d-%d-1.src.rpm</rpm:sourcerpm><rpm:header-range start=\"1\" end=\"%d\"/>\n<rpm:provides>", 1000 + h % 99, 2000 + h % 99, 5000 + h % 999, 9999, 'a' + p->num % 26, p->num, p->ver, p->num % 2, h % 5, p->num / 3, p->ver, h % 9999);
  for (i = 0; i < 1 + h % 3; i++)
    o += sprintf(o, "<rpm:entry name=\"cap%d\" flags=\"EQ\" epoch=\"0\" ver=\"%d\"/>", (h / 3 + i * 17) % 200, p->ver);
  if (p->num % 9 == 0)
    o += sprintf(o, "<rpm:entry name=\"/usr/bin/x%d\"/>", p->num);
  o += sprintf(o, "</rpm:provides><rpm:requires>");
  for (i = 0; i < h % 4; i++)
    o += sprintf(o, "<rpm:entry name=\"cap%d\" flags=\"GE\" epoch=\"0\" ver=\"1\"%s/>", (h / 7 + i * 13) % 200, i == 2 ? " pre=\"1\"" : "");
  /* file dependencies: these lead to added file provides */
  o += sprintf(o, "<rpm:entry name=\"/usr/bin/f%d\"/><rpm:entry name=\"(cap%d if (cap%d or cap3))\"/></rpm:requires>", (p->num + p->ver) % 40, h % 50, h % 60);
  if (p->num % 6 == 0)
    o += sprintf(o, "<rpm:recommends><rpm:entry name=\"cap%d\"/></rpm:recommends><rpm:obsoletes><rpm:entry name=\"old%d\" flags=\"LT\" epoch=\"0\" ver=\"%d\"/></rpm:obsoletes>", h % 200, p->num, p->ver);
  for (i = 0; i < h % 3; i++)
    o += sprintf(o, "<file>/usr/bin/f%d</file>", (h / 5 + i) % 40);
  if (p->num % 8 == 0)
    o += sprintf(o, "<file type=\"dir\">/etc/d%d-%d</file>", p->num, p->ver);
  sprintf(o, "</format>\n</package>\n");
}

static void zwrite(zckCtx *z, const char *s)
{
  if (*s && zck_write(z, s, strlen(s)) != (ssize_t)strlen(s))
    DIE("zck_write: %s", zck_get_error(z));
}

static void writezck(const char *fn, struct state *st, int flags, int dictno)
{
  char buf[8000], hdr[500];
  int i, fd = open(fn, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  zckCtx *z = zck_create();

  if (fd < 0 || !zck_init_write(z, fd) || !zck_set_ioption(z, ZCK_MANUAL_CHUNK, 1))
    DIE("zck init: %s", zck_get_error(z));
  if (flags & DICT)
    {
      static char d[2000];
      for (i = 0; i < 1900; i += 19)
	sprintf(d + i, "<rpm:entry %06d/> ", i * (dictno + 1));
      if (!zck_set_soption(z, ZCK_COMP_DICT, d, 1900))
	DIE("zck dict: %s", zck_get_error(z));
    }
  sprintf(hdr, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n%s<metadata xmlns=\"http://linux.duke.edu/metadata/common\" xmlns:rpm=\"http://linux.duke.edu/metadata/rpm\" packages=\"%d\">\n", flags & OTHERHDR ? "<!-- hello -->\n" : "", st->n);
  zwrite(z, hdr);
  if (!(flags & ONECHUNK) && zck_end_chunk(z) < 0)
    DIE("zck_end_chunk");
  for (i = 0; i < st->n; i++)
    {
      pkgxml(buf, st->p + i, flags);
      if ((flags & MISALIGNED) && i % 5 == 0)
	{
	  char c = buf[100];
	  buf[100] = 0;
	  zwrite(z, buf);
	  if (zck_end_chunk(z) < 0)
	    DIE("zck_end_chunk");
	  buf[100] = c;
	  zwrite(z, buf + 100);
	  continue;
	}
      zwrite(z, buf);
      /* same source package, same chunk */
      if (!(flags & ONECHUNK) && i + 1 < st->n && st->p[i + 1].num / 3 != st->p[i].num / 3)
	{
	  if (zck_end_chunk(z) < 0)
	    DIE("zck_end_chunk");
	  if ((flags & EMPTYCHUNK) && i % 3 == 0)
	    {
	      zwrite(z, "\n");
	      if (zck_end_chunk(z) < 0)
		DIE("zck_end_chunk");
	    }
	}
    }
  zwrite(z, "</metadata>\n");
  if (!zck_close(z))
    DIE("zck_close: %s", zck_get_error(z));
  zck_free(&z);
  close(fd);
}

static int cmpstr(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }

/* describe everything we know about the repo. Order in a package does not matter. */
static char *dump(Repo *repo)
{
  Pool *pool = repo->pool;
  char *res; size_t rl;
  FILE *fp = open_memstream(&res, &rl);
  Id p; Solvable *s; int first = 1;

  for (p = repo->start - 1; p < repo->end; p++)
    {
      char *lines[1000]; int n = 0, i; Dataiterator di;
      Id q = first ? SOLVID_META : p;
      if (first)
	first = 0;
      else
	{
	  s = pool->solvables + p;
	  if (s->repo != repo)
	    DIE("hole in repo");
	  fprintf(fp, "== %s vendor %s\n", pool_solvable2str(pool, s), s->vendor ? pool_id2str(pool, s->vendor) : "-");
	}
      dataiterator_init(&di, pool, repo, q, 0, 0, SEARCH_FILES | SEARCH_COMPLETE_FILELIST);
      while (dataiterator_step(&di))
	{
	  char b[3000]; const char *v;
	  if (di.key->name == REPOSITORY_SOLVABLES || di.key->name == REPOSITORY_ZCHUNKINDEX)
	    continue;
	  if (di.key->type == REPOKEY_TYPE_IDARRAY || di.key->type == REPOKEY_TYPE_ID || di.key->type == REPOKEY_TYPE_CONSTANTID)
	    v = pool_dep2str(pool, di.kv.id);
	  else
	    v = repodata_stringify(pool, di.data, di.key, &di.kv, SEARCH_FILES);
	  snprintf(b, sizeof(b), "%s: %s %llu\n", pool_id2str(pool, di.key->name), v ? v : "", di.key->type == REPOKEY_TYPE_NUM ? SOLV_KV_NUM64(&di.kv) : 0ULL);
	  lines[n++] = strdup(b);
	  if (n == 1000)
	    DIE("too many attributes");
	}
      dataiterator_free(&di);
      qsort(lines, n, sizeof(char *), cmpstr);
      for (i = 0; i < n; i++)
	{
	  fputs(lines[i], fp);
	  free(lines[i]);
	}
    }
  fclose(fp);
  return res;
}

static void addrepomd(Repo *repo, int n)
{
  Repodata *data = repo_add_repodata(repo, 0);
  char b[50];
  sprintf(b, "rev%d", n);
  repodata_set_str(data, SOLVID_META, REPOSITORY_REVISION, b);
  repodata_internalize(data);
}

static void writesolv(Repo *repo, const char *fn)
{
  FILE *fp = fopen(path("tmp.solv"), "w");
  if (!fp || repo_write(repo, fp) || fclose(fp) || rename(path("tmp.solv"), fn))
    DIE("write %s", fn);
}

static Repo *loadsolv(Pool *pool, const char *fn)
{
  Repo *repo = repo_create(pool, "test");
  FILE *fp = fopen(fn, "r");
  if (!fp || repo_add_solv(repo, fp, 0))
    DIE("load %s: %s", fn, pool_errstr(pool));
  fclose(fp);
  return repo;
}

/* what a consumer does after loading: add the file provides and store them */
static char *finish(Pool *pool, Repo *repo, const char *fn)
{
  Queue q, q2; Repodata *data; char *d;
  writesolv(repo, fn);
  pool_free(pool);
  pool = pool_create();
  repo = loadsolv(pool, fn);
  queue_init(&q); queue_init(&q2);
  pool_addfileprovides_queue(pool, &q, &q2);
  if (q.count)
    {
      data = repo_id2repodata(repo, 1);
      repodata_set_idarray(data, SOLVID_META, REPOSITORY_ADDEDFILEPROVIDES, &q);
      repodata_internalize(data);
      writesolv(repo, fn);
    }
  queue_free(&q); queue_free(&q2);
  pool_free(pool);
  pool = pool_create();
  repo = loadsolv(pool, fn);
  d = dump(repo);
  pool_free(pool);
  return d;
}

static void savediff(const char *a, const char *b)
{
  FILE *f = fopen(path("expected"), "w"); fputs(a, f); fclose(f);
  f = fopen(path("got"), "w"); fputs(b, f); fclose(f);
}

static void damage(const char *fn)
{
  FILE *fp = fopen(fn, "r+");
  long l; int c, i;
  fseek(fp, 0, SEEK_END); l = ftell(fp);
  if (random() % 3 == 0)
    {
      fflush(fp);
      if (ftruncate(fileno(fp), random() % l))
	DIE("truncate");
    }
  else
    for (i = 0; i < 1 + random() % 3; i++)
      {
	long o = random() % l;
	fseek(fp, o, SEEK_SET); c = fgetc(fp);
	fseek(fp, o, SEEK_SET); fputc(c ^ (1 << (random() % 8)), fp);
      }
  fclose(fp);
}

/* Damage in the old data that cannot be detected must go away at some point */
static void test_damage(void)
{
  static struct state st;
  char *zck = strdup(path("damage.zck")), *fn = strdup(path("damage.solv"));
  char *expected = 0, *got; int i, reused, wrong = 0;

  for (st.n = 0; st.n < 100; st.n++)
    { st.p[st.n].num = st.n * 3; st.p[st.n].ver = 1; }
  writezck(zck, &st, 0, 0);
  for (i = 0; i < 100; i++)
    {
      Pool *pool = pool_create();
      Repo *repo = i ? loadsolv(pool, fn) : repo_create(pool, "test");
      FILE *fp = fopen(zck, "r");
      if (!fp || repo_update_rpmmd(repo, fp, 0, 0, &reused))
	DIE("update failed: %s", pool_errstr(pool));
      fclose(fp);
      if (i == 1)
	pool->solvables[repo->start + 50].evr = pool_str2id(pool, "6.6.6-6", 1);
      addrepomd(repo, 0);
      got = finish(pool, repo, fn);
      if (!i)
	{ expected = got; continue; }
      if (strcmp(expected, got) == 0)
	{ free(got); break; }
      free(got);
      if (!reused)
	DIE("damage survived a complete parse");
      wrong++;
    }
  if (i == 100 || wrong < 5)
    DIE("damage test: wrong for %d updates", wrong);
  free(expected);
  free(zck);
  free(fn);
}

int main(int argc, char **argv)
{
  struct state st, prev;
  int rounds, i, j, have = 0, reusedrounds = 0, fullrounds = 0, errors = 0, survived = 0, oldflags = 0;

  if (argc < 2)
    return 2;
  tmpdir = argv[1];
  rounds = argc > 2 ? atoi(argv[2]) : 60;
  seed = argc > 3 ? atoi(argv[3]) : 1;
  srandom(seed);
  for (st.n = 0; st.n < 200; st.n++)
    { st.p[st.n].num = st.n * 2; st.p[st.n].ver = 1; }
  prev = st;
  for (roundno = 0; roundno < rounds; roundno++)
    {
      Pool *pool; Repo *repo; FILE *fp; char *expected, *got;
      int flags = 0, ret, reused, bad = 0, nremoved = 0, op = random() % 12;
      char *zck = strdup(path("new.zck"));

      prev = st;
      if (op == 0)
	;			/* same file */
      else if (op == 1)
	st.n = st.n > 20 ? st.n - 10 : 1 + random() % 5;	/* only remove at the end */
      else if (op == 2)
	st.n = random() % 5 ? st.n : 0;	/* maybe an empty repo */
      else if (op == 3)
	for (i = 0; i < st.n; i++)	/* everything changes */
	  st.p[i].ver++;
      else if (op == 4)
	for (i = 0; i < 10 && st.n > 1; i++)		/* new order */
	  { struct pkg t; int a = random() % st.n, b = random() % st.n; t = st.p[a]; st.p[a] = st.p[b]; st.p[b] = t; }
      else
	{
	  for (i = 0; i < 5 && st.n; i++)
	    st.p[random() % st.n].ver++;
	  for (i = 0; i < 4 && st.n > 5 && nremoved < 4; i++, nremoved++)
	    { j = random() % st.n; memmove(st.p + j, st.p + j + 1, (st.n - j - 1) * sizeof(struct pkg)); st.n--; }
	  for (i = 0; i < (op == 5 ? 0 : 6) && st.n < MAXPKG; i++)
	    { j = random() % (st.n + 1); memmove(st.p + j + 1, st.p + j, (st.n - j) * sizeof(struct pkg)); st.p[j].num = 1000 + random() % 5000; st.p[j].ver = 1; st.n++; }
	}
      if (st.n < 5)
	for (i = 0; i < 100 && random() % 3; i++)
	  { st.p[st.n].num = random() % 5000; st.p[st.n++].ver = 1; }
      /* often keep the layout for more than one round */
      if (random() % 2)
	flags = oldflags;
      else if (random() % 5 == 0)
	flags = 1 << (random() % 6);
      oldflags = flags;
      writezck(zck, &st, flags, random() % 2);
      /* complete parse */
      pool = pool_create();
      repo = repo_create(pool, "test");
      fp = solv_xfopen(zck, "r");
      ret = fp ? repo_add_rpmmd(repo, fp, 0, 0) : -1;
      if (fp)
	fclose(fp);
      if (ret)
	DIE("complete parse failed: %s", pool_errstr(pool));
      addrepomd(repo, roundno);
      expected = finish(pool, repo, path("full.solv"));

      /* update. If the file is damaged, it must either be rejected or the
       * damage must be in a chunk that is not used. */
      if (random() % 6 == 0)
	{
	  damage(zck);
	  bad = 1;
	}
      pool = pool_create();
      for (repo = repo_create(pool, "other"), i = random() % 3; i > 0; i--)
	repo_add_solvable(repo);
      j = pool->nsolvables;
      repo = have ? loadsolv(pool, path("upd.solv")) : repo_create(pool, "test");
      if (!(fp = fopen(zck, "r")))
	DIE("fopen");
      ret = repo_update_rpmmd(repo, fp, 0, 0, &reused);
      fclose(fp);
      if (ret)
	{
	  if (!bad)
	    DIE("update failed: %s", pool_errstr(pool));
	  if (repo->nsolvables || pool->nsolvables != j)
	    DIE("repo is not empty after an error");
	  pool_free(pool);
	  free(expected);
	  free(zck);
	  errors++;
	  st = prev;	/* go on with the old data */
	  continue;
	}
      if (bad)
	survived++;
      if (reused)
	reusedrounds++;
      else
	fullrounds++;
      if (repo->nsolvables != st.n)
	DIE("%d packages instead of %d", repo->nsolvables, st.n);
      addrepomd(repo, roundno);
      got = finish(pool, repo, path("upd.solv"));
      if (strcmp(expected, got) != 0)
	{
	  savediff(expected, got);
	  DIE("update differs from complete parse, op %d flags %d reused %d", op, flags, reused);
	}
      have = 1;
      free(expected);
      free(got);
      free(zck);
    }
  test_damage();
  printf("%d updates, %d complete, %d rejected, %d damaged but fine\n", reusedrounds, fullrounds, errors, survived);
  if (rounds >= 50 && (reusedrounds < rounds / 4 || !fullrounds || !errors))
    DIE("not everything was tested");
  return 0;
}
