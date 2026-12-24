/* bizgen.c -- businesses.bin from the player's own game files (SPEC-9 14): what voice/build_businesses.py found, in C, and the
 * outlines of the places Emma can name.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Tenno6
 * levels_concat.rpf holds PSIN files uncompressed: "PSIN", big-endian size, then a table of {u32 struct hash, u32 bytes, 8 x 0xAA} and the
 * blocks themselves, each on a 16 byte border. A pointer is u64 offset << 20 | block number (from 1).
 *   entity (224 B): +16 id, +24 -> shape, +32 count and +40 -> pointers to its components
 *   "named places" file: a place component holds the hash of the name; district files: the id itself is the hash of the name
 *   a place of the map: an entity with a region component that holds its id (or none and the hash of its label) and a polygon, or several
 *   a business's map icon: an entity with a point shape and an icon component of the business kind
 * script_concat.rpf: one PSIN per shop, with its id among the properties and its points as vec3.
 * Every offset, count and pointer is checked against the file it came from. */
#include "bizgen.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "bizfiles.h"
#include "business.h"
#include "phrases.h"

#define ENTITY    0xb55501c9u
#define ENTITY_SZ 224u
#define PLACE     0x02c8f8f2u
#define PLACE_SZ  128u
#define POLY      0xfc24fa58u
#define COMPOUND  0xc0fe39fdu
#define POINT     0x02913244u
#define SHAPE_MIN 24u                       /* the smallest shape: a compound */
#define ICON      0x58240735u
#define REGION    0xb9a10bafu
#define REGION_SZ 40u
#define ICON_KIND 0x4ba17616u
#define SHOP_ID   0x01166164u
#define SHOP_PTS  0xaeb623d8u
#define MAX_FILE  (4u << 20)                /* a PSIN in levels_concat; today 1.4 MB */
#define MAX_SCR   (32u << 20)               /* script_concat.rpf; today 7.9 MB */
#define MAX_BLK   256
#define MAX_COMP  64u
#define CHUNK     (256u << 10)
#define SAME_M    60.0                      /* one name twice within this: one business */
#define OWN_M     (60 * BIZ_FT)             /* an icon belongs to a business at most this far away */
#define N_FILES   ((int)(sizeof BIZ_FILES / sizeof BIZ_FILES[0]))
#define N_SHOPS   ((int)(sizeof BIZ_SHOPS / sizeof BIZ_SHOPS[0]))

typedef struct { uint32_t hash, at, n; } blk_t;
typedef struct { const uint8_t *b; uint32_t len; blk_t blk[MAX_BLK]; int nblk; unsigned work; } pso_t;
typedef struct { uint32_t hash; double x, y, z; uint32_t kind; } biz_t;
typedef struct { double x, y, z; uint32_t owner; } icon_t;
typedef struct { uint32_t hash, outline, n; } part_t;
typedef struct { double k; int icon, biz; } pair_t;
typedef struct {
    int (*stop)(void);
    mapgen_t *info;
    size_t held;
    uint8_t *buf;
    size_t cap;
    pso_t p;
    biz_t biz[BIZ_MAX];
    icon_t icon[BIZ_MAX];
    part_t part[BIZ_PARTS];
    int32_t vert[BIZ_VERTS][2];
    int nbiz, nicon, npart, nvert;
    uint32_t noutline;
} bg_t;

static uint16_t g16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t g32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t g64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static double gf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }

static int fail(bg_t *g, int kind, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int fail(bg_t *g, int kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->info->why, sizeof g->info->why, fmt, ap);
    va_end(ap);
    return kind;
}
static int rd(bg_t *g, int fd, long long at, void *buf, size_t n)
{
    size_t k = 0;
    while (k < n) {
        ssize_t r;
        if (g->stop && g->stop()) return fail(g, MG_STOP, "stop requested");
        r = pread(fd, (uint8_t *)buf + k, n - k < CHUNK ? n - k : CHUNK, (off_t)(at + (long long)k));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return fail(g, MG_IO, "read at %#llx: %s", at + (long long)k, strerror(errno));
        if (r == 0) return fail(g, MG_IO, "the file ends at %#llx", at + (long long)k);
        k += (size_t)r;
        g->info->bytes_read += (size_t)r;
    }
    return MG_OK;
}
static int room(bg_t *g, size_t n)
{
    if (n <= g->cap) return MG_OK;
    free(g->buf);
    g->held -= g->cap;
    g->cap = 0;
    if (!(g->buf = malloc(n))) return fail(g, MG_FORMAT, "no memory for %zu bytes", n);
    g->cap = n;
    if ((g->held += n) > g->info->peak) g->info->peak = g->held;
    return MG_OK;
}

/* ---------------------------------------------------------------- PSIN */
static int pso_open(pso_t *p, const uint8_t *b, uint32_t len)   /* 0 ok */
{
    static const uint8_t aa[8] = { 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA };
    uint32_t q = 8, i;
    p->b = b;
    p->len = len;
    p->nblk = 0;
    p->work = 0;
    for (; q + 16 <= len && !memcmp(b + q + 8, aa, 8); q += 16) {
        if (p->nblk == MAX_BLK) return -1;
        p->blk[p->nblk].hash = g32(b + q);
        p->blk[p->nblk++].n = g32(b + q + 4);
    }
    q = (q + 15) / 16 * 16;
    for (i = 0; i < (uint32_t)p->nblk; i++) {
        if (q > len || p->blk[i].n > len - q) return -1;
        p->blk[i].at = q;
        q = (q + p->blk[i].n + 15) / 16 * 16;
    }
    return p->nblk ? 0 : -1;
}
/* the pointer at offset q -> offset in the file (0 = none) with at least `need` bytes in its block; *hash = the block's struct */
static uint32_t ptr(const pso_t *p, uint32_t q, uint32_t need, uint32_t *hash)
{
    uint64_t v, off;
    uint32_t k;
    if (q > p->len || p->len - q < 8) return 0;
    v = g64(p->b + q);
    k = (uint32_t)(v & 0xFFF);
    off = v >> 20;
    if (k < 1 || k > (uint32_t)p->nblk || off > p->blk[k - 1].n || need > p->blk[k - 1].n - off || !need) return 0;
    if (hash) *hash = p->blk[k - 1].hash;
    return p->blk[k - 1].at + (uint32_t)off;
}

/* middle of a volume: point and box as stored, polygon = its centroid, compound = mean of its parts. 0 = none */
static int center(pso_t *p, uint32_t at, uint32_t hash, int depth, double c[3])
{
    const uint8_t *b = p->b;
    uint32_t r, h, i, n;
    if (at > p->len || p->len - at < 44 || ++p->work > 1000000u) return 0;
    if (hash == POLY || hash == COMPOUND) {
        n = g16(b + at + 16);
        if (!n || depth > 3 || !(r = ptr(p, at + 8, n * (hash == POLY ? 16u : 8u), NULL))) return 0;
        if (hash == COMPOUND) {
            double s[3] = { 0, 0, 0 }, k = 0, d[3];
            for (i = 0; i < n; i++) {
                uint32_t t = ptr(p, r + 8 * i, SHAPE_MIN, &h);
                if (!t || !center(p, t, h, depth + 1, d)) continue;
                s[0] += d[0]; s[1] += d[1]; s[2] += d[2];
                k += 1;
            }
            if (k == 0) return 0;
            for (i = 0; i < 3; i++) c[i] = s[i] / k;
        } else {
            double a = 0, cx = 0, cy = 0, sx = 0, sy = 0;
            for (i = 0; i < n; i++) {
                const uint8_t *u = b + r + 16 * (i ? i - 1 : n - 1), *v = b + r + 16 * i;
                double x0 = gf(u), y0 = gf(u + 4), x1 = gf(v), y1 = gf(v + 4), w = x0 * y1 - x1 * y0;
                a += w;
                cx += (x0 + x1) * w;
                cy += (y0 + y1) * w;
                sx += x1;
                sy += y1;
            }
            p->work += n;
            if (fabs(a) < 1) { c[0] = sx / n; c[1] = sy / n; }
            else { c[0] = cx / (3 * a); c[1] = cy / (3 * a); }
            c[2] = gf(b + at + 40);
        }
    } else for (i = 0; i < 3; i++) c[i] = gf(b + at + 16 + 4 * i);
    for (i = 0; i < 3; i++) if (!isfinite(c[i]) || fabs(c[i]) > 16384) return 0;
    return 1;
}

/* ---------------------------------------------------------------- collecting */
static int add(bg_t *g, uint32_t hash, const double c[3], uint32_t kind)
{
    biz_t *b;
    int i;
    if (!biz_find(hash)) return MG_OK;
    for (i = 0; i < g->nbiz; i++) {
        double dx = g->biz[i].x - c[0], dy = g->biz[i].y - c[1];
        b = &g->biz[i];
        if (b->hash == hash && dx * dx + dy * dy < SAME_M * SAME_M) return MG_OK;
    }
    if (g->nbiz == BIZ_MAX) return fail(g, MG_FORMAT, "too many businesses");
    b = &g->biz[g->nbiz++];
    b->hash = hash;
    b->x = c[0]; b->y = c[1]; b->z = c[2];
    b->kind = kind;
    return MG_OK;
}

/* the polygons of a place, in whole tenths of a metre */
static int outline(bg_t *g, uint32_t at, uint32_t hash, uint32_t name, int depth)
{
    pso_t *p = &g->p;
    uint32_t n, r, i, h, k;
    int e = MG_OK;
    if ((hash != POLY && hash != COMPOUND) || depth > 3 || ++p->work > 1000000u) return MG_OK;
    n = g16(p->b + at + 16);
    if (!n || !(r = ptr(p, at + 8, n * (hash == POLY ? 16u : 8u), NULL))) return MG_OK;
    if (hash == COMPOUND) {
        for (i = 0; i < n && !e; i++) if ((k = ptr(p, r + 8 * i, SHAPE_MIN, &h))) e = outline(g, k, h, name, depth + 1);
        return e;
    }
    if (n < 3) return MG_OK;
    if (g->npart == BIZ_PARTS || n > (uint32_t)(BIZ_VERTS - g->nvert)) return fail(g, MG_FORMAT, "too many outlines");
    for (i = 0; i < 2 * n; i++) {
        double v = gf(p->b + r + 16 * (i / 2) + 4 * (i % 2));
        if (!isfinite(v) || fabs(v) > 16384) return fail(g, MG_FORMAT, "bad outline of %08x", name);
        g->vert[g->nvert + (int)(i / 2)][i % 2] = (int32_t)rint(v * BIZ_UNIT);
    }
    g->nvert += (int)n;
    g->part[g->npart].hash = name;
    g->part[g->npart].outline = g->noutline;
    g->part[g->npart++].n = n;
    return MG_OK;
}

static int entity(bg_t *g, uint32_t e, int main_file)
{
    pso_t *p = &g->p;
    const uint8_t *b = p->b;
    uint32_t h, sh = ptr(p, e + 24, SHAPE_MIN, &h), comps, n, i, k, t;
    double c[3];
    int r = MG_OK;
    if (!sh || !center(p, sh, h, 0, c)) return MG_OK;
    n = g32(b + e + 32);
    comps = n && n <= MAX_COMP ? ptr(p, e + 40, 8 * n, NULL) : 0;
    if (!main_file && c[0] * c[0] + c[1] * c[1] >= 25) r = add(g, g32(b + e + 16), c, 0);
    for (i = 0; comps && !r && i < n; i++) {
        uint32_t ch, q = ptr(p, comps + 8 * i, 24, &ch), s;
        if (!q) continue;
        if (h == POINT && ch == ICON && g32(b + q + 8) == ICON_KIND) {
            if (g->nicon == BIZ_MAX) return fail(g, MG_FORMAT, "too many icons");
            g->icon[g->nicon].x = c[0]; g->icon[g->nicon].y = c[1]; g->icon[g->nicon].z = c[2];
            g->icon[g->nicon++].owner = BIZ_NO_OWNER;
        }
        if (ch == REGION && ptr(p, comps + 8 * i, REGION_SZ, NULL)) {
            uint32_t name = g32(b + q + 12) ? g32(b + q + 12) : g32(b + q + 8);
            int was = g->npart;
            if (biz_place_find(name) >= 0 && (r = outline(g, sh, h, name, 0))) return r;
            g->noutline += g->npart > was;
        }
        if (!main_file || !(s = ptr(p, q + 16, 272, NULL))) continue;
        for (k = 0; k < 2 && !r; k++, s += 272) {               /* two groups of 16 control bytes and 16 {key, pointer} */
            if (s > p->len || p->len - s < 272) break;
            for (t = 0; t < 16 && !r; t++) {
                uint32_t ph, pl = b[s + t] < 0x80 ? ptr(p, s + 24 + 16 * t, PLACE_SZ, &ph) : 0;
                if (pl && ph == PLACE) r = add(g, g32(b + pl + 124), c, 0);
            }
        }
    }
    return r;
}

static int district(bg_t *g, int fd, long long at)
{
    uint8_t h[8];
    uint32_t len, i, k, ents = 0;
    int e = rd(g, fd, at, h, 8), main_file = 0;
    if (e) return e;
    len = be32(h + 4);
    if (memcmp(h, "PSIN", 4) || len < 32 || len > MAX_FILE) return fail(g, MG_FORMAT, "no PSIN file at %#llx", at);
    if ((e = room(g, len)) || (e = rd(g, fd, at, g->buf, len))) return e;
    if (pso_open(&g->p, g->buf, len)) return fail(g, MG_FORMAT, "file at %#llx: bad block table", at);
    for (i = 0; i < (uint32_t)g->p.nblk; i++) main_file |= g->p.blk[i].hash == PLACE && g->p.blk[i].n > 100 * PLACE_SZ;
    for (i = 0; i < (uint32_t)g->p.nblk; i++) {
        if (g->p.blk[i].hash != ENTITY) continue;
        ents++;
        for (k = 0; k + ENTITY_SZ <= g->p.blk[i].n; k += ENTITY_SZ) if ((e = entity(g, g->p.blk[i].at + k, main_file))) return e;
    }
    return ents ? MG_OK : fail(g, MG_FORMAT, "file at %#llx: no entities", at);
}

/* the shops whose name stands nowhere else: found by the id in their record, at its first point */
static int shops(bg_t *g, int fd)
{
    struct stat st;
    size_t len, s, i;
    int e, k, j, found = 0;
    if (fstat(fd, &st)) return fail(g, MG_IO, "script_concat.rpf: %s", strerror(errno));
    if (st.st_size < 64 || st.st_size > (off_t)MAX_SCR) return fail(g, MG_FORMAT, "script_concat.rpf: %lld bytes", (long long)st.st_size);
    len = (size_t)st.st_size;
    if ((e = room(g, len)) || (e = rd(g, fd, 0, g->buf, len))) return e;
    for (s = 0; s + 64 < len; s++) {
        const uint8_t *b = g->buf + s;
        uint32_t n, id = 0;
        if (b[0] != 'P' || memcmp(b, "PSIN", 4)) continue;
        n = be32(b + 4);
        if (n <= 0x40 || n > len - s) continue;
        for (i = 1; 4 * (i + 3) <= n; i++)
            if (g32(b + 4 * (i - 1)) == SHOP_ID && g32(b + 4 * (i + 2)) == 0x101) { id = g32(b + 4 * i); break; }
        for (k = 0; k < N_SHOPS && BIZ_SHOPS[k].id != id; k++) { }
        if (!id || k == N_SHOPS || pso_open(&g->p, b, n)) continue;
        for (j = 0; j < g->p.nblk && g->p.blk[j].hash != SHOP_PTS; j++) { }
        for (i = 0; j < g->p.nblk && 12 * (i + 1) <= g->p.blk[j].n; i++) {
            const uint8_t *v = b + g->p.blk[j].at + 12 * i;
            double c[3] = { gf(v), gf(v + 4), gf(v + 8) };
            if (!(fabs(c[0]) > 20 && fabs(c[1]) > 20 && fabs(c[0]) < 16384 && fabs(c[1]) < 16384 && fabs(c[2]) < 16384)) continue;
            if ((e = add(g, BIZ_SHOPS[k].name, c, 1))) return e;
            found++;
            break;
        }
    }
    return found == N_SHOPS ? MG_OK : fail(g, MG_FORMAT, "script_concat.rpf: %d of %d shops", found, N_SHOPS);
}

/* ---------------------------------------------------------------- which icon is whose */
static int by_k(const void *a, const void *b)
{
    const pair_t *p = a, *q = b;
    return p->k != q->k ? (p->k < q->k ? -1 : 1) : p->icon != q->icon ? p->icon - q->icon : p->biz - q->biz;
}
/* one icon each, the nearest pair first; equally near: a name of the map before a shop record's */
static int owners(bg_t *g)
{
    static uint8_t has[BIZ_MAX];
    pair_t *v = NULL;
    int i, j, k, n = 0, cap = 0;
    double dx, dy, dz, d;
    for (k = 0; k < 2; k++) {
        if (k && !(v = malloc((size_t)(cap ? cap : 1) * sizeof *v))) return fail(g, MG_FORMAT, "no memory for %d pairs", cap);
        for (i = 0; i < g->nicon; i++) for (j = 0; j < g->nbiz; j++) {
            dx = g->icon[i].x - g->biz[j].x;
            dy = g->icon[i].y - g->biz[j].y;
            dz = g->icon[i].z - g->biz[j].z;                    /* height too: a roof bar is not the shop below it */
            d = sqrt(dx * dx + dy * dy + dz * dz);
            if (d > OWN_M) continue;
            if (!k) { cap++; continue; }
            v[n].k = d + (g->biz[j].kind ? BIZ_TIE : 0);
            v[n].icon = i;
            v[n++].biz = j;
        }
    }
    if ((g->held += (size_t)cap * sizeof *v) > g->info->peak) g->info->peak = g->held;
    qsort(v, (size_t)n, sizeof *v, by_k);
    memset(has, 0, sizeof has);
    for (i = 0; i < n; i++) {
        if (g->icon[v[i].icon].owner != BIZ_NO_OWNER || has[v[i].biz]) continue;
        g->icon[v[i].icon].owner = (uint32_t)v[i].biz;
        has[v[i].biz] = 1;
        g->info->names++;
    }
    g->held -= (size_t)cap * sizeof *v;
    free(v);
    return MG_OK;
}

static uint8_t *p32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint8_t *pf(uint8_t *p, double d) { float v = (float)d; memcpy(p, &v, 4); return p + 4; }

int bizgen_build(const char *gamedir, int (*stop)(void), void **out, size_t *len, mapgen_t *info)
{
    static bg_t g;
    char p[600];
    int fd, e = MG_OK, i;
    uint8_t *o;
    memset(&g, 0, sizeof g);
    memset(info, 0, sizeof *info);
    g.stop = stop;
    g.info = info;
    *out = NULL;
    *len = 0;
    snprintf(p, sizeof p, "%s/levels_concat.rpf", gamedir);
    if ((fd = open(p, O_RDONLY)) < 0) return fail(&g, MG_IO, "cannot open %s: %s", p, strerror(errno));
    for (i = 0; i < N_FILES && !e; i++) e = district(&g, fd, BIZ_FILES[i]);
    close(fd);
    if (!e) {
        snprintf(p, sizeof p, "%s/script_concat.rpf", gamedir);
        if ((fd = open(p, O_RDONLY)) < 0) e = fail(&g, MG_IO, "cannot open %s: %s", p, strerror(errno));
        else { e = shops(&g, fd); close(fd); }
    }
    free(g.buf);
    g.held -= g.cap;
    if (!e) e = owners(&g);
    info->nodes = (unsigned)g.nbiz;
    info->links = (unsigned)g.nicon;
    if (e) return e;
    info->places = g.noutline;
    *len = BIZ_HEAD + (size_t)g.nbiz * BIZ_REC + (size_t)g.nicon * BIZ_ICON + (size_t)g.npart * BIZ_PART + (size_t)g.nvert * BIZ_VERT;
    if (!(*out = o = malloc(*len))) { *len = 0; return fail(&g, MG_FORMAT, "no memory"); }
    memcpy(o, "EMBZ", 4);
    o = p32(p32(p32(p32(p32(o + 4, 2), (uint32_t)g.nbiz), (uint32_t)g.nicon), (uint32_t)g.npart), (uint32_t)g.nvert);
    for (i = 0; i < g.nbiz; i++) o = p32(pf(pf(p32(o, g.biz[i].hash), g.biz[i].x), g.biz[i].y), g.biz[i].kind);
    for (i = 0; i < g.nicon; i++) o = p32(pf(pf(o, g.icon[i].x), g.icon[i].y), g.icon[i].owner);
    for (i = 0; i < g.npart; i++) o = p32(p32(p32(o, g.part[i].hash), g.part[i].outline), g.part[i].n);
    for (i = 0; i < g.nvert; i++) o = p32(p32(o, (uint32_t)g.vert[i][0]), (uint32_t)g.vert[i][1]);
    return MG_OK;
}
