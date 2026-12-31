/*
 * Copyright (c) 2018, SUSE LLC.
 *
 * This program is licensed under the BSD license, read LICENSE.BSD
 * for further information
 */

struct solv_zchunk;

extern struct solv_zchunk *solv_zchunk_open(FILE *fp, unsigned int streamid);
extern ssize_t solv_zchunk_read(struct solv_zchunk *zck, char *buf, size_t len);

/* chunk level access, only for files with a single data stream */
struct solv_zchunk_info {
  const unsigned char *chksum;		/* checksum of the compressed data */
  unsigned int uncompressed_len;
};
extern struct solv_zchunk_info *solv_zchunk_getchunks(struct solv_zchunk *zck, int *nchunks, unsigned int *chksumtypep, unsigned int *chksumlenp, const unsigned char **dictchksump);
extern unsigned char *solv_zchunk_nextchunk(struct solv_zchunk *zck, int skip, unsigned int *lenp);
extern int solv_zchunk_close(struct solv_zchunk *zck);

