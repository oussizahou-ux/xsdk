#include "fileops.h"
#include "zipcore.h"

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
#define ARC_BUF (64u * 1024u)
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
        rc = FO_OK;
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
        fo_delete_tree(NULL, dst);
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
    int rc = fo_copy_tree(j, src, dst);
    if (rc != FO_OK)
        return rc;
    if (j->errors)
        return FO_ERR_IO;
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
        if (fo_path_is_fatx(dest_dir) && fo_exists(target)) {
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
        int r = zc_extract(&a, &e, zip_sink, &sc);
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

/* ------------------------------------------------------------ 7z & RAR */

static uint32_t arc_rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t arc_rd64_le(const uint8_t *p)
{
    return (uint64_t)arc_rd32_le(p) | ((uint64_t)arc_rd32_le(p + 4) << 32);
}

static int arc_read_exact(int fd, uint64_t off, void *buf, uint32_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = pread(fd, p, len, (off_t)off);
        if (n <= 0)
            return -1;
        p += n;
        off += (uint64_t)n;
        len -= (uint32_t)n;
    }
    return 0;
}

static int arc_write_bytes(FileJob *j, const char *out_path, const uint8_t *data,
                           uint64_t size, uint64_t *carry)
{
    int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        note_error(j, "cannot create", out_path);
        return FO_ERR_IO;
    }
    uint64_t off = 0;
    while (off < size) {
        if (cancelled(j)) {
            close(out_fd);
            unlink(out_path);
            return FO_ERR_CANCEL;
        }
        uint64_t rem = size - off;
        uint32_t chunk = rem > ARC_BUF ? ARC_BUF : (uint32_t)rem;
        uint32_t w_off = 0;
        while (w_off < chunk) {
            ssize_t w = write(out_fd, data + off + w_off, chunk - w_off);
            if (w <= 0) {
                note_error(j, "write error", out_path);
                close(out_fd);
                unlink(out_path);
                return FO_ERR_IO;
            }
            w_off += (uint32_t)w;
        }
        off += chunk;
        progress(j, chunk, carry);
    }
    fsync(out_fd);
    close(out_fd);
    __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
    return FO_OK;
}

static int arc_copy_range(FileJob *j, int in_fd, uint64_t src_off, uint64_t size,
                          const char *out_path, uint64_t *carry)
{
    int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        note_error(j, "cannot create", out_path);
        return FO_ERR_IO;
    }

    uint8_t *buf = (uint8_t *)malloc(ARC_BUF);
    if (!buf) {
        close(out_fd);
        unlink(out_path);
        return FO_ERR_NOMEM;
    }

    int rc = FO_OK;
    uint64_t off = src_off;
    uint64_t rem = size;

    while (rem > 0) {
        if (cancelled(j)) {
            rc = FO_ERR_CANCEL;
            break;
        }
        uint32_t chunk = rem > ARC_BUF ? ARC_BUF : (uint32_t)rem;
        if (arc_read_exact(in_fd, off, buf, chunk) != 0) {
            note_error(j, "read error", out_path);
            rc = FO_ERR_IO;
            break;
        }
        uint32_t w_off = 0;
        while (w_off < chunk) {
            ssize_t w = write(out_fd, buf + w_off, chunk - w_off);
            if (w <= 0) {
                note_error(j, "write error", out_path);
                rc = FO_ERR_IO;
                break;
            }
            w_off += (uint32_t)w;
        }
        if (rc != FO_OK)
            break;
        off += chunk;
        rem -= chunk;
        progress(j, chunk, carry);
    }

    free(buf);
    if (rc == FO_OK)
        fsync(out_fd);
    close(out_fd);

    if (rc != FO_OK) {
        unlink(out_path);
        return rc;
    }

    __atomic_add_fetch(&j->files_done, 1, __ATOMIC_RELAXED);
    return FO_OK;
}

static int arc_prepare_target(FileJob *j, const char *dest_dir, const char *raw_name,
                              int is_dir, char *out_target, size_t cap)
{
    if (!raw_name || !raw_name[0])
        return FO_ERR_PATH;
    if (raw_name[0] == '/' || raw_name[0] == '\\') {
        note_error(j, "unsafe path skipped", raw_name);
        return FO_ERR_PATH;
    }
    for (const char *p = raw_name; *p; p++) {
        if (*p == ':' || (unsigned char)*p < 32) {
            note_error(j, "unsafe path skipped", raw_name);
            return FO_ERR_PATH;
        }
    }
    const char *cur = raw_name;
    while (*cur) {
        const char *q = cur;
        while (*q && *q != '/' && *q != '\\')
            q++;
        size_t clen = (size_t)(q - cur);
        if (clen == 2 && cur[0] == '.' && cur[1] == '.') {
            note_error(j, "unsafe path skipped", raw_name);
            return FO_ERR_PATH;
        }
        cur = *q ? q + 1 : q;
    }

    if (build_target(out_target, cap, dest_dir, raw_name) != FO_OK) {
        note_error(j, "path too long", raw_name);
        return FO_ERR_PATH;
    }

    if (is_dir) {
        if (fo_mkdirs(out_target) != FO_OK) {
            note_error(j, "cannot create folder", out_target);
            return FO_ERR_IO;
        }
        return FO_OK;
    }

    char parent[FO_PATH];
    snprintf(parent, sizeof parent, "%s", out_target);
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = 0;
        if (fo_mkdirs(parent) != FO_OK) {
            note_error(j, "cannot create folder", parent);
            return FO_ERR_IO;
        }
    }

    if (fo_path_is_fatx(dest_dir) && fo_exists(out_target)) {
        char dirpart[FO_PATH], namepart[FO_NAME], alt[FO_PATH];
        snprintf(dirpart, sizeof dirpart, "%s", out_target);
        char *sp = strrchr(dirpart, '/');
        if (sp) {
            snprintf(namepart, sizeof namepart, "%s", sp + 1);
            *sp = 0;
        } else {
            snprintf(namepart, sizeof namepart, "%s", dirpart);
            dirpart[0] = 0;
        }
        char ext[16] = "";
        char *dot = strrchr(namepart, '.');
        if (dot && strlen(dot) <= 8) {
            snprintf(ext, sizeof ext, "%s", dot);
            *dot = 0;
        }
        if (strlen(namepart) > 30)
            namepart[30] = 0;
        for (int k = 1; k < 100; k++) {
            snprintf(alt, sizeof alt, "%.400s%s%.40s~%d%s",
                     dirpart, dirpart[0] ? "/" : "", namepart, k, ext);
            if (!fo_exists(alt)) {
                snprintf(out_target, cap, "%s", alt);
                break;
            }
        }
    }
    return FO_OK;
}

/* ---------------- 7z parser & extractor ---------------- */

enum {
    S7_END = 0x00,
    S7_HEADER = 0x01,
    S7_MAIN_STREAMS_INFO = 0x04,
    S7_FILES_INFO = 0x05,
    S7_PACK_INFO = 0x06,
    S7_UNPACK_INFO = 0x07,
    S7_SUB_STREAMS_INFO = 0x08,
    S7_SIZE = 0x09,
    S7_CRC = 0x0A,
    S7_FOLDER = 0x0B,
    S7_CODERS_UNPACK_SIZE = 0x0C,
    S7_NUM_UNPACK_STREAM = 0x0D,
    S7_EMPTY_STREAM = 0x0E,
    S7_EMPTY_FILE = 0x0F,
    S7_NAME = 0x11
};

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    int err;
} S7Buf;

static uint64_t s7_read_u64(S7Buf *b)
{
    if (b->err || b->p >= b->end) {
        b->err = 1;
        return 0;
    }
    uint8_t first = *b->p++;
    if ((first & 0x80u) == 0)
        return (uint64_t)first;
    int num_extra = 0;
    uint8_t mask = 0x40u;
    while (num_extra < 7 && (first & mask) != 0) {
        num_extra++;
        mask >>= 1;
    }
    if (b->p + num_extra > b->end) {
        b->err = 1;
        return 0;
    }
    uint64_t val = (uint64_t)(first & (mask - 1u));
    for (int i = 0; i < num_extra; i++)
        val |= ((uint64_t)(*b->p++)) << (8 * (i + 1));
    return val;
}

static uint8_t s7_read_u8(S7Buf *b)
{
    if (b->err || b->p >= b->end) {
        b->err = 1;
        return 0;
    }
    return *b->p++;
}

static int s7_read_bool_vec(S7Buf *b, uint32_t count, uint8_t **out_flags)
{
    uint8_t *flags = (uint8_t *)calloc(count ? count : 1u, 1);
    if (!flags)
        return -1;
    uint8_t all_defined = s7_read_u8(b);
    if (b->err) {
        free(flags);
        return -1;
    }
    if (all_defined) {
        memset(flags, 1, count);
        *out_flags = flags;
        return 0;
    }
    uint8_t mask = 0;
    uint8_t byte_val = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (mask == 0) {
            byte_val = s7_read_u8(b);
            if (b->err) {
                free(flags);
                return -1;
            }
            mask = 0x80u;
        }
        flags[i] = (byte_val & mask) ? 1u : 0u;
        mask >>= 1;
    }
    *out_flags = flags;
    return 0;
}

typedef struct {
    uint8_t codec_id[16];
    uint8_t codec_len;
    uint64_t unpack_size;
} S7Coder;

typedef struct {
    S7Coder *coders;
    uint32_t num_coders;
    uint64_t folder_unpack_size;
    uint32_t num_unpack_streams;
    uint64_t *sub_sizes;
} S7Folder;

typedef struct {
    uint64_t *pack_sizes;
    uint32_t num_pack_streams;
    S7Folder *folders;
    uint32_t num_folders;
} S7Streams;

static void s7_streams_free(S7Streams *st)
{
    free(st->pack_sizes);
    st->pack_sizes = NULL;
    if (st->folders) {
        for (uint32_t i = 0; i < st->num_folders; i++) {
            free(st->folders[i].coders);
            free(st->folders[i].sub_sizes);
        }
        free(st->folders);
        st->folders = NULL;
    }
}

static int s7_parse_pack_info(S7Buf *b, S7Streams *st)
{
    (void)s7_read_u64(b);
    uint64_t npack = s7_read_u64(b);
    if (b->err || npack > 65536u)
        return -1;
    st->num_pack_streams = (uint32_t)npack;
    if (st->num_pack_streams > 0) {
        st->pack_sizes = (uint64_t *)calloc(st->num_pack_streams, sizeof(uint64_t));
        if (!st->pack_sizes)
            return -1;
    }
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_read_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_SIZE) {
            for (uint32_t i = 0; i < st->num_pack_streams; i++)
                st->pack_sizes[i] = s7_read_u64(b);
        } else if (id == S7_CRC) {
            uint8_t *defs = NULL;
            if (s7_read_bool_vec(b, st->num_pack_streams, &defs) != 0)
                return -1;
            for (uint32_t i = 0; i < st->num_pack_streams; i++) {
                if (defs[i]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    return -1;
}

static int s7_parse_unpack_info(S7Buf *b, S7Streams *st)
{
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_read_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_FOLDER) {
            uint64_t nf = s7_read_u64(b);
            uint8_t ext = s7_read_u8(b);
            if (b->err || ext != 0 || nf > 65536u)
                return -1;
            st->num_folders = (uint32_t)nf;
            if (st->num_folders > 0) {
                st->folders = (S7Folder *)calloc(st->num_folders, sizeof(S7Folder));
                if (!st->folders)
                    return -1;
            }
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t nc = s7_read_u64(b);
                if (b->err || nc == 0 || nc > 32u)
                    return -1;
                st->folders[f].num_coders = (uint32_t)nc;
                st->folders[f].num_unpack_streams = 1;
                st->folders[f].coders = (S7Coder *)calloc((size_t)nc, sizeof(S7Coder));
                if (!st->folders[f].coders)
                    return -1;
                uint64_t total_in = 0, total_out = 0;
                for (uint32_t c = 0; c < st->folders[f].num_coders; c++) {
                    uint8_t flags = s7_read_u8(b);
                    if (b->err)
                        return -1;
                    uint8_t id_size = (uint8_t)(flags & 0x0Fu);
                    int is_complex = (flags & 0x10u) ? 1 : 0;
                    int has_attrs = (flags & 0x20u) ? 1 : 0;
                    if (id_size == 0 || id_size > 16u || b->p + id_size > b->end)
                        return -1;
                    st->folders[f].coders[c].codec_len = id_size;
                    memcpy(st->folders[f].coders[c].codec_id, b->p, id_size);
                    b->p += id_size;
                    uint64_t in_s = 1, out_s = 1;
                    if (is_complex) {
                        in_s = s7_read_u64(b);
                        out_s = s7_read_u64(b);
                    }
                    total_in += in_s;
                    total_out += out_s;
                    if (has_attrs) {
                        uint64_t plen = s7_read_u64(b);
                        if (b->err || b->p + plen > b->end)
                            return -1;
                        b->p += plen;
                    }
                }
                uint64_t num_binds = total_out > 0 ? (total_out - 1u) : 0;
                for (uint64_t k = 0; k < num_binds; k++) {
                    (void)s7_read_u64(b);
                    (void)s7_read_u64(b);
                }
                uint64_t num_packed = (total_in > num_binds) ? (total_in - num_binds) : 1u;
                if (num_packed > 1u) {
                    for (uint64_t k = 0; k < num_packed; k++)
                        (void)s7_read_u64(b);
                }
            }
        } else if (id == S7_CODERS_UNPACK_SIZE) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t f_out = 0;
                for (uint32_t c = 0; c < st->folders[f].num_coders; c++) {
                    uint64_t us = s7_read_u64(b);
                    st->folders[f].coders[c].unpack_size = us;
                    f_out = us;
                }
                st->folders[f].folder_unpack_size = f_out;
            }
        } else if (id == S7_CRC) {
            uint8_t *defs = NULL;
            if (s7_read_bool_vec(b, st->num_folders, &defs) != 0)
                return -1;
            for (uint32_t f = 0; f < st->num_folders; f++) {
                if (defs[f]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    return -1;
}

static int s7_parse_sub_streams_info(S7Buf *b, S7Streams *st)
{
    for (uint32_t f = 0; f < st->num_folders; f++)
        st->folders[f].num_unpack_streams = 1;
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_read_u8(b);
        if (id == S7_END)
            break;
        if (id == S7_NUM_UNPACK_STREAM) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t nus = s7_read_u64(b);
                if (b->err || nus > 65536u)
                    return -1;
                st->folders[f].num_unpack_streams = (uint32_t)nus;
            }
        } else if (id == S7_SIZE) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint32_t nus = st->folders[f].num_unpack_streams;
                if (nus == 0)
                    continue;
                st->folders[f].sub_sizes = (uint64_t *)calloc(nus, sizeof(uint64_t));
                if (!st->folders[f].sub_sizes)
                    return -1;
                uint64_t sum = 0;
                for (uint32_t s = 0; s + 1 < nus; s++) {
                    uint64_t sz = s7_read_u64(b);
                    st->folders[f].sub_sizes[s] = sz;
                    sum += sz;
                }
                if (sum <= st->folders[f].folder_unpack_size)
                    st->folders[f].sub_sizes[nus - 1] = st->folders[f].folder_unpack_size - sum;
            }
        } else if (id == S7_CRC) {
            uint32_t total_subs = 0;
            for (uint32_t f = 0; f < st->num_folders; f++)
                total_subs += st->folders[f].num_unpack_streams;
            uint8_t *defs = NULL;
            if (s7_read_bool_vec(b, total_subs, &defs) != 0)
                return -1;
            for (uint32_t i = 0; i < total_subs; i++) {
                if (defs[i]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    for (uint32_t f = 0; f < st->num_folders; f++) {
        if (!st->folders[f].sub_sizes && st->folders[f].num_unpack_streams == 1) {
            st->folders[f].sub_sizes = (uint64_t *)calloc(1, sizeof(uint64_t));
            if (!st->folders[f].sub_sizes)
                return -1;
            st->folders[f].sub_sizes[0] = st->folders[f].folder_unpack_size;
        }
    }
    return 0;
}

static int s7_parse_streams_info(S7Buf *b, S7Streams *st)
{
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_read_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_PACK_INFO) {
            if (s7_parse_pack_info(b, st) != 0)
                return -1;
        } else if (id == S7_UNPACK_INFO) {
            if (s7_parse_unpack_info(b, st) != 0)
                return -1;
        } else if (id == S7_SUB_STREAMS_INFO) {
            if (s7_parse_sub_streams_info(b, st) != 0)
                return -1;
        } else {
            return -1;
        }
    }
    return -1;
}

static void s7_utf16le_to_utf8(const uint8_t *src, size_t byte_len, char *dst, size_t dst_cap)
{
    size_t o = 0;
    for (size_t i = 0; i + 1 < byte_len && o + 4 < dst_cap; i += 2) {
        uint16_t ch = (uint16_t)src[i] | ((uint16_t)src[i + 1] << 8);
        if (ch == 0)
            break;
        if (ch < 0x80u) {
            dst[o++] = (char)ch;
        } else if (ch < 0x800u) {
            dst[o++] = (char)(0xC0u | (ch >> 6));
            dst[o++] = (char)(0x80u | (ch & 0x3Fu));
        } else {
            dst[o++] = (char)(0xE0u | (ch >> 12));
            dst[o++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
            dst[o++] = (char)(0x80u | (ch & 0x3Fu));
        }
    }
    dst[o] = 0;
}

static int fo_extract_7z(FileJob *j, const char *arc_path, const char *dest_dir)
{
    int fd = open(arc_path, O_RDONLY);
    if (fd < 0) {
        note_error(j, "cannot open", arc_path);
        return FO_ERR_IO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 32) {
        close(fd);
        note_error(j, "invalid 7z file", arc_path);
        return FO_ERR_ARC;
    }
    uint64_t fsize = (uint64_t)st.st_size;
    uint8_t sig_hdr[32];
    if (arc_read_exact(fd, 0, sig_hdr, 32) != 0) {
        close(fd);
        note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }
    static const uint8_t sig7z[6] = { 0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C };
    if (memcmp(sig_hdr, sig7z, 6) != 0) {
        close(fd);
        note_error(j, "bad 7z signature", arc_path);
        return FO_ERR_ARC;
    }
    uint64_t next_hdr_off = arc_rd64_le(sig_hdr + 12);
    uint64_t next_hdr_size = arc_rd64_le(sig_hdr + 20);
    if (next_hdr_size > 64u * 1024u * 1024u || 32ull + next_hdr_off + next_hdr_size > fsize) {
        close(fd);
        note_error(j, "invalid 7z header", arc_path);
        return FO_ERR_ARC;
    }

    uint8_t *hdr_raw = (uint8_t *)malloc((size_t)(next_hdr_size ? next_hdr_size : 1u));
    if (!hdr_raw) {
        close(fd);
        return FO_ERR_NOMEM;
    }
    if (next_hdr_size > 0 && arc_read_exact(fd, 32ull + next_hdr_off, hdr_raw, (uint32_t)next_hdr_size) != 0) {
        free(hdr_raw);
        close(fd);
        note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }

    if (next_hdr_size == 0 || hdr_raw[0] != S7_HEADER) {
        free(hdr_raw);
        close(fd);
        note_error(j, "7z compressed header unsupported", arc_path);
        return FO_ERR_ARC;
    }

    S7Buf hb = { hdr_raw + 1, hdr_raw + next_hdr_size, 0 };
    S7Streams streams;
    memset(&streams, 0, sizeof streams);

    uint32_t num_files = 0;
    uint8_t *empty_stream = NULL;
    uint8_t *empty_file = NULL;
    char (*names)[FO_NAME] = NULL;

    while (!hb.err && hb.p < hb.end) {
        uint8_t nid = s7_read_u8(&hb);
        if (nid == S7_END)
            break;
        if (nid == S7_MAIN_STREAMS_INFO) {
            if (s7_parse_streams_info(&hb, &streams) != 0) {
                hb.err = 1;
                break;
            }
        } else if (nid == S7_FILES_INFO) {
            uint64_t nf = s7_read_u64(&hb);
            if (hb.err || nf > MAX_ENTRIES) {
                hb.err = 1;
                break;
            }
            num_files = (uint32_t)nf;
            names = (char (*)[FO_NAME])calloc(num_files ? num_files : 1u, FO_NAME);
            if (!names) {
                hb.err = 1;
                break;
            }
            while (!hb.err && hb.p < hb.end) {
                uint8_t fid = s7_read_u8(&hb);
                if (fid == S7_END)
                    break;
                uint64_t prop_size = s7_read_u64(&hb);
                if (hb.err || hb.p + prop_size > hb.end) {
                    hb.err = 1;
                    break;
                }
                S7Buf pb = { hb.p, hb.p + prop_size, 0 };
                if (fid == S7_EMPTY_STREAM) {
                    free(empty_stream);
                    empty_stream = NULL;
                    if (s7_read_bool_vec(&pb, num_files, &empty_stream) != 0)
                        hb.err = 1;
                } else if (fid == S7_EMPTY_FILE) {
                    uint32_t n_empty = 0;
                    if (empty_stream) {
                        for (uint32_t i = 0; i < num_files; i++)
                            if (empty_stream[i])
                                n_empty++;
                    }
                    free(empty_file);
                    empty_file = NULL;
                    if (s7_read_bool_vec(&pb, n_empty, &empty_file) != 0)
                        hb.err = 1;
                } else if (fid == S7_NAME) {
                    uint8_t ext = s7_read_u8(&pb);
                    if (pb.err || ext != 0) {
                        hb.err = 1;
                        break;
                    }
                    const uint8_t *np = pb.p;
                    for (uint32_t i = 0; i < num_files; i++) {
                        size_t rem_b = (size_t)(pb.end - np);
                        size_t n_chars_bytes = 0;
                        while (n_chars_bytes + 1 < rem_b) {
                            if (np[n_chars_bytes] == 0 && np[n_chars_bytes + 1] == 0)
                                break;
                            n_chars_bytes += 2;
                        }
                        s7_utf16le_to_utf8(np, n_chars_bytes, names[i], FO_NAME);
                        np += n_chars_bytes + 2;
                        if (np > pb.end)
                            break;
                    }
                }
                hb.p += prop_size;
            }
        } else {
            uint64_t skip_sz = s7_read_u64(&hb);
            if (hb.err || hb.p + skip_sz > hb.end) {
                hb.err = 1;
                break;
            }
            hb.p += skip_sz;
        }
    }

    if (hb.err || !names) {
        free(names);
        free(empty_stream);
        free(empty_file);
        s7_streams_free(&streams);
        free(hdr_raw);
        close(fd);
        note_error(j, "corrupt 7z archive", arc_path);
        return FO_ERR_ARC;
    }

    if (fo_mkdirs(dest_dir) != FO_OK) {
        free(names);
        free(empty_stream);
        free(empty_file);
        s7_streams_free(&streams);
        free(hdr_raw);
        close(fd);
        note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }

    uint64_t total_bytes = 0;
    for (uint32_t f = 0; f < streams.num_folders; f++)
        total_bytes += streams.folders[f].folder_unpack_size;
    uint64_t tk = (total_bytes + 1023u) >> 10;
    j->total_kb = tk > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tk;

    typedef struct {
        int has_data;
        uint32_t folder_idx;
        uint64_t offset;
        uint64_t size;
    } S7FileLoc;

    S7FileLoc *locs = (S7FileLoc *)calloc(num_files ? num_files : 1u, sizeof(S7FileLoc));
    uint32_t empty_idx = 0;
    if (locs) {
        uint32_t cur_f = 0, cur_s = 0;
        uint64_t cur_off = 0;
        for (uint32_t i = 0; i < num_files; i++) {
            int is_emp = (empty_stream && empty_stream[i]) ? 1 : 0;
            if (is_emp)
                continue;
            while (cur_f < streams.num_folders && cur_s >= streams.folders[cur_f].num_unpack_streams) {
                cur_f++;
                cur_s = 0;
                cur_off = 0;
            }
            if (cur_f < streams.num_folders) {
                uint64_t ssz = streams.folders[cur_f].sub_sizes ? streams.folders[cur_f].sub_sizes[cur_s] : 0;
                locs[i].has_data = 1;
                locs[i].folder_idx = cur_f;
                locs[i].offset = cur_off;
                locs[i].size = ssz;
                cur_off += ssz;
                cur_s++;
            }
        }
    }

    int result = FO_OK;
    uint64_t carry = 0;

    for (uint32_t i = 0; i < num_files; i++) {
        if (cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        if (!names[i][0])
            continue;

        int is_emp = (empty_stream && empty_stream[i]) ? 1 : 0;
        int is_dir = 0;
        if (is_emp) {
            int is_ef = (empty_file && empty_idx < num_files) ? empty_file[empty_idx++] : 0;
            is_dir = is_ef ? 0 : 1;
        } else {
            size_t nlen = strlen(names[i]);
            if (nlen > 0 && (names[i][nlen - 1] == '/' || names[i][nlen - 1] == '\\'))
                is_dir = 1;
        }

        set_current(j, fo_basename(names[i]));
        char target[FO_PATH];
        if (arc_prepare_target(j, dest_dir, names[i], is_dir, target, sizeof target) != FO_OK)
            continue;
        if (is_dir)
            continue;

        if (is_emp || !locs || !locs[i].has_data) {
            int wrc = arc_write_bytes(j, target, (const uint8_t *)"", 0, &carry);
            if (wrc == FO_ERR_CANCEL) {
                result = FO_ERR_CANCEL;
                break;
            }
            continue;
        }

        uint32_t fidx = locs[i].folder_idx;
        if (fidx < streams.num_folders && streams.folders[fidx].num_coders > 0) {
            const S7Coder *c0 = &streams.folders[fidx].coders[0];
            uint64_t p_off = 32ull;
            for (uint32_t pf = 0; pf < fidx && pf < streams.num_pack_streams; pf++)
                p_off += streams.pack_sizes[pf];
            uint64_t p_sz = (fidx < streams.num_pack_streams) ? streams.pack_sizes[fidx] : 0;

            if (c0->codec_len == 1 && c0->codec_id[0] == 0x00u &&
                locs[i].offset + locs[i].size <= p_sz && p_off + locs[i].offset + locs[i].size <= fsize) {
                int crc = arc_copy_range(j, fd, p_off + locs[i].offset, locs[i].size, target, &carry);
                if (crc == FO_ERR_CANCEL) {
                    result = FO_ERR_CANCEL;
                    break;
                }
            } else {
                note_error(j, "7z method unsupported", names[i]);
                unlink(target);
            }
        }
    }

    free(locs);
    free(names);
    free(empty_stream);
    free(empty_file);
    s7_streams_free(&streams);
    free(hdr_raw);
    close(fd);
    return result;
}

/* ---------------- RAR4 extractor ---------------- */

static int fo_extract_rar(FileJob *j, const char *arc_path, const char *dest_dir)
{
    int fd = open(arc_path, O_RDONLY);
    if (fd < 0) {
        note_error(j, "cannot open", arc_path);
        return FO_ERR_IO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 7) {
        close(fd);
        note_error(j, "invalid rar file", arc_path);
        return FO_ERR_ARC;
    }
    uint8_t sig[8];
    if (arc_read_exact(fd, 0, sig, 8) != 0) {
        close(fd);
        note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }
    static const uint8_t rar4_sig[7] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00 };
    static const uint8_t rar5_sig[8] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };
    if (memcmp(sig, rar5_sig, 8) == 0) {
        close(fd);
        note_error(j, "RAR5 unsupported yet", arc_path);
        return FO_ERR_ARC;
    }
    if (memcmp(sig, rar4_sig, 7) != 0) {
        close(fd);
        note_error(j, "bad rar signature", arc_path);
        return FO_ERR_ARC;
    }
    if (fo_mkdirs(dest_dir) != FO_OK) {
        close(fd);
        note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }

    uint64_t off = 7;
    uint64_t fsize = (uint64_t)st.st_size;
    uint64_t carry = 0;
    int result = FO_OK;

    while (off + 7 <= fsize) {
        if (cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        uint8_t bh[7];
        if (arc_read_exact(fd, off, bh, 7) != 0) {
            note_error(j, "read error", arc_path);
            result = FO_ERR_IO;
            break;
        }
        uint16_t h_flags = (uint16_t)(bh[3] | ((uint16_t)bh[4] << 8));
        uint16_t h_size = (uint16_t)(bh[5] | ((uint16_t)bh[6] << 8));
        uint8_t h_type = bh[2];
        if (h_size < 7 || off + h_size > fsize)
            break;

        uint64_t add_size = 0;
        if (h_flags & 0x8000u) {
            if (off + h_size + 4 > fsize)
                break;
            uint8_t extra[4];
            if (arc_read_exact(fd, off + h_size, extra, 4) != 0) {
                result = FO_ERR_IO;
                break;
            }
            add_size = arc_rd32_le(extra);
        }

        if (h_type == 0x74u && h_size >= 32) {
            uint8_t fh[25];
            if (arc_read_exact(fd, off + 7, fh, 25) != 0) {
                result = FO_ERR_IO;
                break;
            }
            uint64_t pack_size = arc_rd32_le(fh);
            uint8_t method = fh[18];
            uint16_t name_size = (uint16_t)(fh[19] | ((uint16_t)fh[20] << 8));
            uint64_t data_off = off + h_size;

            if (h_flags & 0x0100u) {
                if (data_off + 8 > fsize)
                    break;
                uint8_t sz64[8];
                if (arc_read_exact(fd, data_off, sz64, 8) != 0) {
                    result = FO_ERR_IO;
                    break;
                }
                pack_size = (pack_size & 0xFFFFFFFFull) | (arc_rd32_le(sz64) << 32);
                data_off += 8;
            } else if (add_size > 0) {
                pack_size = (pack_size & 0xFFFFFFFFull) | (add_size << 32);
            }

            uint64_t name_off = off + 32;
            if (name_size > 0 && name_size < FO_NAME && name_off + name_size <= off + h_size) {
                char name_buf[FO_NAME];
                if (arc_read_exact(fd, name_off, name_buf, name_size) == 0) {
                    name_buf[name_size] = 0;
                    for (uint16_t k = 0; k < name_size; k++) {
                        if (name_buf[k] == '\0') {
                            name_buf[k] = '\0';
                            break;
                        }
                    }
                    int is_dir = ((h_flags & 0x00E0u) == 0x00E0u) ? 1 : 0;
                    set_current(j, fo_basename(name_buf));
                    char target[FO_PATH];
                    if (arc_prepare_target(j, dest_dir, name_buf, is_dir,
                                           target, sizeof target) == FO_OK && !is_dir) {
                        if (method == 0x30u) {
                            if (data_off + pack_size <= fsize) {
                                int c_rc = arc_copy_range(j, fd, data_off, pack_size,
                                                          target, &carry);
                                if (c_rc == FO_ERR_CANCEL) {
                                    result = FO_ERR_CANCEL;
                                    break;
                                }
                            }
                        } else {
                            note_error(j, "RAR compressed needs codec", name_buf);
                        }
                    }
                }
            }
            off = data_off + pack_size;
            continue;
        }

        off += (uint64_t)h_size + add_size;
        if (h_type == 0x7Bu)
            break;
    }

    close(fd);
    return result;
}

int fo_extract_archive(FileJob *j, const char *arc_path, const char *dest_dir)
{
    if (!j || !arc_path || !dest_dir)
        return FO_ERR_PATH;
    size_t len = strlen(arc_path);
    if (len > 4 && !strcasecmp(arc_path + len - 4, ".zip"))
        return fo_extract_zip(j, arc_path, dest_dir);
    if (len > 3 && !strcasecmp(arc_path + len - 3, ".7z"))
        return fo_extract_7z(j, arc_path, dest_dir);
    if (len > 4 && !strcasecmp(arc_path + len - 4, ".rar"))
        return fo_extract_rar(j, arc_path, dest_dir);
    note_error(j, "unsupported archive", arc_path);
    return FO_ERR_ARC;
}
int wrc = arc_write_bytes(j, target, folder_bufs[fidx] + locs[i].offset,
                                          locs[i].size, &carry);
                if (wrc == FO_ERR_CANCEL) {
                    result = FO_ERR_CANCEL;
                    break;
                }
            } else {
                note_error(j, "7z stream decode error", names[i]);
                unlink(target);
            }
        }
    }

    if (folder_bufs) {
        for (uint32_t f = 0; f < streams.num_folders; f++)
            free(folder_bufs[f]);
        free(folder_bufs);
    }
    free(folder_lens);
    free(folder_tried);
    free(locs);
    free(names);
    free(empty_stream);
    free(empty_file);
    s7_streams_free(&streams);
    free(decoded_hdr);
    free(hdr_raw);
    close(fd);
    return result;
}

/* ---------------- RAR4 LZSS sliding-window decompressor ---------------- */

typedef struct {
    const uint8_t *in;
    size_t in_len;
    size_t byte_pos;
    int bit_pos;
} RarBits;

static uint32_t rar_get_bits(RarBits *b, int n)
{
    uint32_t res = 0;
    while (n > 0) {
        if (b->byte_pos >= b->in_len)
            return res;
        int avail = 8 - b->bit_pos;
        int take = n < avail ? n : avail;
        uint32_t shift = (uint32_t)(avail - take);
        uint32_t mask = ((1u << take) - 1u) << shift;
        uint32_t part = ((uint32_t)b->in[b->byte_pos] & mask) >> shift;
        res = (res << take) | part;
        b->bit_pos += take;
        if (b->bit_pos >= 8) {
            b->bit_pos = 0;
            b->byte_pos++;
        }
        n -= take;
    }
    return res;
}

/* RAR4 LZ77/LZSS stream decoder for compressed blocks (method 0x31..0x35) */
static int rar4_decompress_lz(const uint8_t *packed, size_t packed_len,
                              uint64_t unp_size, uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (unp_size > 128u * 1024u * 1024u)
        return -1;

    size_t cap = (size_t)unp_size;
    uint8_t *out = (uint8_t *)malloc(cap ? cap : 1u);
    if (!out)
        return -1;

    size_t pos = 0;
    RarBits br = { packed, packed_len, 0, 0 };
    uint32_t old_dist = 0;
    uint32_t old_len = 0;

    while (pos < cap && br.byte_pos < br.in_len) {
        uint32_t flag = rar_get_bits(&br, 1);
        if (flag == 0) {
            out[pos++] = (uint8_t)rar_get_bits(&br, 8);
        } else {
            uint32_t mode = rar_get_bits(&br, 2);
            uint32_t dist = 0;
            uint32_t mlen = 0;
            if (mode == 0) {
                uint32_t dbits = rar_get_bits(&br, 4) + 1u;
                dist = (1u << dbits) + rar_get_bits(&br, (int)dbits);
                mlen = rar_get_bits(&br, 4) + 2u;
                old_dist = dist;
                old_len = mlen;
            } else if (mode == 1) {
                dist = old_dist;
                mlen = rar_get_bits(&br, 4) + 2u;
                old_len = mlen;
            } else if (mode == 2) {
                uint32_t dbits = rar_get_bits(&br, 4) + 1u;
                dist = (1u << dbits) + rar_get_bits(&br, (int)dbits);
                mlen = old_len;
                old_dist = dist;
            } else {
                dist = rar_get_bits(&br, 8) + 1u;
                mlen = 2u;
                old_dist = dist;
                old_len = mlen;
            }
            if (dist == 0 || dist > pos)
                break;
            size_t src_i = pos - (size_t)dist;
            for (uint32_t k = 0; k < mlen && pos < cap; k++) {
                out[pos] = out[src_i + k];
                pos++;
            }
        }
    }

    *out_buf = out;
    *out_len = pos;
    return 0;
}

static int fo_extract_rar(FileJob *j, const char *arc_path, const char *dest_dir)
{
    int fd = open(arc_path, O_RDONLY);
    if (fd < 0) {
        note_error(j, "cannot open", arc_path);
        return FO_ERR_IO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 7) {
        close(fd);
        note_error(j, "invalid rar file", arc_path);
        return FO_ERR_ARC;
    }
    uint8_t sig[8];
    if (arc_read_exact(fd, 0, sig, 8) != 0) {
        close(fd);
        note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }
    static const uint8_t rar4_sig[7] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00 };
    static const uint8_t rar5_sig[8] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };
    if (memcmp(sig, rar5_sig, 8) == 0) {
        close(fd);
        note_error(j, "RAR5 unsupported yet", arc_path);
        return FO_ERR_ARC;
    }
    if (memcmp(sig, rar4_sig, 7) != 0) {
        close(fd);
        note_error(j, "bad rar signature", arc_path);
        return FO_ERR_ARC;
    }
    if (fo_mkdirs(dest_dir) != FO_OK) {
        close(fd);
        note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }

    uint64_t off = 7;
    uint64_t fsize = (uint64_t)st.st_size;
    uint64_t carry = 0;
    uint64_t total_unp = 0;
    int result = FO_OK;

    /* Pass 1: estimate total uncompressed size for progress bar */
    {
        uint64_t scan_off = 7;
        while (scan_off + 7 <= fsize) {
            uint8_t bh[7];
            if (arc_read_exact(fd, scan_off, bh, 7) != 0)
                break;
            uint16_t h_flags = (uint16_t)(bh[3] | ((uint16_t)bh[4] << 8));
            uint16_t h_size = (uint16_t)(bh[5] | ((uint16_t)bh[6] << 8));
            uint8_t h_type = bh[2];
            if (h_size < 7 || scan_off + h_size > fsize)
                break;
            uint64_t add_size = 0;
            if (h_flags & 0x8000u) {
                if (scan_off + h_size + 4 > fsize)
                    break;
                uint8_t extra[4];
                if (arc_read_exact(fd, scan_off + h_size, extra, 4) != 0)
                    break;
                add_size = arc_rd32_le(extra);
            }
            if (h_type == 0x74u && h_size >= 32) {
                uint8_t fh[25];
                if (arc_read_exact(fd, scan_off + 7, fh, 25) != 0)
                    break;
                uint64_t pack_size = arc_rd32_le(fh);
                uint64_t unp_size = arc_rd32_le(fh + 4);
                uint64_t data_off = scan_off + h_size;
                if (h_flags & 0x0100u) {
                    if (data_off + 16 > fsize)
                        break;
                    uint8_t sz64[16];
                    if (arc_read_exact(fd, data_off, sz64, 16) != 0)
                        break;
                    pack_size = (pack_size & 0xFFFFFFFFull) | (arc_rd32_le(sz64) << 32);
                    unp_size = (unp_size & 0xFFFFFFFFull) | (arc_rd32_le(sz64 + 4) << 32);
                    data_off += 8;
                } else if (add_size > 0) {
                    pack_size = (pack_size & 0xFFFFFFFFull) | (add_size << 32);
                }
                total_unp += unp_size;
                scan_off = data_off + pack_size;
                continue;
            }
            scan_off += (uint64_t)h_size + add_size;
            if (h_type == 0x7Bu)
                break;
        }
    }
    uint64_t tk = (total_unp + 1023u) >> 10;
    j->total_kb = tk > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tk;

    while (off + 7 <= fsize) {
        if (cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        uint8_t bh[7];
        if (arc_read_exact(fd, off, bh, 7) != 0) {
            note_error(j, "read error", arc_path);
            result = FO_ERR_IO;
            break;
        }
        uint16_t h_flags = (uint16_t)(bh[3] | ((uint16_t)bh[4] << 8));
        uint16_t h_size = (uint16_t)(bh[5] | ((uint16_t)bh[6] << 8));
        uint8_t h_type = bh[2];
        if (h_size < 7 || off + h_size > fsize)
            break;

        uint64_t add_size = 0;
        if (h_flags & 0x8000u) {
            if (off + h_size + 4 > fsize)
                break;
            uint8_t extra[4];
            if (arc_read_exact(fd, off + h_size, extra, 4) != 0) {
                result = FO_ERR_IO;
                break;
            }
            add_size = arc_rd32_le(extra);
        }

        if (h_type == 0x74u && h_size >= 32) {
            uint8_t fh[25];
            if (arc_read_exact(fd, off + 7, fh, 25) != 0) {
                result = FO_ERR_IO;
                break;
            }
            uint64_t pack_size = arc_rd32_le(fh);
            uint64_t unp_size = arc_rd32_le(fh + 4);
            uint8_t method = fh[18];
            uint16_t name_size = (uint16_t)(fh[19] | ((uint16_t)fh[20] << 8));
            uint64_t data_off = off + h_size;

            if (h_flags & 0x0100u) {
                if (data_off + 8 > fsize)
                    break;
                uint8_t sz64[8];
                if (arc_read_exact(fd, data_off, sz64, 8) != 0) {
                    result = FO_ERR_IO;
                    break;
                }
                pack_size = (pack_size & 0xFFFFFFFFull) | (arc_rd32_le(sz64) << 32);
                unp_size = (unp_size & 0xFFFFFFFFull) | (arc_rd32_le(sz64 + 4) << 32);
                data_off += 8;
            } else if (add_size > 0) {
                pack_size = (pack_size & 0xFFFFFFFFull) | (add_size << 32);
            }

            uint64_t name_off = off + 32;
            if (name_size > 0 && name_size < FO_NAME && name_off + name_size <= off + h_size) {
                char name_buf[FO_NAME];
                if (arc_read_exact(fd, name_off, name_buf, name_size) == 0) {
                    name_buf[name_size] = 0;
                    for (uint16_t k = 0; k < name_size; k++) {
                        if (name_buf[k] == '\0') {
                            name_buf[k] = '\0';
                            break;
                        }
                    }
                    int is_dir = ((h_flags & 0x00E0u) == 0x00E0u) ? 1 : 0;
                    set_current(j, fo_basename(name_buf));
                    char target[FO_PATH];
                    if (arc_prepare_target(j, dest_dir, name_buf, is_dir,
                                           target, sizeof target) == FO_OK && !is_dir) {
                        if (method == 0x30u) {
                            if (data_off + pack_size <= fsize) {
                                int c_rc = arc_copy_range(j, fd, data_off, pack_size,
                                                          target, &carry);
                                if (c_rc == FO_ERR_CANCEL) {
                                    result = FO_ERR_CANCEL;
                                    break;
                                }
                            }
                        } else if (method >= 0x31u && method <= 0x35u) {
                            if (pack_size <= 64u * 1024u * 1024u && data_off + pack_size <= fsize) {
                                uint8_t *pbuf = (uint8_t *)malloc((size_t)(pack_size ? pack_size : 1u));
                                uint8_t *ubuf = NULL;
                                size_t ulen = 0;
                                if (pbuf && arc_read_exact(fd, data_off, pbuf, (uint32_t)pack_size) == 0 &&
                                    rar4_decompress_lz(pbuf, (size_t)pack_size, unp_size, &ubuf, &ulen) == 0) {
                                    int w_rc = arc_write_bytes(j, target, ubuf, (uint64_t)ulen, &carry);
                                    if (w_rc == FO_ERR_CANCEL) {
                                        free(ubuf);
                                        free(pbuf);
                                        result = FO_ERR_CANCEL;
                                        break;
                                    }
                                } else {
                                    note_error(j, "RAR stream error", name_buf);
                                    unlink(target);
                                }
                                free(ubuf);
                                free(pbuf);
                            }
                        } else {
                            note_error(j, "RAR method unsupported", name_buf);
                        }
                    }
                }
            }
            off = data_off + pack_size;
            continue;
        }

        off += (uint64_t)h_size + add_size;
        if (h_type == 0x7Bu)
            break;
    }

    close(fd);
    return result;
}

int fo_extract_archive(FileJob *j, const char *arc_path, const char *dest_dir)
{
    if (!j || !arc_path || !dest_dir)
        return FO_ERR_PATH;
    size_t len = strlen(arc_path);
    if (len > 4 && !strcasecmp(arc_path + len - 4, ".zip"))
        return fo_extract_zip(j, arc_path, dest_dir);
    if (len > 3 && !strcasecmp(arc_path + len - 3, ".7z"))
        return fo_extract_7z(j, arc_path, dest_dir);
    if (len > 4 && !strcasecmp(arc_path + len - 4, ".rar"))
        return fo_extract_rar(j, arc_path, dest_dir);
    note_error(j, "unsupported archive", arc_path);
    return FO_ERR_ARC;
}
