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
    uint8_t hdr[32];
    if (arc_read_exact(fd, 0, hdr, 32) != 0) {
        close(fd);
        note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }
    static const uint8_t sig7z[6] = { 0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C };
    if (memcmp(hdr, sig7z, 6) != 0) {
        close(fd);
        note_error(j, "bad 7z signature", arc_path);
        return FO_ERR_ARC;
    }
    uint64_t next_hdr_off = arc_rd64_le(hdr + 12);
    uint64_t next_hdr_size = arc_rd64_le(hdr + 20);
    if (32ull + next_hdr_off + next_hdr_size > (uint64_t)st.st_size) {
        close(fd);
        note_error(j, "truncated 7z header", arc_path);
        return FO_ERR_ARC;
    }
    if (fo_mkdirs(dest_dir) != FO_OK) {
        close(fd);
        note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }
    set_current(j, fo_basename(arc_path));
    close(fd);
    note_error(j, "7z LZMA codec pending", arc_path);
    return FO_ERR_ARC;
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
    int extracted_any = 0;
    int unsupported_comp = 0;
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
                pack_size = (pack_size & 0xFFFFFFFFull) | ((uint64_t)arc_rd32_le(sz64) << 32);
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
                                if (c_rc == FO_OK)
                                    extracted_any = 1;
                            }
                        } else {
                            unsupported_comp++;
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
    if (result == FO_OK && !extracted_any && unsupported_comp > 0) {
        note_error(j, "RAR compressed needs codec", arc_path);
        return FO_ERR_ARC;
    }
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
