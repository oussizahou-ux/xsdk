#include "fileops.h"
#include "zipcore.h"
#include "sevenzip.h"
#include "zipwrite.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define COPY_BUF (256u * 1024u)
#define MAX_ENTRIES 8192

/* ------------------------------------------------------------ job */

void fo_job_init(FileJob *j)
{
    memset(j, 0, sizeof *j);
    pthread_mutex_init(&j->lock, NULL);
}

void fo_job_destroy(FileJob *j) { pthread_mutex_destroy(&j->lock); }

static void set_current(FileJob *j, const char *s)
{
    pthread_mutex_lock(&j->lock);
    strncpy(j->current, s, sizeof j->current - 1);
    j->current[sizeof j->current - 1] = 0;
    pthread_mutex_unlock(&j->lock);
}

void fo_job_current(FileJob *j, char *out, size_t cap)
{
    pthread_mutex_lock(&j->lock);
    strncpy(out, j->current, cap - 1);
    out[cap - 1] = 0;
    pthread_mutex_unlock(&j->lock);
}

static void note_error(FileJob *j, const char *what, const char *path)
{
    __atomic_add_fetch(&j->errors, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&j->lock);
    snprintf(j->detail, sizeof j->detail, "%s: %s", what, path);
    pthread_mutex_unlock(&j->lock);
}

static int cancelled(FileJob *j) { return __atomic_load_n(&j->cancel, __ATOMIC_RELAXED); }

static void progress(FileJob *j, uint64_t bytes, uint64_t *carry)
{
    *carry += bytes;
    uint32_t kb = (uint32_t)(*carry >> 10);
    if (kb) {
        *carry &= 1023u;
        __atomic_add_fetch(&j->done_kb, kb, __ATOMIC_RELAXED);
    }
}

/* ------------------------------------------------------------ paths */

int fo_join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    const char *sep = "";
    if (n && dir[n - 1] != '/' && dir[n - 1] != '\\')
        sep = "/";
    int w = snprintf(out, cap, "%s%s%s", dir, sep, name);
    return (w < 0 || (size_t)w >= cap) ? FO_ERR_PATH : FO_OK;
}

const char *fo_basename(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if ((*p == '/' || *p == '\\' || *p == ':') && p[1])
            b = p + 1;
    return b;
}

int fo_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int fo_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int fo_mkdirs(const char *path)
{
    char tmp[FO_PATH];
    if (strlen(path) >= sizeof tmp)
        return FO_ERR_PATH;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if ((*p == '/' || *p == '\\') && p[-1] != ':' && p[-1] != '/' && p[-1] != '\\') {
            char c = *p;
            *p = 0;
            if (!fo_is_dir(tmp) && mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return FO_ERR_IO;
            *p = c;
        }
    }
    if (!fo_is_dir(tmp) && mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return FO_ERR_IO;
    return FO_OK;
}

int fo_unique_name(char *out, size_t cap, const char *dir, const char *name)
{
    char path[FO_PATH];
    for (int i = 1; i < 1000; i++) {
        char cand[FO_NAME];
        if (i == 1)
            snprintf(cand, sizeof cand, "%s", name);
        else if (i == 2)
            snprintf(cand, sizeof cand, "%s (copy)", name);
        else
            snprintf(cand, sizeof cand, "%s (copy %d)", name, i - 1);
        if (fo_join(path, sizeof path, dir, cand) != FO_OK)
            return FO_ERR_PATH;
        if (!fo_exists(path)) {
            if (strlen(cand) >= cap)
                return FO_ERR_PATH;
            strcpy(out, cand);
            return FO_OK;
        }
    }
    return FO_ERR_PATH;
}

/* ------------------------------------------------------------ listing */

static int entry_cmp(const void *a, const void *b)
{
    const FoEntry *x = (const FoEntry *)a, *y = (const FoEntry *)b;
    if (x->is_dir != y->is_dir)
        return y->is_dir - x->is_dir;
    return strcasecmp(x->name, y->name);
}

int fo_list(const char *dir, FoEntry **out, int *count)
{
    *out = NULL;
    *count = 0;
    DIR *d = opendir(dir);
    if (!d)
        return FO_ERR_IO;
    int cap = 64, n = 0;
    FoEntry *list = (FoEntry *)malloc(sizeof(FoEntry) * (size_t)cap);
    if (!list) {
        closedir(d);
        return FO_ERR_NOMEM;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < MAX_ENTRIES) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (strlen(de->d_name) >= FO_NAME)
            continue;
        if (n == cap) {
            cap *= 2;
            FoEntry *bigger = (FoEntry *)realloc(list, sizeof(FoEntry) * (size_t)cap);
            if (!bigger) {
                free(list);
                closedir(d);
                return FO_ERR_NOMEM;
            }
            list = bigger;
        }
        FoEntry *e = &list[n];
        memset(e, 0, sizeof *e);
        strcpy(e->name, de->d_name);
        char path[FO_PATH];
        struct stat st;
        if (fo_join(path, sizeof path, dir, de->d_name) == FO_OK && stat(path, &st) == 0) {
            e->is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
            e->size = e->is_dir ? 0 : (uint64_t)st.st_size;
        }
        n++;
    }
    closedir(d);
    qsort(list, (size_t)n, sizeof *list, entry_cmp);
    *out = list;
    *count = n;
    return FO_OK;
}

void fo_list_free(FoEntry *e) { free(e); }

/* ------------------------------------------------------------ sizes */

uint64_t fo_tree_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return (uint64_t)st.st_size;
    FoEntry *list;
    int n;
    if (fo_list(path, &list, &n) != FO_OK)
        return 0;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        char child[FO_PATH];
        if (fo_join(child, sizeof child, path, list[i].name) == FO_OK)
            total += list[i].is_dir ? fo_tree_size(child) : list[i].size;
    }
    fo_list_free(list);
    return total;
}

/* ------------------------------------------------------------ copy */

static int copy_file(FileJob *j, const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    if (in < 0) {
        note_error(j, "cannot read", src);
        return FO_ERR_IO;
    }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        note_error(j, "cannot create", dst);
        close(in);
        return FO_ERR_IO;
    }
    uint8_t *buf = (uint8_t *)malloc(COPY_BUF);
    if (!buf) {
        close(in);
        close(out);
        unlink(dst);
        return FO_ERR_NOMEM;
    }
    int rc = FO_OK;
    uint64_t carry = 0;
    for (;;) {
        if (cancelled(j)) {
            rc = FO_ERR_CANCEL;
            break;
        }
        ssize_t n = read(in, buf, COPY_BUF);
        if (n < 0) {
            note_error(j, "read error", src);
            rc = FO_ERR_IO;
            break;
        }
        if (n == 0)
            break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) {
                note_error(j, "write error (disk full?)", dst);
                rc = FO_ERR_IO;
                break;
            }
            off += w;
        }
        if (rc != FO_OK)
            break;
        progress(j, (uint64_t)n, &carry);
    }
    free(buf);
    close(in);
    if (rc == FO_OK && fsync(out) != 0)
        rc = FO_OK;                     /* some FAT drivers refuse fsync; the data is written */
    close(out);
    if (rc != FO_OK)
        unlink(dst);
    else
        __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
    return rc;
}

static int is_inside(const char *dir, const char *path)
{
    size_t n = strlen(dir);
    if (strncasecmp(path, dir, n) != 0)
        return 0;
    return path[n] == '/' || path[n] == '\\' || path[n] == 0;
}

static int copy_tree_inner(FileJob *j, const char *src, const char *dst)
{
    if (cancelled(j))
        return FO_ERR_CANCEL;
    struct stat st;
    if (stat(src, &st) != 0) {
        note_error(j, "missing", src);
        return FO_ERR_IO;
    }
    set_current(j, fo_basename(src));
    if (!S_ISDIR(st.st_mode))
        return copy_file(j, src, dst);

    if (mkdir(dst, 0755) != 0 && errno != EEXIST) {
        note_error(j, "cannot create folder", dst);
        return FO_ERR_IO;
    }
    FoEntry *list;
    int n;
    int rc = fo_list(src, &list, &n);
    if (rc != FO_OK) {
        note_error(j, "cannot list", src);
        return rc;
    }
    for (int i = 0; i < n && rc == FO_OK; i++) {
        char s[FO_PATH], d[FO_PATH];
        if (fo_join(s, sizeof s, src, list[i].name) != FO_OK || fo_join(d, sizeof d, dst, list[i].name) != FO_OK) {
            note_error(j, "path too long", list[i].name);
            continue;
        }
        int r = copy_tree_inner(j, s, d);
        if (r == FO_ERR_CANCEL || r == FO_ERR_NOMEM)
            rc = r;
    }
    fo_list_free(list);
    return rc;
}

int fo_copy_tree(FileJob *j, const char *src, const char *dst)
{
    if (fo_is_dir(src) && is_inside(src, dst))
        return FO_ERR_INTO_SELF;
    if (fo_exists(dst))
        return FO_ERR_IO;
    int rc = copy_tree_inner(j, src, dst);
    if (rc == FO_ERR_CANCEL)
        fo_delete_tree(NULL, dst);      /* leave nothing half-copied */
    return rc;
}

/* ------------------------------------------------------------ delete / move */

int fo_delete_tree(FileJob *j, const char *path)
{
    if (j && cancelled(j))
        return FO_ERR_CANCEL;
    int rc = FO_OK;
    if (fo_is_dir(path)) {
        FoEntry *list;
        int n;
        if (fo_list(path, &list, &n) == FO_OK) {
            for (int i = 0; i < n && rc == FO_OK; i++) {
                char child[FO_PATH];
                if (fo_join(child, sizeof child, path, list[i].name) == FO_OK) {
                    int r = fo_delete_tree(j, child);
                    if (r == FO_ERR_CANCEL)
                        rc = r;
                }
            }
            fo_list_free(list);
        }
        if (rc != FO_OK)
            return rc;
    }
    if (j)
        set_current(j, fo_basename(path));
    if (remove(path) != 0) {
        if (j)
            note_error(j, "cannot delete", path);
        return FO_ERR_IO;
    }
    if (j)
        __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
    return FO_OK;
}

int fo_move(FileJob *j, const char *src, const char *dst)
{
    if (fo_is_dir(src) && is_inside(src, dst))
        return FO_ERR_INTO_SELF;
    if (fo_exists(dst))
        return FO_ERR_IO;
    if (rename(src, dst) == 0) {
        __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
        return FO_OK;
    }
    /* another drive (or a driver that cannot rename folders): copy, then delete the source */
    int rc = fo_copy_tree(j, src, dst);
    if (rc != FO_OK)
        return rc;
    if (j->errors) {                     /* something failed to copy: keep the source */
        return FO_ERR_IO;
    }
    return fo_delete_tree(j, src);
}

/* ------------------------------------------------------------ FATX names */

int fo_path_is_fatx(const char *path)
{
    return strncasecmp(path, "hdd:", 4) == 0 || strncasecmp(path, "mu", 2) == 0 || strncasecmp(path, "\\Device\\Harddisk", 15) == 0;
}

void fo_fatx_component(char *name)
{
    static const char ok_punct[] = "!#$%&'()-.@[]^_`{}~ +,;=";
    for (char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) && c < 128) && !strchr(ok_punct, c))
            *p = '_';
    }
    size_t n = strlen(name);
    if (n > 42) {
        const char *dot = strrchr(name, '.');
        size_t ext = (dot && strlen(dot) <= 8) ? strlen(dot) : 0;
        size_t keep = 42 - ext;
        memmove(name + keep, name + n - ext, ext + 1);
        if (!ext)
            name[42] = 0;
    }
}

/* ------------------------------------------------------------ unzip */

typedef struct {
    int fd;
    FileJob *job;
    uint64_t carry;
} SinkCtx;

static int zip_read(void *ctx, uint64_t off, void *buf, uint32_t len)
{
    int fd = *(int *)ctx;
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        ssize_t n = pread(fd, p, len, (off_t)off);
        if (n <= 0)
            return -1;
        p += n;
        off += (uint64_t)n;
        len -= (uint32_t)n;
    }
    return 0;
}

static int zip_sink(void *ctx, const uint8_t *data, uint32_t len)
{
    SinkCtx *s = (SinkCtx *)ctx;
    if (cancelled(s->job))
        return -1;
    uint32_t off = 0;
    while (off < len) {
        ssize_t w = write(s->fd, data + off, len - off);
        if (w <= 0)
            return -1;
        off += (uint32_t)w;
    }
    progress(s->job, len, &s->carry);
    return 0;
}

/* Build dest/name with every component made legal when dest is on the hard disk. */
static int build_target(char *out, size_t cap, const char *dest, const char *entry_name)
{
    int fatx = fo_path_is_fatx(dest);
    char norm[512];
    if (strlen(entry_name) >= sizeof norm)
        return FO_ERR_PATH;
    strcpy(norm, entry_name);
    for (char *p = norm; *p; p++)
        if (*p == '\\')
            *p = '/';
    char path[FO_PATH];
    if (strlen(dest) >= sizeof path)
        return FO_ERR_PATH;
    strcpy(path, dest);
    char *tok = norm;
    while (*tok) {
        char *slash = strchr(tok, '/');
        char comp[FO_NAME];
        size_t len = slash ? (size_t)(slash - tok) : strlen(tok);
        if (len >= sizeof comp)
            return FO_ERR_PATH;
        memcpy(comp, tok, len);
        comp[len] = 0;
        if (len) {
            if (fatx)
                fo_fatx_component(comp);
            char next[FO_PATH];
            if (fo_join(next, sizeof next, path, comp) != FO_OK)
                return FO_ERR_PATH;
            strcpy(path, next);
        }
        if (!slash)
            break;
        tok = slash + 1;
    }
    if (strlen(path) >= cap)
        return FO_ERR_PATH;
    strcpy(out, path);
    return FO_OK;
}

int fo_extract_zip(FileJob *j, const char *zip_path, const char *dest_dir)
{
    return fo_extract_zip_pw(j, zip_path, dest_dir, NULL);
}

int fo_extract_zip_pw(FileJob *j, const char *zip_path, const char *dest_dir, const char *password)
{
    int fd = open(zip_path, O_RDONLY);
    if (fd < 0) {
        note_error(j, "cannot open", zip_path);
        return FO_ERR_IO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return FO_ERR_IO;
    }
    zc_source src = { zip_read, &fd, (uint64_t)st.st_size };
    zc_archive a;
    int rc = zc_open(&a, &src);
    if (rc != ZC_OK) {
        pthread_mutex_lock(&j->lock);
        snprintf(j->detail, sizeof j->detail, "%s", zc_strerror(rc));
        pthread_mutex_unlock(&j->lock);
        close(fd);
        return FO_ERR_ZIP;
    }
    if (fo_mkdirs(dest_dir) != FO_OK) {
        note_error(j, "cannot create folder", dest_dir);
        close(fd);
        return FO_ERR_IO;
    }

    zc_entry e;
    uint64_t total = 0;
    int n;
    while ((n = zc_next(&a, &e)) > 0)
        total += e.uncomp_size;
    uint64_t tk = (total + 1023) >> 10;
    j->total_kb = tk > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tk;
    zc_rewind(&a);

    int result = FO_OK;
    while ((n = zc_next(&a, &e)) > 0) {
        if (cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        set_current(j, fo_basename(e.name));
        if (!zc_safe_path(e.name)) {
            note_error(j, "unsafe path skipped", e.name);
            continue;
        }
        char target[FO_PATH];
        if (build_target(target, sizeof target, dest_dir, e.name) != FO_OK) {
            note_error(j, "path too long", e.name);
            continue;
        }
        if (e.is_dir) {
            fo_mkdirs(target);
            continue;
        }
        char parent[FO_PATH];
        strcpy(parent, target);
        char *cut = strrchr(parent, '/');
        if (cut) {
            *cut = 0;
            if (fo_mkdirs(parent) != FO_OK) {
                note_error(j, "cannot create folder", parent);
                continue;
            }
        }
        if (fo_path_is_fatx(dest_dir) && fo_exists(target)) {   /* two names squeezed into one: keep both */
            char dirpart[FO_PATH], namepart[FO_NAME], alt[FO_PATH];
            strcpy(dirpart, target);
            char *slash = strrchr(dirpart, '/');
            if (slash) {
                strcpy(namepart, slash + 1);
                *slash = 0;
            } else {
                strcpy(namepart, dirpart);
                dirpart[0] = 0;
            }
            char ext[16] = "";
            char *dot = strrchr(namepart, '.');
            if (dot && strlen(dot) <= 8) {
                strcpy(ext, dot);
                *dot = 0;
            }
            if (strlen(namepart) > 30)
                namepart[30] = 0;
            for (int k = 1; k < 100; k++) {
                snprintf(alt, sizeof alt, "%.400s%s%.40s~%d%s", dirpart, dirpart[0] ? "/" : "", namepart, k, ext);
                if (!fo_exists(alt)) {
                    strcpy(target, alt);
                    break;
                }
            }
        }
        SinkCtx sc = { open(target, O_WRONLY | O_CREAT | O_TRUNC, 0644), j, 0 };
        if (sc.fd < 0) {
            note_error(j, "cannot create", target);
            continue;
        }
        int r = zc_extract_pw(&a, &e, zip_sink, &sc, password);
        if (r == ZC_ERR_PASSWORD)
            j->needs_password = 1;
        else if (r == ZC_ERR_BADPASS)
            j->needs_password = 2;
        close(sc.fd);
        if (r == ZC_OK) {
            __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
        } else {
            unlink(target);
            if (cancelled(j)) {
                result = FO_ERR_CANCEL;
                break;
            }
            pthread_mutex_lock(&j->lock);
            snprintf(j->detail, sizeof j->detail, "%.60s: %s", fo_basename(e.name), zc_strerror(r));
            pthread_mutex_unlock(&j->lock);
            __atomic_add_fetch(&j->errors, 1, __ATOMIC_RELAXED);
        }
    }
    if (n < 0 && result == FO_OK) {
        note_error(j, "bad archive", zip_path);
        result = FO_ERR_ZIP;
    }
    close(fd);
    return result;
}

/* ------------------------------------------------------------ 7z */

typedef struct {
    FileJob *job;
    int fd;
    int wrong_hint;             /* a password was given: a data error means it was wrong */
    char dest[FO_PATH];
    int out;
    SzFile cur_info;
    char target[FO_PATH];
    uint64_t carry;
} SzCtx;

static int sz_begin(void *ctx, const SzFile *f)
{
    SzCtx *x = (SzCtx *)ctx;
    x->out = -1;
    set_current(x->job, fo_basename(f->name));
    if (!zc_safe_path(f->name)) {
        note_error(x->job, "unsafe path skipped", f->name);
        return 1;
    }
    if (build_target(x->target, sizeof x->target, x->dest, f->name) != FO_OK) {
        note_error(x->job, "path too long", f->name);
        return 1;
    }
    if (f->is_dir) {
        fo_mkdirs(x->target);
        return 1;
    }
    char parent[FO_PATH];
    strcpy(parent, x->target);
    char *cut = strrchr(parent, '/');
    if (cut) {
        *cut = 0;
        fo_mkdirs(parent);
    }
    x->out = open(x->target, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (x->out < 0) {
        note_error(x->job, "cannot create", x->target);
        return 1;
    }
    return 0;
}

static int sz_write(void *ctx, const uint8_t *data, uint32_t len)
{
    SzCtx *x = (SzCtx *)ctx;
    if (cancelled(x->job))
        return -1;
    uint32_t off = 0;
    while (off < len) {
        ssize_t w = write(x->out, data + off, len - off);
        if (w <= 0)
            return -1;
        off += (uint32_t)w;
    }
    progress(x->job, len, &x->carry);
    return 0;
}

static int sz_end(void *ctx, const SzFile *f, int status)
{
    SzCtx *x = (SzCtx *)ctx;
    if (x->out >= 0) {
        close(x->out);
        x->out = -1;
        if (status != SZ_OK)
            unlink(x->target);
    }
    if (status == SZ_OK) {
        __atomic_add_fetch(&x->job->files_done, 1, __ATOMIC_RELAXED);
    } else if (status == SZ_ERR_ENCRYPTED) {
        x->job->needs_password = 1;
    } else if (x->wrong_hint && (status == SZ_ERR_DATA || status == SZ_ERR_CRC)) {
        x->job->needs_password = 2;
    }
    if (status != SZ_OK && status != SZ_ERR_CANCEL) {
        pthread_mutex_lock(&x->job->lock);
        snprintf(x->job->detail, sizeof x->job->detail, "%.60s: %s", fo_basename(f->name), sz_strerror(status));
        pthread_mutex_unlock(&x->job->lock);
        __atomic_add_fetch(&x->job->errors, 1, __ATOMIC_RELAXED);
    }
    return 0;
}

int fo_extract_7z(FileJob *j, const char *archive_path, const char *dest_dir)
{
    return fo_extract_7z_pw(j, archive_path, dest_dir, NULL);
}

int fo_extract_7z_pw(FileJob *j, const char *archive_path, const char *dest_dir, const char *password)
{
    int fd = open(archive_path, O_RDONLY);
    if (fd < 0) {
        note_error(j, "cannot open", archive_path);
        return FO_ERR_IO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return FO_ERR_IO;
    }
    zc_source src = { zip_read, &fd, (uint64_t)st.st_size };
    SzArchive a;
    int rc = sz_open_pw(&a, &src, password && password[0] ? password : NULL);
    if (rc != SZ_OK) {
        if (rc == SZ_ERR_ENCRYPTED)
            j->needs_password = 1;
        else if (rc == SZ_ERR_DATA || rc == SZ_ERR_CRC)
            j->needs_password = password ? 2 : 0;
        pthread_mutex_lock(&j->lock);
        snprintf(j->detail, sizeof j->detail, "%s", sz_strerror(rc));
        pthread_mutex_unlock(&j->lock);
        close(fd);
        return FO_ERR_ZIP;
    }
    if (fo_mkdirs(dest_dir) != FO_OK) {
        note_error(j, "cannot create folder", dest_dir);
        sz_close(&a);
        close(fd);
        return FO_ERR_IO;
    }
    j->total_kb = (uint32_t)((a.total_size + 1023) >> 10);
    SzCtx x;
    memset(&x, 0, sizeof x);
    x.job = j;
    x.wrong_hint = password && password[0];
    x.fd = fd;
    x.out = -1;
    snprintf(x.dest, sizeof x.dest, "%s", dest_dir);
    SzSink sink = { sz_begin, sz_write, sz_end };
    int r = sz_extract(&a, &sink, &x, &j->cancel);
    sz_close(&a);
    close(fd);
    if (r == SZ_ERR_CANCEL)
        return FO_ERR_CANCEL;
    return r == SZ_OK ? FO_OK : FO_ERR_ZIP;
}

/* ------------------------------------------------------------ create ZIP */

typedef struct {
    FileJob *job;
    ZipWriter *zw;
    FILE *file;
} ZipOut;

static int zout_write(void *ctx, const uint8_t *d, uint32_t n)
{
    ZipOut *o = (ZipOut *)ctx;
    if (cancelled(o->job)) return -1;
    return fwrite(d, 1, n, o->file) == n ? 0 : -1;
}

static int zip_add_tree(ZipOut *o, const char *path, const char *arc_name)
{
    if (cancelled(o->job))
        return FO_ERR_CANCEL;
    set_current(o->job, fo_basename(path));
    if (fo_is_dir(path)) {
        char dname[FO_PATH];
        snprintf(dname, sizeof dname, "%s/", arc_name);
        zw_add_dir(o->zw, arc_name);
        FoEntry *list;
        int n;
        if (fo_list(path, &list, &n) != FO_OK)
            return FO_ERR_IO;
        int rc = FO_OK;
        for (int i = 0; i < n && rc == FO_OK; i++) {
            char child[FO_PATH], carc[FO_PATH];
            if (fo_join(child, sizeof child, path, list[i].name) != FO_OK ||
                fo_join(carc, sizeof carc, arc_name, list[i].name) != FO_OK)
                continue;
            rc = zip_add_tree(o, child, carc);
        }
        fo_list_free(list);
        return rc;
    }
    FILE *in = fopen(path, "rb");
    if (!in) {
        note_error(o->job, "cannot read", path);
        return FO_OK;                       /* skip it, keep going */
    }
    zw_add_file_start(o->zw, arc_name);
    uint8_t *buf = (uint8_t *)malloc(COPY_BUF);
    if (!buf) { fclose(in); return FO_ERR_NOMEM; }
    size_t k;
    uint64_t carry = 0;
    while ((k = fread(buf, 1, COPY_BUF, in)) > 0) {
        if (cancelled(o->job)) break;
        zw_add_data(o->zw, buf, (uint32_t)k);
        progress(o->job, k, &carry);
    }
    free(buf);
    fclose(in);
    zw_add_file_end(o->zw);
    __atomic_add_fetch(&o->job->files_done, 1, __ATOMIC_RELAXED);
    return cancelled(o->job) ? FO_ERR_CANCEL : FO_OK;
}

int fo_create_zip(FileJob *j, char (*items)[FO_PATH], int count, const char *dest_zip)
{
    if (fo_exists(dest_zip))
        return FO_ERR_IO;
    FILE *out = fopen(dest_zip, "wb");
    if (!out) {
        note_error(j, "cannot create", dest_zip);
        return FO_ERR_IO;
    }
    ZipWriter zw;
    ZipOut o = { j, &zw, out };
    zw_begin(&zw, zout_write, &o);
    int rc = FO_OK;
    for (int i = 0; i < count && rc == FO_OK; i++) {
        const char *base = fo_basename(items[i]);
        rc = zip_add_tree(&o, items[i], base);
        if (rc == FO_ERR_CANCEL)
            break;
    }
    zw_finish(&zw);
    zw_free(&zw);
    fclose(out);
    if (rc != FO_OK)
        unlink(dest_zip);
    return rc;
}
