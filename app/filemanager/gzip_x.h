/* gzip: gunzips a .gz file (RFC 1952) into a file; the deflate part uses the ZIP reader's decoder. */
#ifndef GZIP_X_H
#define GZIP_X_H
/* returns 0 on success, -1 cannot read, -2 not gzip, -3 cannot write, -4 damaged data */
int gz_to_file(const char *gz_path, const char *out_path);
#endif
