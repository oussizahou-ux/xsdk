#ifndef ARC_CODEC_H
#define ARC_CODEC_H

#include "fileops.h"
#include <stdint.h>

int arc_codec_extract_7z(FileJob *j, const char *arc_path, const char *dest_dir);
int arc_codec_extract_rar(FileJob *j, const char *arc_path, const char *dest_dir);

#endif
