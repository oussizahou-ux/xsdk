/* iso9660: extracts the files of an ISO 9660 disc image (the common CD/DVD image format) into a folder.
 * Only the plain names are used (no Joliet, no Rock Ridge); the version part (;1) is removed. */
#ifndef ISO9660_H
#define ISO9660_H

/* returns 0 on success, or a negative code: -1 cannot read the image, -2 not an ISO 9660 image,
 * -3 cannot write a file or folder, -4 a damaged or unsafe entry, -5 out of memory */
int iso_extract(const char *iso_path, const char *dest_dir, int (*mkdirs)(const char *path));

#endif
