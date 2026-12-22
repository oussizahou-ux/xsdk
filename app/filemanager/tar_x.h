/* tar: extracts a tar archive (ustar, GNU long names, PAX paths) into a folder. Names are checked: no
 * absolute paths and no ".." parts. Returns 0 on success, -1 cannot read, -3 cannot write, -4 damaged or unsafe. */
#ifndef TAR_X_H
#define TAR_X_H
int tar_extract(const char *tar_path, const char *dest_dir, int (*mkdirs)(const char *path));
#endif
