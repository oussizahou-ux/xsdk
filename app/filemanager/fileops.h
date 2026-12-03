/* fileops: copy / move / delete / unzip on top of plain POSIX calls.
 * No xsdk dependency, so it is tested on a PC and runs unchanged on the Xbox 360. */
#ifndef FILEOPS_H
#define FILEOPS_H

#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FO_PATH 512
#define FO_NAME 256

enum {
    FO_OK = 0,
    FO_ERR_IO = -1,
    FO_ERR_CANCEL = -2,
    FO_ERR_INTO_SELF = -3,
    FO_ERR_NOMEM = -4,
    FO_ERR_ZIP = -5,
    FO_ERR_PATH = -6
};

typedef struct {
    int cancel;                 /* set to 1 from another thread to stop */
    uint32_t total_kb;          /* work to do, in KB (0 = unknown) */
    uint32_t done_kb;           /* work finished, in KB */
    uint32_t files_done;
    uint32_t errors;            /* files that failed but the job went on */
    char current[FO_NAME];      /* file being handled (guarded by lock) */
    char detail[128];           /* last error text */
    int needs_password;         /* 1: a protected file and no password; 2: the password was wrong */
    pthread_mutex_t lock;
} FileJob;

typedef struct {
    char name[FO_NAME];
    int is_dir;
    uint64_t size;
} FoEntry;

void fo_job_init(FileJob *j);
void fo_job_destroy(FileJob *j);
void fo_job_current(FileJob *j, char *out, size_t cap);   /* thread-safe copy of j->current */

int fo_join(char *out, size_t cap, const char *dir, const char *name);
const char *fo_basename(const char *path);
int fo_exists(const char *path);
int fo_is_dir(const char *path);
int fo_mkdirs(const char *path);
/* Free name inside dir: "name", then "name (copy)", "name (copy 2)", ... */
int fo_unique_name(char *out, size_t cap, const char *dir, const char *name);

/* Lists dir (dirs first, then names, case-insensitive). Free with fo_list_free. */
int fo_list(const char *dir, FoEntry **out, int *count);
void fo_list_free(FoEntry *e);

uint64_t fo_tree_size(const char *path);                       /* bytes in a file or folder */
int fo_copy_tree(FileJob *j, const char *src, const char *dst);  /* dst must not exist */
int fo_delete_tree(FileJob *j, const char *path);
int fo_move(FileJob *j, const char *src, const char *dst);       /* rename, else copy + delete */
int fo_extract_zip(FileJob *j, const char *zip_path, const char *dest_dir);
int fo_extract_7z(FileJob *j, const char *archive_path, const char *dest_dir);
int fo_extract_7z_pw(FileJob *j, const char *archive_path, const char *dest_dir, const char *password);
/* Extracts a ZIP, with the password for protected files (NULL if none). */
int fo_extract_zip_pw(FileJob *j, const char *zip_path, const char *dest_dir, const char *password);
/* Writes dest_zip with each path in items added under its own name (folders recursively). */
int fo_create_zip(FileJob *j, char (*items)[FO_PATH], int count, const char *dest_zip);

/* Make one path component legal on the console's hard disk (FATX): allowed characters, 42 chars. */
void fo_fatx_component(char *name);
int fo_path_is_fatx(const char *path);                           /* hdd:, mu0:, mu1: ... */

#ifdef __cplusplus
}
#endif
#endif
