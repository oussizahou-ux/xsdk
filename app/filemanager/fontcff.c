#include "fontcff.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint16_t u16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static int16_t s16(const uint8_t *p) { return (int16_t)u16(p); }
static uint32_t u32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

typedef struct { const uint8_t *p; uint32_t len; } Tab;

struct FontFile {
    const uint8_t *d;
    size_t n;
    Tab cmap, head, hhea, hmtx, maxp, cff, glyf, loca;
    int upem, loca_long, nhmetrics, numglyphs;
    int is_cff;
    const uint8_t *cmap_sub;
    int cmap_fmt;
    const uint8_t *cff_d;
    uint32_t cff_len;
    const uint8_t *cs_index;
    const uint8_t *gsubr_index;
    const uint8_t *lsubr_index;
    double fm[6];
    int cs_count;
};

static uint32_t index_total(const uint8_t *p, uint32_t avail, uint32_t *count)
{
    *count = 0;
    if (avail < 2) return 0;
    const uint32_t c = u16(p);
    *count = c;
    if (c == 0) return 2;
    if (avail < 3) return 0;
    const uint32_t os = p[2];
    if (os < 1 || os > 4) return 0;
    const uint32_t offs_end = 3 + (c + 1) * os;
    if (avail < offs_end) return 0;
    uint32_t last = 0;
    const uint8_t *o = p + 3 + c * os;
    for (uint32_t k = 0; k < os; k++) last = (last << 8) | o[k];
    if (last == 0) return 0;
    const uint32_t total = offs_end - 1 + last;
    return total <= avail ? total : 0;
}

static int index_item(const uint8_t *p, uint32_t avail, uint32_t i, uint32_t *beg, uint32_t *end)
{
    uint32_t count = 0;
    if (index_total(p, avail, &count) == 0 && avail >= 2) return -1;
    if (count == 0 || i >= count) return -1;
    const uint32_t os = p[2];
    const uint8_t *base = p + 3;
    uint32_t a = 0, b = 0;
    for (uint32_t k = 0; k < os; k++) a = (a << 8) | base[i * os + k];
    for (uint32_t k = 0; k < os; k++) b = (b << 8) | base[(i + 1) * os + k];
    const uint32_t data = 3 + (count + 1) * os - 1;
    *beg = data + a;
    *end = data + b;
    return (*end >= *beg && *end <= avail) ? 0 : -1;
}

static double real_value(const uint8_t *p, uint32_t avail, uint32_t *used)
{
    char s[64];
    int k = 0, done = 0;
    uint32_t i = 1;
    while (!done && i < avail) {
        const uint8_t b = p[i++];
        for (int h = 0; h < 2 && !done; h++) {
            const int c = h == 0 ? (b >> 4) : (b & 15);
            if (c == 15) { done = 1; break; }
            if (k < 60) {
                if (c <= 9) s[k++] = (char)('0' + c);
                else if (c == 10) s[k++] = '.';
                else if (c == 11 || c == 12) s[k++] = 'E';
                else if (c == 14) s[k++] = '-';
            }
        }
    }
    s[k] = 0;
    *used = i;
    return atof(s);
}

static int dict_parse(const uint8_t *p, uint32_t len, double *ops, int ops_size, int *have, uint32_t *ids)
{
    double st[48];
    int sn = 0, found = 0;
    uint32_t i = 0;
    while (i < len) {
        const uint8_t b = p[i];
        if (b <= 21) {
            uint32_t op = b;
            i++;
            if (b == 12) { if (i >= len) break; op = 1200 + p[i]; i++; }
            if (found < ops_size) {
                ids[found] = op;
                have[found] = sn;
                for (int k = 0; k < sn && k < 6; k++) ops[found * 6 + k] = st[k];
                found++;
            }
            sn = 0;
        } else if (b == 28) {
            if (i + 3 > len) break;
            if (sn < 48) st[sn++] = s16(p + i + 1);
            i += 3;
        } else if (b == 29) {
            if (i + 5 > len) break;
            if (sn < 48) st[sn++] = (double)(int32_t)u32(p + i + 1);
            i += 5;
        } else if (b == 30) {
            uint32_t used = 0;
            if (sn < 48) st[sn++] = real_value(p + i, len - i, &used);
            i += used ? used : 1;
        } else if (b >= 32 && b <= 246) {
            if (sn < 48) st[sn++] = (double)b - 139;
            i++;
        } else if (b >= 247 && b <= 250) {
            if (i + 2 > len) break;
            if (sn < 48) st[sn++] = (double)(b - 247) * 256 + p[i + 1] + 108;
            i += 2;
        } else if (b >= 251 && b <= 254) {
            if (i + 2 > len) break;
            if (sn < 48) st[sn++] = -(double)(b - 251) * 256 - p[i + 1] - 108;
            i += 2;
        } else {
            i++;
        }
    }
    return found;
}

static int dict_find(int n, const uint32_t *ids, uint32_t op)
{
    for (int i = 0; i < n; i++) if (ids[i] == op) return i;
    return -1;
}

static int tab_find(const uint8_t *d, size_t n, const char *tag, Tab *t)
{
    if (n < 12) return -1;
    const uint16_t num = u16(d + 4);
    for (uint16_t i = 0; i < num; i++) {
        const size_t at = 12 + 16 * (size_t)i;
        if (at + 16 > n) return -1;
        if (memcmp(d + at, tag, 4) == 0) {
            const uint32_t off = u32(d + at + 8), len = u32(d + at + 12);
            if (off > n || len > n - off) return -1;
            t->p = d + off;
            t->len = len;
            return 0;
        }
    }
    return -1;
}

static int cmap_pick(FontFile *f)
{
    const uint8_t *c = f->cmap.p;
    const uint32_t n = f->cmap.len;
    if (!c || n < 4) return -1;
    const uint16_t num = u16(c + 2);
    int best = -1, bestscore = -1;
    for (uint16_t i = 0; i < num; i++) {
        const uint32_t at = 4 + 8 * (uint32_t)i;
        if (at + 8 > n) break;
        const uint16_t pid = u16(c + at), eid = u16(c + at + 2);
        const uint32_t off = u32(c + at + 4);
        if (off >= n) continue;
        int score = 0;
        if (pid == 3 && eid == 10) score = 4;
        else if (pid == 3 && eid == 1) score = 3;
        else if (pid == 0) score = 2;
        if (score > bestscore) { bestscore = score; best = (int)off; }
    }
    if (best < 0) return -1;
    f->cmap_sub = c + best;
    f->cmap_fmt = u16(f->cmap_sub);
    return 0;
}

static int cmap_lookup(const FontFile *f, uint32_t cp)
{
    const uint8_t *s = f->cmap_sub;
    const uint8_t *end = f->cmap.p + f->cmap.len;
    if (f->cmap_fmt == 4) {
        if (s + 14 > end) return 0;
        const uint16_t segx2 = u16(s + 6);
        const uint16_t segs = (uint16_t)(segx2 / 2);
        const uint8_t *endc = s + 14, *startc = endc + segx2 + 2;
        const uint8_t *delta = startc + segx2, *range = delta + segx2;
        for (uint16_t i = 0; i < segs; i++) {
            if (range + 2 * i + 2 > end) break;
            const uint16_t e = u16(endc + 2 * i);
            if (cp > e) continue;
            const uint16_t st = u16(startc + 2 * i);
            if (cp < st) return 0;
            const uint16_t idd = u16(delta + 2 * i), ro = u16(range + 2 * i);
            if (ro == 0) return (int)(uint16_t)(cp + idd);
            const uint8_t *g = range + 2 * i + ro + 2 * (uint32_t)(cp - st);
            if (g + 2 > end) return 0;
            const uint16_t gid = u16(g);
            if (gid == 0) return 0;
            return (int)(uint16_t)(gid + idd);
        }
        return 0;
    }
    if (f->cmap_fmt == 12) {
        if (s + 16 > end) return 0;
        const uint32_t groups = u32(s + 12);
        for (uint32_t i = 0; i < groups; i++) {
            const uint8_t *g = s + 16 + 12 * (size_t)i;
            if (g + 12 > end) break;
            const uint32_t a = u32(g), b = u32(g + 4), gid = u32(g + 8);
            if (cp >= a && cp <= b) return (int)(gid + (cp - a));
        }
        return 0;
    }
    return 0;
}

FontFile *font_open(const uint8_t *data, size_t len)
{
    if (!data || len < 12) return NULL;
    const uint32_t ver = u32(data);
    if (ver != 0x00010000u && ver != 0x4F54544Fu && ver != 0x74727565u) return NULL;
    FontFile *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->d = data;
    f->n = len;
    if (tab_find(data, len, "head", &f->head) != 0 || f->head.len < 54) goto fail;
    f->upem = u16(f->head.p + 18);
    if (f->upem <= 0) goto fail;
    f->loca_long = s16(f->head.p + 50);
    if (tab_find(data, len, "maxp", &f->maxp) != 0 || f->maxp.len < 6) goto fail;
    f->numglyphs = u16(f->maxp.p + 4);
    if (tab_find(data, len, "hhea", &f->hhea) != 0 || f->hhea.len < 36) goto fail;
    f->nhmetrics = u16(f->hhea.p + 34);
    if (tab_find(data, len, "hmtx", &f->hmtx) != 0) goto fail;
    if (tab_find(data, len, "cmap", &f->cmap) != 0) goto fail;
    if (cmap_pick(f) != 0) goto fail;
    if (tab_find(data, len, "CFF ", &f->cff) == 0) {
        f->is_cff = 1;
        f->cff_d = f->cff.p;
        f->cff_len = f->cff.len;
        const uint8_t *c = f->cff_d;
        if (f->cff_len < 4) goto fail;
        const uint32_t hdr = c[2];
        uint32_t cnt = 0;
        uint32_t at = hdr;
        at += index_total(c + at, f->cff_len - at, &cnt);
        uint32_t tcount = 0;
        const uint32_t top_at = at;
        at += index_total(c + at, f->cff_len - at, &tcount);
        at += index_total(c + at, f->cff_len - at, &cnt);
        if (at > f->cff_len) goto fail;
        f->gsubr_index = c + at;
        uint32_t tb = 0, te = 0;
        if (tcount == 0 || index_item(c + top_at, f->cff_len - top_at, 0, &tb, &te) != 0) goto fail;
        double tops[6 * 40];
        int have[40];
        uint32_t ids[40];
        const int nt = dict_parse(c + top_at + tb, te - tb, tops, 40, have, ids);
        const int ci = dict_find(nt, ids, 17);
        if (ci < 0) goto fail;
        const uint32_t cs_off = (uint32_t)tops[ci * 6];
        if (cs_off >= f->cff_len) goto fail;
        f->cs_index = c + cs_off;
        uint32_t cs_count = 0;
        index_total(f->cs_index, f->cff_len - cs_off, &cs_count);
        f->cs_count = (int)cs_count;
        f->fm[0] = 0.001; f->fm[1] = 0; f->fm[2] = 0; f->fm[3] = 0.001; f->fm[4] = 0; f->fm[5] = 0;
        const int fi = dict_find(nt, ids, 1207);
        if (fi >= 0) for (int k = 0; k < 6; k++) f->fm[k] = tops[fi * 6 + k];
        const int pi = dict_find(nt, ids, 18);
        if (pi >= 0) {
            const uint32_t psz = (uint32_t)tops[pi * 6], poff = (uint32_t)tops[pi * 6 + 1];
            if (poff < f->cff_len && psz <= f->cff_len - poff) {
                double pd[6 * 40];
                int ph[40];
                uint32_t pids[40];
                const int np = dict_parse(c + poff, psz, pd, 40, ph, pids);
                const int si = dict_find(np, pids, 19);
                if (si >= 0) {
                    const uint32_t soff = poff + (uint32_t)pd[si * 6];
                    if (soff < f->cff_len) f->lsubr_index = c + soff;
                }
            }
        }
    } else if (tab_find(data, len, "glyf", &f->glyf) == 0 && tab_find(data, len, "loca", &f->loca) == 0) {
        f->is_cff = 0;
    } else {
        goto fail;
    }
    return f;
fail:
    free(f);
    return NULL;
}

void font_close(FontFile *f) { free(f); }

int font_units_per_em(const FontFile *f) { return f ? f->upem : 1000; }

/* ---------- outline: points in font units, y up. kind: 0 start, 1 line end, 2 cubic control, 3 cubic end ---------- */
typedef struct {
    float *pts;
    int *kinds;
    int n, cap;
} Outline;

static int outline_add(Outline *o, float x, float y, int kind)
{
    if (o->n >= o->cap) {
        const int nc = o->cap ? o->cap * 2 : 256;
        float *p = realloc(o->pts, (size_t)nc * 2 * sizeof(float));
        int *k = realloc(o->kinds, (size_t)nc * sizeof(int));
        if (!p || !k) { free(p); free(k); return -1; }
        o->pts = p;
        o->kinds = k;
        o->cap = nc;
    }
    o->pts[2 * o->n] = x;
    o->pts[2 * o->n + 1] = y;
    o->kinds[o->n] = kind;
    o->n++;
    return 0;
}

static void outline_free(Outline *o) { free(o->pts); free(o->kinds); memset(o, 0, sizeof *o); }

/* ---------- Type 2 charstrings (CFF) ---------- */
typedef struct {
    Outline *o;
    double st[48];
    int sp;
    double x, y;
    int nstems;
    int width_done;
    int depth;
    int ended;
    int open;
} CS;

static double sub_bias(uint32_t count) { return count < 1240 ? 107 : (count < 33900 ? 1131 : 32768); }

static void cs_start(CS *c)
{
    if (c->open) return;
    c->open = 1;
    outline_add(c->o, (float)c->x, (float)c->y, 0);
}

static void cs_moveto(CS *c, double dx, double dy)
{
    c->x += dx;
    c->y += dy;
    c->open = 0;
}

static void cs_line(CS *c, double dx, double dy)
{
    cs_start(c);
    c->x += dx;
    c->y += dy;
    outline_add(c->o, (float)c->x, (float)c->y, 1);
}

static void cs_curve(CS *c, double d1x, double d1y, double d2x, double d2y, double d3x, double d3y)
{
    cs_start(c);
    const double x1 = c->x + d1x, y1 = c->y + d1y;
    const double x2 = x1 + d2x, y2 = y1 + d2y;
    const double x3 = x2 + d3x, y3 = y2 + d3y;
    outline_add(c->o, (float)x1, (float)y1, 2);
    outline_add(c->o, (float)x2, (float)y2, 2);
    outline_add(c->o, (float)x3, (float)y3, 3);
    c->x = x3;
    c->y = y3;
}

static void cs_width_check(CS *c, int even_args)
{
    if (c->width_done) return;
    c->width_done = 1;
    if (even_args && (c->sp % 2) == 1) {
        memmove(c->st, c->st + 1, (size_t)(c->sp - 1) * sizeof(double));
        c->sp--;
    }
}

static int cs_run(CS *c, const uint8_t *p, uint32_t len, const uint8_t *gsub, const uint8_t *lsub, uint32_t gcount, uint32_t lcount);

static int cs_subr(CS *c, const uint8_t *idx, uint32_t count, const uint8_t *gsub, const uint8_t *lsub, uint32_t gcount, uint32_t lcount)
{
    if (c->sp < 1 || !idx) { c->sp = 0; return 0; }
    const int32_t sel = (int32_t)c->st[--c->sp] + (int32_t)sub_bias(count);
    uint32_t beg = 0, end = 0;
    if (sel < 0 || (uint32_t)sel >= count) return 0;
    if (index_item(idx, 0xFFFFFFFFu, (uint32_t)sel, &beg, &end) != 0) return 0;
    return cs_run(c, idx + beg, end - beg, gsub, lsub, gcount, lcount);
}

static int cs_run(CS *c, const uint8_t *p, uint32_t len, const uint8_t *gsub, const uint8_t *lsub, uint32_t gcount, uint32_t lcount)
{
    uint32_t i = 0;
    if (++c->depth > 12) { c->depth--; return -1; }
    while (i < len && !c->ended) {
        const uint8_t b = p[i];
        if (b >= 32 || b == 28) {
            double v;
            if (b == 28) { if (i + 3 > len) break; v = s16(p + i + 1); i += 3; }
            else if (b <= 246) { v = (double)b - 139; i++; }
            else if (b <= 250) { if (i + 2 > len) break; v = (double)(b - 247) * 256 + p[i + 1] + 108; i += 2; }
            else if (b <= 254) { if (i + 2 > len) break; v = -(double)(b - 251) * 256 - p[i + 1] - 108; i += 2; }
            else { if (i + 5 > len) break; v = (double)(int32_t)u32(p + i + 1) / 65536.0; i += 5; }
            if (c->sp < 48) c->st[c->sp++] = v;
            continue;
        }
        i++;
        switch (b) {
        case 1: case 3: case 18: case 23:
            cs_width_check(c, 1);
            c->nstems += c->sp / 2;
            c->sp = 0;
            break;
        case 19: case 20:
            cs_width_check(c, 1);
            c->nstems += c->sp / 2;
            c->sp = 0;
            i += (uint32_t)((c->nstems + 7) / 8);
            break;
        case 21:
            cs_width_check(c, 0);
            if (c->sp >= 2) cs_moveto(c, c->st[c->sp - 2], c->st[c->sp - 1]);
            c->sp = 0;
            break;
        case 22:
            cs_width_check(c, 0);
            if (c->sp >= 1) cs_moveto(c, c->st[c->sp - 1], 0);
            c->sp = 0;
            break;
        case 4:
            cs_width_check(c, 0);
            if (c->sp >= 1) cs_moveto(c, 0, c->st[c->sp - 1]);
            c->sp = 0;
            break;
        case 5:
            for (int k = 0; k + 1 < c->sp; k += 2) cs_line(c, c->st[k], c->st[k + 1]);
            c->sp = 0;
            break;
        case 6: case 7: {
            int horiz = b == 6;
            for (int k = 0; k < c->sp; k++) {
                if (horiz) cs_line(c, c->st[k], 0); else cs_line(c, 0, c->st[k]);
                horiz = !horiz;
            }
            c->sp = 0;
            break;
        }
        case 8:
            for (int k = 0; k + 5 < c->sp; k += 6)
                cs_curve(c, c->st[k], c->st[k + 1], c->st[k + 2], c->st[k + 3], c->st[k + 4], c->st[k + 5]);
            c->sp = 0;
            break;
        case 24: {
            int k = 0;
            while (k + 5 < c->sp - 2) { cs_curve(c, c->st[k], c->st[k + 1], c->st[k + 2], c->st[k + 3], c->st[k + 4], c->st[k + 5]); k += 6; }
            if (k + 1 < c->sp) cs_line(c, c->st[k], c->st[k + 1]);
            c->sp = 0;
            break;
        }
        case 25: {
            int k = 0;
            while (k + 1 < c->sp - 6) { cs_line(c, c->st[k], c->st[k + 1]); k += 2; }
            if (k + 5 < c->sp) cs_curve(c, c->st[k], c->st[k + 1], c->st[k + 2], c->st[k + 3], c->st[k + 4], c->st[k + 5]);
            c->sp = 0;
            break;
        }
        case 26: {
            int k = 0;
            double dx1 = 0;
            if (c->sp % 4 == 1) { dx1 = c->st[0]; k = 1; }
            for (; k + 3 < c->sp; k += 4) {
                cs_curve(c, dx1, c->st[k], c->st[k + 1], c->st[k + 2], 0, c->st[k + 3]);
                dx1 = 0;
            }
            c->sp = 0;
            break;
        }
        case 27: {
            int k = 0;
            double dy1 = 0;
            if (c->sp % 4 == 1) { dy1 = c->st[0]; k = 1; }
            for (; k + 3 < c->sp; k += 4) {
                cs_curve(c, c->st[k], dy1, c->st[k + 1], c->st[k + 2], c->st[k + 3], 0);
                dy1 = 0;
            }
            c->sp = 0;
            break;
        }
        case 30: case 31: {
            int horiz = b == 31;
            int k = 0;
            while (k + 3 < c->sp) {
                const int last = (c->sp - k) == 5;
                if (horiz) cs_curve(c, c->st[k], 0, c->st[k + 1], c->st[k + 2], last ? c->st[k + 4] : 0, c->st[k + 3]);
                else cs_curve(c, 0, c->st[k], c->st[k + 1], c->st[k + 2], c->st[k + 3], last ? c->st[k + 4] : 0);
                horiz = !horiz;
                k += last ? 5 : 4;
            }
            c->sp = 0;
            break;
        }
        case 10:
            cs_subr(c, lsub, lcount, gsub, lsub, gcount, lcount);
            break;
        case 29:
            cs_subr(c, gsub, gcount, gsub, lsub, gcount, lcount);
            break;
        case 11:
            c->depth--;
            return 0;
        case 14:
            cs_width_check(c, 0);
            if (c->open) c->open = 0;
            c->ended = 1;
            c->sp = 0;
            break;
        case 12: {
            if (i >= len) { c->ended = 1; break; }
            const uint8_t e = p[i++];
            if (e == 34 && c->sp >= 7) {
                const double *s = c->st;
                cs_curve(c, s[0], 0, s[1], s[2], s[3], 0);
                cs_curve(c, s[4], 0, s[5], -s[2], s[6], 0);
            } else if (e == 35 && c->sp >= 13) {
                const double *s = c->st;
                cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
                cs_curve(c, s[6], s[7], s[8], s[9], s[10], s[11]);
            } else if (e == 36 && c->sp >= 9) {
                const double *s = c->st;
                cs_curve(c, s[0], s[1], s[2], s[3], s[4], 0);
                cs_curve(c, s[5], 0, s[6], s[7], s[8], -(s[1] + s[3] + s[7]));
            } else if (e == 37 && c->sp >= 11) {
                const double *s = c->st;
                const double dx = s[0] + s[2] + s[4] + s[6] + s[8];
                const double dy = s[1] + s[3] + s[5] + s[7] + s[9];
                cs_curve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
                if (fabs(dx) > fabs(dy)) cs_curve(c, s[6], s[7], s[8], s[9], s[10], -dy);
                else cs_curve(c, s[6], s[7], s[8], s[9], -dx, s[10]);
            }
            c->sp = 0;
            break;
        }
        default:
            c->sp = 0;
            break;
        }
    }
    c->depth--;
    return 0;
}

static int glyph_outline_cff(FontFile *f, int gid, Outline *o)
{
    if (gid < 0 || gid >= f->cs_count) return -1;
    uint32_t beg = 0, end = 0;
    const uint32_t avail = (uint32_t)(f->cff_d + f->cff_len - f->cs_index);
    if (index_item(f->cs_index, avail, (uint32_t)gid, &beg, &end) != 0) return -1;
    uint32_t gcount = 0, lcount = 0;
    const uint32_t gavail = (uint32_t)(f->cff_d + f->cff_len - f->gsubr_index);
    index_total(f->gsubr_index, gavail, &gcount);
    if (f->lsubr_index) index_total(f->lsubr_index, (uint32_t)(f->cff_d + f->cff_len - f->lsubr_index), &lcount);
    CS c;
    memset(&c, 0, sizeof c);
    c.o = o;
    cs_run(&c, f->cs_index + beg, end - beg, f->gsubr_index, f->lsubr_index, gcount, lcount);
    return 0;
}

/* ---------- TrueType glyphs (quadratic curves become cubic ones) ---------- */
static int glyph_outline_glyf(FontFile *f, int gid, Outline *o)
{
    if (gid < 0 || gid >= f->numglyphs) return -1;
    uint32_t off0, off1;
    if (f->loca_long) {
        if (f->loca.len < (uint32_t)(gid + 2) * 4) return -1;
        off0 = u32(f->loca.p + gid * 4);
        off1 = u32(f->loca.p + gid * 4 + 4);
    } else {
        if (f->loca.len < (uint32_t)(gid + 2) * 2) return -1;
        off0 = (uint32_t)u16(f->loca.p + gid * 2) * 2;
        off1 = (uint32_t)u16(f->loca.p + gid * 2 + 2) * 2;
    }
    if (off1 <= off0) return 0;
    if (off1 > f->glyf.len) return -1;
    const uint8_t *g = f->glyf.p + off0;
    const int ncont = s16(g);
    if (ncont <= 0) return 0;
    if (ncont > 512) return -1;
    uint32_t end_pts[512];
    for (int k = 0; k < ncont; k++) end_pts[k] = u16(g + 10 + 2 * k);
    const int npts = (int)end_pts[ncont - 1] + 1;
    const uint8_t *q = g + 10 + 2 * ncont;
    const uint16_t ilen = u16(q);
    q += 2 + ilen;
    uint8_t *flags = malloc((size_t)npts);
    int *xs = malloc((size_t)npts * sizeof(int));
    int *ys = malloc((size_t)npts * sizeof(int));
    if (!flags || !xs || !ys) { free(flags); free(xs); free(ys); return -1; }
    int k = 0;
    while (k < npts) {
        const uint8_t fl = *q++;
        flags[k++] = fl;
        if (fl & 8) { uint8_t rep = *q++; while (rep-- && k < npts) flags[k++] = fl; }
    }
    int v = 0;
    for (k = 0; k < npts; k++) {
        const uint8_t fl = flags[k];
        if (fl & 2) { const int d = *q++; v += (fl & 16) ? d : -d; }
        else if (!(fl & 16)) { v += s16(q); q += 2; }
        xs[k] = v;
    }
    v = 0;
    for (k = 0; k < npts; k++) {
        const uint8_t fl = flags[k];
        if (fl & 4) { const int d = *q++; v += (fl & 32) ? d : -d; }
        else if (!(fl & 32)) { v += s16(q); q += 2; }
        ys[k] = v;
    }
    int start = 0;
    for (int ci = 0; ci < ncont; ci++) {
        const int last = (int)end_pts[ci];
        const int cnt = last - start + 1;
        if (cnt < 2) { start = last + 1; continue; }
        int s0 = -1;
        for (int j = 0; j < cnt; j++) if (flags[start + j] & 1) { s0 = j; break; }
        float sx, sy;
        if (s0 < 0) { sx = (xs[start] + xs[last]) * 0.5f; sy = (ys[start] + ys[last]) * 0.5f; s0 = 0; }
        else { sx = (float)xs[start + s0]; sy = (float)ys[start + s0]; }
        outline_add(o, sx, sy, 0);
        float cx = sx, cy = sy, qx = 0, qy = 0;
        int pend = 0;
        for (int step = 1; step <= cnt; step++) {
            const int idx = start + (s0 + step) % cnt;
            const float px = (float)xs[idx], py = (float)ys[idx];
            if (flags[idx] & 1) {
                if (pend) {
                    outline_add(o, cx + 2.0f / 3.0f * (qx - cx), cy + 2.0f / 3.0f * (qy - cy), 2);
                    outline_add(o, px + 2.0f / 3.0f * (qx - px), py + 2.0f / 3.0f * (qy - py), 2);
                    outline_add(o, px, py, 3);
                    pend = 0;
                } else {
                    outline_add(o, px, py, 1);
                }
                cx = px; cy = py;
            } else {
                if (pend) {
                    const float mx = (qx + px) * 0.5f, my = (qy + py) * 0.5f;
                    outline_add(o, cx + 2.0f / 3.0f * (qx - cx), cy + 2.0f / 3.0f * (qy - cy), 2);
                    outline_add(o, mx + 2.0f / 3.0f * (qx - mx), my + 2.0f / 3.0f * (qy - my), 2);
                    outline_add(o, mx, my, 3);
                    cx = mx; cy = my;
                }
                qx = px; qy = py;
                pend = 1;
            }
        }
        if (pend) {
            outline_add(o, cx + 2.0f / 3.0f * (qx - cx), cy + 2.0f / 3.0f * (qy - cy), 2);
            outline_add(o, sx + 2.0f / 3.0f * (qx - sx), sy + 2.0f / 3.0f * (qy - sy), 2);
            outline_add(o, sx, sy, 3);
        }
        start = last + 1;
    }
    free(flags);
    free(xs);
    free(ys);
    return 0;
}

/* ---------- edges and the rasterizer ---------- */
typedef struct { float x0, y0, x1, y1; } Edge;

static int push_edge(Edge **e, int *n, int *cap, float x0, float y0, float x1, float y1)
{
    if (*n + 1 >= *cap) {
        const int nc = *cap * 2;
        Edge *t = realloc(*e, (size_t)nc * sizeof(Edge));
        if (!t) return -1;
        *e = t;
        *cap = nc;
    }
    (*e)[(*n)++] = (Edge){ x0, y0, x1, y1 };
    return 0;
}

static int build_edges(const Outline *o, double sx, double sy, Edge **out, int *nout)
{
    int cap = 256, n = 0;
    Edge *e = malloc((size_t)cap * sizeof(Edge));
    if (!e) return -1;
    float px = 0, py = 0, startx = 0, starty = 0;
    int have = 0;
    for (int i = 0; i < o->n; i++) {
        const float x = (float)(o->pts[2 * i] * sx), y = (float)(o->pts[2 * i + 1] * sy);
        if (o->kinds[i] == 0) {
            if (have && (px != startx || py != starty))
                if (push_edge(&e, &n, &cap, px, py, startx, starty) != 0) { free(e); return -1; }
            px = startx = x;
            py = starty = y;
            have = 1;
        } else if (o->kinds[i] == 1) {
            if (push_edge(&e, &n, &cap, px, py, x, y) != 0) { free(e); return -1; }
            px = x; py = y;
        } else if (o->kinds[i] == 2 && i + 2 < o->n && o->kinds[i + 1] == 2 && o->kinds[i + 2] == 3) {
            const float c1x = x, c1y = y;
            const float c2x = (float)(o->pts[2 * (i + 1)] * sx), c2y = (float)(o->pts[2 * (i + 1) + 1] * sy);
            const float ex = (float)(o->pts[2 * (i + 2)] * sx), ey = (float)(o->pts[2 * (i + 2) + 1] * sy);
            float lx = px, ly = py;
            for (int s = 1; s <= 16; s++) {
                const float t = (float)s / 16.0f, u = 1.0f - t;
                const float bx = u * u * u * px + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * ex;
                const float by = u * u * u * py + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * ey;
                if (push_edge(&e, &n, &cap, lx, ly, bx, by) != 0) { free(e); return -1; }
                lx = bx; ly = by;
            }
            px = ex; py = ey;
            i += 2;
        }
    }
    if (have && (px != startx || py != starty))
        if (push_edge(&e, &n, &cap, px, py, startx, starty) != 0) { free(e); return -1; }
    *out = e;
    *nout = n;
    return 0;
}

#define SUB 4

int font_render(FontFile *f, uint32_t cp, float px, FontGlyph *out)
{
    if (!f || !out) return -1;
    memset(out, 0, sizeof *out);
    const int gid = cmap_lookup(f, cp);
    int adv_units = 0;
    {
        const int gi = gid < f->nhmetrics ? gid : f->nhmetrics - 1;
        if (gi >= 0 && f->hmtx.len >= (uint32_t)(gi + 1) * 4) adv_units = u16(f->hmtx.p + gi * 4);
    }
    /* pixels per font unit: the em size over units per em, with the CFF font matrix folded in */
    double sx = (double)px / f->upem, sy = (double)px / f->upem;
    if (f->is_cff && f->fm[0] != 0) {
        sx = (double)px * f->fm[0] / 0.001 / f->upem;
        sy = (double)px * f->fm[3] / 0.001 / f->upem;
    }
    out->advance = (float)(adv_units * sx);
    if (gid <= 0) return -1;
    Outline o;
    memset(&o, 0, sizeof o);
    const int gr = f->is_cff ? glyph_outline_cff(f, gid, &o) : glyph_outline_glyf(f, gid, &o);
    if (gr != 0) { outline_free(&o); return -1; }
    if (o.n == 0) { outline_free(&o); return 0; }
    Edge *edges = NULL;
    int ne = 0;
    if (build_edges(&o, sx, sy, &edges, &ne) != 0) { outline_free(&o); return -1; }
    outline_free(&o);
    if (ne == 0) { free(edges); return 0; }
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i < ne; i++) {
        const float xs2[2] = { edges[i].x0, edges[i].x1 }, ys2[2] = { edges[i].y0, edges[i].y1 };
        for (int k = 0; k < 2; k++) {
            if (xs2[k] < minx) minx = xs2[k];
            if (xs2[k] > maxx) maxx = xs2[k];
            if (ys2[k] < miny) miny = ys2[k];
            if (ys2[k] > maxy) maxy = ys2[k];
        }
    }
    const int left = (int)floorf(minx) - 1;
    const int bottom = (int)floorf(miny) - 1;
    const int top = (int)ceilf(maxy) + 1;
    const int w = (int)ceilf(maxx) - left + 2;
    const int h = top - bottom + 1;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) { free(edges); return -1; }
    float *acc = calloc((size_t)w * (size_t)h, sizeof(float));
    float *xs = malloc(sizeof(float) * ((size_t)ne + 4));
    int *dirs = malloc(sizeof(int) * ((size_t)ne + 4));
    if (!acc || !xs || !dirs) { free(acc); free(xs); free(dirs); free(edges); return -1; }
    for (int row = 0; row < h; row++) {
        const float yrow = (float)(top - row);
        for (int sub = 0; sub < SUB; sub++) {
            const float sample_y = yrow - ((float)sub + 0.5f) / SUB;
            int nx = 0;
            for (int i = 0; i < ne; i++) {
                const Edge *e = &edges[i];
                const float ylo = e->y0 < e->y1 ? e->y0 : e->y1;
                const float yhi = e->y0 < e->y1 ? e->y1 : e->y0;
                if (sample_y < ylo || sample_y >= yhi || ylo == yhi) continue;
                const float t = (sample_y - e->y0) / (e->y1 - e->y0);
                xs[nx] = e->x0 + t * (e->x1 - e->x0);
                dirs[nx] = e->y1 > e->y0 ? 1 : -1;
                nx++;
            }
            for (int a = 1; a < nx; a++) {
                const float vx = xs[a];
                const int vd = dirs[a];
                int b = a - 1;
                while (b >= 0 && xs[b] > vx) { xs[b + 1] = xs[b]; dirs[b + 1] = dirs[b]; b--; }
                xs[b + 1] = vx;
                dirs[b + 1] = vd;
            }
            int wind = 0;
            for (int a = 0; a + 1 < nx; a++) {
                wind += dirs[a];
                if (wind == 0) continue;
                const float xa = xs[a] - (float)left, xb = xs[a + 1] - (float)left;
                if (xb <= xa) continue;
                int c0 = (int)floorf(xa);
                if (c0 < 0) c0 = 0;
                for (int col = c0; col < w && (float)col < xb; col++) {
                    const float lo = xa > (float)col ? xa : (float)col;
                    const float hi = xb < (float)(col + 1) ? xb : (float)(col + 1);
                    if (hi > lo) acc[(size_t)row * (size_t)w + (size_t)col] += (hi - lo) / SUB;
                }
            }
        }
    }
    uint8_t *alpha = malloc((size_t)w * (size_t)h);
    if (!alpha) { free(acc); free(xs); free(dirs); free(edges); return -1; }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        float v = acc[i] * 255.0f + 0.5f;
        if (v > 255.0f) v = 255.0f;
        if (v < 0.0f) v = 0.0f;
        alpha[i] = (uint8_t)v;
    }
    free(acc);
    free(xs);
    free(dirs);
    free(edges);
    out->alpha = alpha;
    out->w = w;
    out->h = h;
    out->left = left;
    out->top = top;
    return 0;
}

void font_glyph_free(FontGlyph *g)
{
    if (!g) return;
    free(g->alpha);
    memset(g, 0, sizeof *g);
}

