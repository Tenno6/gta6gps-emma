/* mapgen.c -- navgraph.bin from the player's own game files (SPEC-9 10).
 *
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Tenno6; parts from SixNG, copyright its authors (https://github.com/holdmysocks/SixNG)
 * The layout of the meta resources, the road node and link records and the flag and road class names are taken over from
 * SixNG (crates/sixng-core/src/{resource,meta7a,paths}.rs, GPL-3.0-only), rewritten in C. The output format is the one of
 * navproto/build_cache.py.
 *
 * levels_concat.rpf holds the two files uncompressed. A pointer 0x5xxxxxxx is an offset from the start of its file:
 *   0x10 "0DRP" 0x70, 0x28 -> struct table (32 B each), 0x38 -> block table (16 B each), 0x48 u16 structs, 0x4C u16 blocks
 *   struct: u32 hash, u32 signature, ..., 0x18 u32 size;  block: u32 struct hash, u32 bytes, u64 pointer */
#include "mapgen.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mapnames.h"

#define NODE_AT    0x2c12ef2900LL
#define NODE_HASH  0x0c69a100u
#define NODE_SIG   0x2519274eu
#define NODE_SZ    60u
#define LINK_AT    0x2c12bf2900LL
#define LINK_HASH  0x0f2da4c2u
#define LINK_SIG   0xd6ccbde1u
#define LINK_SZ    20u
#define MAX_FILE   (16u << 20)              /* today 3.8 and 2.9 MB */
#define MAX_TAB    64u                      /* structs or blocks in one file; today 4 and 2 */
#define CHUNK      (256u << 10)
#define N_NAMES    (sizeof MAPNAMES / sizeof MAPNAMES[0])
#define OUT_NODE   28u
#define OUT_EDGE   12u

static const char *const CLASSES[] = { "Highway", "Expressway", "A", "B", "C", "Offroad", "Alleyway", "Private", "Restricted", "Service",
                                       "CarPark", "TrainTrack", "BikeLane" };
/* game node flag bit -> navgraph flag bit */
static const uint8_t NODE_BITS[][2] = {
    { 4, 0 },    /* Junction */         { 17, 1 },   /* HighwaySlipRoad */  { 22, 2 },   /* HighwayExitRoad */  { 0, 3 },    /* NoGps */
    { 12, 4 },   /* NoThroughGps */     { 3, 5 },    /* WaterNode */        { 35, 6 },   /* Roundabout */       { 25, 7 },   /* AvoidGps */
    { 46, 8 },   /* HideGPS */          { 41, 9 },   /* Elevated */         { 5, 10 },   /* InTunnel */         { 1, 11 },   /* SlipJunction */
    { 2, 12 },   /* SplitJunction */    { 31, 13 },  /* FakeJunction */     { 6, 14 },   /* GpsOnly */          { 39, 15 },  /* AirportRunway */
    { 29, 16 },  /* Stop */             { 37, 17 },  /* DrawBridge */
};
#define NF_INVALID_POS (1u << 31)

typedef struct {
    int fd;
    int (*stop)(void);
    mapgen_t *info;
    size_t held;
    uint8_t *nodes, *links, *out;           /* raw records, result */
    uint32_t *slot;
    uint32_t n_nodes, n_links;
} mg_t;

static uint16_t g16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t g32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t g64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static float gf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static uint8_t *p16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); return p + 2; }
static uint8_t *p32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint8_t *pf(uint8_t *p, float v) { memcpy(p, &v, 4); return p + 4; }

static int fail(mg_t *g, int kind, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int fail(mg_t *g, int kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->info->why, sizeof g->info->why, fmt, ap);
    va_end(ap);
    return kind;
}
static void *take(mg_t *g, size_t n)
{
    void *p = malloc(n);
    if (p && (g->held += n) > g->info->peak) g->info->peak = g->held;
    return p;
}
static int stopped(mg_t *g) { return g->stop && g->stop() ? fail(g, MG_STOP, "stop requested") : MG_OK; }

static int rd(mg_t *g, long long at, void *buf, size_t n)
{
    size_t k = 0;
    while (k < n) {
        size_t want = n - k < CHUNK ? n - k : CHUNK;
        ssize_t r;
        int e = stopped(g);
        if (e) return e;
        r = pread(g->fd, (uint8_t *)buf + k, want, (off_t)(at + (long long)k));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return fail(g, MG_IO, "read at %#llx: %s", at + (long long)k, strerror(errno));
        if (r == 0) return fail(g, MG_IO, "the file ends at %#llx", at + (long long)k);
        k += (size_t)r;
        g->info->bytes_read += (size_t)r;
    }
    return MG_OK;
}

/* a table or block of N bytes behind pointer P, as an offset in its file; 0 = refused (nothing real lies in the header) */
static uint32_t ptr_off(uint64_t p, uint64_t n)
{
    uint64_t o = p & 0x0FFFFFFFu;
    return p >> 28 == 5 && o >= 0x50 && !(o & 3) && o <= MAX_FILE && n <= MAX_FILE - o ? (uint32_t)o : 0;
}

/* all records of one kind out of one of the two files */
static int records(mg_t *g, const char *what, long long at, uint32_t hash, uint32_t sig, uint32_t size, uint8_t **rec, uint32_t *count)
{
    uint8_t h[0x60], tab[MAX_TAB * 32u];
    uint32_t ns, nb, o, i, bytes = 0, data = 0;
    int e = rd(g, at, h, sizeof h), found = 0;
    if (e) return e;
    if (memcmp(h + 0x10, "0DRP\x70", 5)) return fail(g, MG_FORMAT, "%s file: no resource header at %#llx", what, at);
    ns = g16(h + 0x48);
    nb = g16(h + 0x4C);
    if (!ns || ns > MAX_TAB || !nb || nb > MAX_TAB) return fail(g, MG_FORMAT, "%s file: %u structs, %u blocks", what, ns, nb);
    if (!(o = ptr_off(g64(h + 0x28), ns * 32u))) return fail(g, MG_FORMAT, "%s file: struct table pointer", what);
    if ((e = rd(g, at + o, tab, ns * 32u))) return e;
    for (i = 0; i < ns; i++) {
        const uint8_t *s = tab + 32 * i;
        if (g32(s) == hash && g32(s + 4) == sig && g32(s + 0x18) == size) found = 1;
    }
    if (!found) return fail(g, MG_FORMAT, "%s file: record %08x is not the one we know", what, hash);
    if (!(o = ptr_off(g64(h + 0x38), nb * 16u))) return fail(g, MG_FORMAT, "%s file: block table pointer", what);
    if ((e = rd(g, at + o, tab, nb * 16u))) return e;
    for (i = 0, found = 0; i < nb; i++) {
        const uint8_t *b = tab + 16 * i;
        if (g32(b) != hash) continue;
        bytes = g32(b + 4);
        data = ptr_off(g64(b + 8), bytes);
        found++;
    }
    if (found != 1 || !data || !bytes || bytes % size) return fail(g, MG_FORMAT, "%s file: %d data blocks, %u bytes", what, found, bytes);
    if (!(*rec = take(g, bytes))) return fail(g, MG_FORMAT, "no memory for %u bytes", bytes);
    *count = bytes / size;
    return rd(g, at + data, *rec, bytes);
}

static double half(uint16_t h)                                  /* f16; not finite = 0, as the JSON export has it */
{
    int e = h >> 10 & 31;
    double m = h & 0x3FF, v = e ? (1024.0 + m) / 1024.0 : m / 1024.0;
    if (e == 31) return 0;
    for (e = e ? e - 15 : -14; e > 0; e--) v *= 2;
    for (; e < 0; e++) v /= 2;
    return h & 0x8000 ? -v : v;
}
static int mph_of(uint16_t h)                                   /* Python's round(): a tie goes to the even number */
{
    double v = half(h) * 2.23694, f = floor(v), d = v - f;
    int n;
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    n = (int)f;
    return d > 0.5 || (d == 0.5 && (n & 1)) ? n + 1 : n;
}
static int name_of(uint32_t hash)                               /* index in MAPNAMES or -1 */
{
    size_t a = 0, b = N_NAMES;
    while (a < b) {
        size_t m = a + (b - a) / 2;
        if (MAPNAMES[m].hash == hash) return (int)m;
        if (MAPNAMES[m].hash < hash) a = m + 1; else b = m;
    }
    return -1;
}
static int pos_ok(const uint8_t *n) { return isfinite(gf(n)) && isfinite(gf(n + 4)) && isfinite(gf(n + 8)); }

/* node address {u16 area, u16 index} -> node number: open addressing; of two equal addresses the last one counts */
static uint32_t slot_of(const mg_t *g, uint32_t mask, uint32_t addr)
{
    uint32_t i = (addr ^ addr >> 15) * 2654435761u >> 7 & mask;
    while (g->slot[i] != UINT32_MAX && g32(g->nodes + (size_t)g->slot[i] * NODE_SZ + 0x14) != addr) i = (i + 1) & mask;
    return i;
}

static int convert(mg_t *g, size_t *len)
{
    static uint16_t id_of[N_NAMES], order[N_NAMES];
    uint8_t seen[256] = { 0 }, *pn, *pe;
    uint32_t i, k, mask = 1024, n_ids = 0, n_cls = 0;
    size_t cap = 24 + (size_t)g->n_nodes * OUT_NODE + (size_t)g->n_links * OUT_EDGE + 256 * 16;
    int e;
    for (i = 0; i < N_NAMES; i++) { id_of[i] = 0xFFFF; cap += 2 + strlen(MAPNAMES[i].name); }
    while (mask < 2 * g->n_nodes) mask *= 2;
    if (!(g->slot = take(g, mask * sizeof *g->slot)) || !(g->out = take(g, cap))) return fail(g, MG_FORMAT, "no memory");
    memset(g->slot, 0xFF, mask * sizeof *g->slot);
    mask--;
    for (i = 0; i < g->n_nodes; i++) g->slot[slot_of(g, mask, g32(g->nodes + (size_t)i * NODE_SZ + 0x14))] = i;
    if ((e = stopped(g))) return e;

    pn = g->out + 24;
    pe = pn + (size_t)g->n_nodes * OUT_NODE;
    for (i = 0; i < g->n_nodes; i++) {
        const uint8_t *n = g->nodes + (size_t)i * NODE_SZ;
        uint32_t first = g32(n + 0x38), end = i + 1 < g->n_nodes ? g32(n + NODE_SZ + 0x38) : g->n_links, fl = 0;
        uint64_t gf64 = g64(n + 0x0C);
        int ok = pos_ok(n), nm = name_of(g32(n + 0x20));
        uint16_t id = 0xFFFF;
        /* the links of all nodes must follow each other without a gap: then link number = edge number and the size is known */
        if ((i == 0 && first != 0) || first > end || end > g->n_links) return fail(g, MG_FORMAT, "node %u: links %u to %u of %u", i, first, end, g->n_links);
        for (k = 0; k < sizeof NODE_BITS / sizeof NODE_BITS[0]; k++) fl |= (uint32_t)(gf64 >> NODE_BITS[k][0] & 1) << NODE_BITS[k][1];
        if (!ok) fl |= NF_INVALID_POS;
        if (nm >= 0) {
            if (id_of[nm] == 0xFFFF) {                          /* two hashes can have the same text: one id */
                for (k = 0; k < n_ids && strcmp(MAPNAMES[order[k]].name, MAPNAMES[nm].name); k++) { }
                if (k == n_ids) order[n_ids++] = (uint16_t)nm;
                id_of[nm] = (uint16_t)k;
            }
            id = id_of[nm];
        }
        seen[n[0x2B]] = 1;
        if (n[0x2B] >= n_cls) n_cls = n[0x2B] + 1u;
        pn = pf(pn, ok ? gf(n) : 0);
        pn = pf(pn, ok ? gf(n + 4) : 0);
        pn = pf(pn, ok ? gf(n + 8) : 0);
        pn = p16(pn, id);
        *pn++ = n[0x2B];
        *pn++ = (uint8_t)mph_of(g16(n + 0x24));
        pn = p32(pn, fl);
        pn = p32(pn, first);
        pn = p32(pn, end - first);
        for (k = first; k < end; k++) {
            const uint8_t *l = g->links + (size_t)k * LINK_SZ, *t;
            uint32_t to = g->slot[slot_of(g, mask, g32(l))], lf = g32(l + 12);
            double d = g16(l + 4);
            if (to >= g->n_nodes) return fail(g, MG_FORMAT, "link %u: no node %08x", k, g32(l));
            t = g->nodes + (size_t)to * NODE_SZ;
            if (ok && pos_ok(t)) {                              /* the stored length is in whole metres: use the positions */
                double x = (double)gf(n) - gf(t), y = (double)gf(n + 4) - gf(t + 4), z = (double)gf(n + 8) - gf(t + 8), q = sqrt(x * x + y * y + z * z);
                if (q > 0) d = q;
            }
            pe = p32(pe, to);
            pe = pf(pe, (float)d);
            *pe++ = l[7];
            *pe++ = (uint8_t)((l[7] || (lf & 1) ? 1 : 0) | (lf & 1 ? 2 : 0) | (lf >> 3 & 1 ? 4 : 0) | (lf >> 10 & 1 ? 8 : 0));
            pe = p16(pe, 0);
        }
    }
    for (k = 0; k < n_ids; k++) {
        const char *s = MAPNAMES[order[k]].name;
        size_t l = strlen(s);
        pe = p16(pe, (uint16_t)l);
        memcpy(pe, s, l);
        pe += l;
    }
    for (k = 0; k < n_cls; k++) {
        char s[16];
        int l = seen[k] && k < sizeof CLASSES / sizeof CLASSES[0] ? snprintf(s, sizeof s, "%s", CLASSES[k]) : snprintf(s, sizeof s, "rc%u", k);
        pe = p16(pe, (uint16_t)l);
        memcpy(pe, s, (size_t)l);
        pe += l;
    }
    memcpy(g->out, "NAVG", 4);
    p32(g->out + 4, 1);
    p32(g->out + 8, g->n_nodes);
    p32(g->out + 12, g->n_links);
    p32(g->out + 16, n_ids);
    p32(g->out + 20, n_cls);
    g->info->names = n_ids;
    *len = (size_t)(pe - g->out);
    return MG_OK;
}

int mapgen_build(const char *gamedir, int (*stop)(void), void **out, size_t *len, mapgen_t *info)
{
    mg_t g;
    char p[600];
    int e;
    memset(&g, 0, sizeof g);
    memset(info, 0, sizeof *info);
    g.stop = stop;
    g.info = info;
    *out = NULL;
    *len = 0;
    snprintf(p, sizeof p, "%s/levels_concat.rpf", gamedir);
    if ((g.fd = open(p, O_RDONLY)) < 0) return fail(&g, MG_IO, "cannot open %s: %s", p, strerror(errno));
    e = records(&g, "node", NODE_AT, NODE_HASH, NODE_SIG, NODE_SZ, &g.nodes, &g.n_nodes);
    if (!e) e = records(&g, "link", LINK_AT, LINK_HASH, LINK_SIG, LINK_SZ, &g.links, &g.n_links);
    close(g.fd);
    info->nodes = g.n_nodes;
    info->links = g.n_links;
    if (!e) e = convert(&g, len);
    free(g.nodes);
    free(g.links);
    free(g.slot);
    if (e) { free(g.out); *len = 0; } else *out = g.out;
    return e;
}

int mapgen_write(const char *path, const void *data, size_t len, char *why, size_t n)
{
    size_t k = 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644), e = 0;
    if (fd < 0) { snprintf(why, n, "cannot create %s: %s", path, strerror(errno)); return -1; }
    while (!e && k < len) {
        ssize_t r = write(fd, (const uint8_t *)data + k, len - k < CHUNK ? len - k : CHUNK);
        if (r > 0) k += (size_t)r;
        else if (r == 0 || errno != EINTR) e = r ? errno : ENOSPC;
    }
    if (!e && fsync(fd)) e = errno;
    if (close(fd) && !e) e = errno;
    if (!e) return 0;
    unlink(path);
    snprintf(why, n, "cannot write %s: %s", path, strerror(e));
    return -1;
}
