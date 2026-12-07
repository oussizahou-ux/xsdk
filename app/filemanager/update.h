/* update: reads the update manifest, compares versions, and checks a downloaded file's SHA-256 before it is installed. */
#ifndef UPDATE_H
#define UPDATE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char version[32];     /* e.g. 1.4.0 */
    char url[256];        /* where the new .xex is */
    char sha256[65];      /* its SHA-256, lowercase hex */
    unsigned long size;   /* its size in bytes, 0 if the manifest does not say */
} UpdateInfo;

/* Reads a manifest text: one "key=value" per line (version, url, sha256, size). 0 on success, -1 if a field is missing. */
int update_parse(const char *text, UpdateInfo *out);
/* 1 if remote is a newer dotted version than local (1.10.0 is newer than 1.9.2), else 0. */
int update_newer(const char *remote, const char *local);
/* SHA-256 of a file as lowercase hex (65 bytes with the end). 0 on success, -1 if the file cannot be read. */
int update_hash_file(const char *path, char hex[65]);
/* 1 if the file's SHA-256 equals expected_hex (case does not matter), else 0. */
int update_verify(const char *path, const char *expected_hex);

#ifdef __cplusplus
}
#endif
#endif
