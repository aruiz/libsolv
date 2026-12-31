/*
 * Copyright (c) 2007, Novell Inc.
 *
 * This program is licensed under the BSD license, read LICENSE.BSD
 * for further information
 */

extern int repo_add_rpmmd(Repo *repo, FILE *fp, const char *language, int flags);

/*
 * Make the repo contain the packages of a zchunk compressed primary.xml.
 * fp must be the raw (i.e. still compressed) file.
 *
 * If the repo is empty, all packages are added. If it contains the result
 * of an earlier call, typically loaded from a solv file, only the packages
 * from new or changed chunks are parsed. All other packages are kept and
 * the ones that are gone are removed. The result is the same as with a
 * complete parse, but all old repository meta data is dropped, so
 * repo_add_repomdxml() must be called afterwards.
 *
 * Every now and then, and after a libsolv update, all packages are parsed
 * even if they could be reused.
 *
 * The packages must be the last ones in the pool. In the error case the
 * repo is empty.
 *
 * If reusedp is not NULL, it is set to the number of kept packages.
 */
extern int repo_update_rpmmd(Repo *repo, FILE *fp, const char *language, int flags, int *reusedp);
