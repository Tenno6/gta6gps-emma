/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* reads.c -- nav8.py lines 239-490 in C: read limits, waypoint signatures, player + waypoint, the GPS line slots.
 * Read only. A refused read (not mapped, not readable) is a NULL result with a reason; a failed read ends the session. */
#include "emma.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SLOT_PED   0xE0DBCB0ULL
#define SLOT_VEH   0xE0EBCE0ULL
#define WP_G       0xB3AB588ULL
#define PED_READ   0x80
#define OBJ_ADDR   0xB30A680ULL
#define OBJ_LEN    64
#define SLOT_SIZE  0x2FB90ULL
#define SLOT_COUNT 4
#define HEAD_LEN   0x20
#define TAIL_OFF   0x2F9A0ULL
#define TAIL_LEN   0x120
#define PTS_OFF    0xA0
#define PTS_MAX    4096
#define FLAG_WP    1u
#define REGATE_S   5.0
#define MAX_READS  14                    /* LINE_POLL_READS / LINE_POLL_TOTAL / MAX_POLL_BYTES */
#define MAX_TOTAL  (72 * 1024)
#define MAX_ONE    128
#define FINGERPRINT (BASE + 0x9ECE1D0ULL)

unsigned rd_refused;
static int poll_reads, poll_refreshed;
static size_t poll_bytes;
static char wp_status[24] = "skipped";
static struct { int have; uint64_t base; int tried_ok; uint64_t tried; double tried_t; } ls;
static float pts[PTS_MAX * 4];

void rd_reset(void)
{
    memset(&ls, 0, sizeof ls);
    ls.tried_t = -1e9;
    rd_refused = 0;
}

static const dmap_t *find(uint64_t a, uint64_t n)
{
    int i;
    for (i = 0; i < S.maps.n; i++) {
        const dmap_t *m = &S.maps.v[i];
        if (m->start <= a && a < m->end) return (m->prot & 1) && n <= m->end - a ? m : NULL;
    }
    return NULL;
}
static int mapped(uint64_t a)
{
    int i;
    for (i = 0; i < S.maps.n; i++) if (S.maps.v[i].start <= a && a < S.maps.v[i].end) return 1;
    return 0;
}

/* the single read gate: 0 = read, -1 = refused */
static int rd(uint64_t a, void *buf, size_t n, int polled, size_t cap)
{
    if (polled && (poll_reads >= MAX_READS || n > cap || poll_bytes + n > MAX_TOTAL))
        die(X_FATAL, "read budget exceeded (%d reads, n=%zu)", poll_reads, n);
    if (!find(a, n)) {
        if (!mapped(a) && !poll_refreshed) { poll_refreshed = 1; xmaps(); }
        if (!find(a, n)) { rd_refused++; return -1; }
    }
    if (polled) { poll_reads++; poll_bytes += n; }
    xread(a, buf, n);
    return 0;
}
static int rd64(uint64_t a, uint64_t *v) { return rd(a, v, 8, 1, MAX_ONE); }

/* ---------------------------------------------------------------- start-up checks */
int rd_signatures(char *why, size_t n)
{
    static const struct { const char *name; short b[28]; int len, off; uint64_t hit; } sig[2] = {
        { "W0", { 0x84,0xC0,0x74,0x49,0x48,0x8B,0x0D,-1,-1,-1,-1,0xC6,0x05,-1,-1,-1,-1,0x01,0x80,0x79,0x2E,0x00,0x75,0x58,
                  0x31,0xC0 }, 26, 4, 0x7115671 },
        { "W1", { 0x48,0x8B,0x05,-1,-1,-1,-1,0xC6,0x05,-1,-1,-1,-1,0x01,0x48,0x8B,0x40,0x08,0x48,0x85,0xC0,0x74,0x4C },
          23, 0, 0x7116CF2 } };
    static const struct { int i; uint64_t off; } fp[4] = { { 2, 0x53775C0 }, { 3, 0x5377AC0 }, { 4, 0x5377D50 }, { 6, 0x53780C0 } };
    uint8_t b[128];
    int i, k, exe = 0;
    poll_refreshed = 1;                              /* the caller has just read the maps */
    for (i = 0; i < S.maps.n; i++)
        if (S.maps.v[i].start == BASE && (S.maps.v[i].prot & 1) && !strcmp(S.maps.v[i].name, "executable")) exe = 1;
    if (!exe) { snprintf(why, n, "executable mapping not found"); return -1; }
    if (rd(FINGERPRINT, b, 128, 0, 0)) { snprintf(why, n, "version fingerprint unreadable"); return -1; }
    for (i = 0; i < 4; i++)
        if (r64(b + 8 * fp[i].i) != BASE + fp[i].off) {
            snprintf(why, n, "version fingerprint mismatch (qword %d = %#llx)", fp[i].i, (unsigned long long)r64(b + 8 * fp[i].i));
            return -1;
        }
    for (k = 0; k < 2; k++) {
        int32_t disp;
        if (rd(sig[k].hit, b, 64, 0, 0)) { snprintf(why, n, "waypoint signature %s unreadable", sig[k].name); return -1; }
        for (i = 0; i < sig[k].len; i++)
            if (sig[k].b[i] >= 0 && b[i] != sig[k].b[i]) { snprintf(why, n, "waypoint signature %s moved", sig[k].name); return -1; }
        memcpy(&disp, b + sig[k].off + 3, 4);
        if (sig[k].hit + (uint64_t)sig[k].off + 7 + (uint64_t)(int64_t)disp != WP_G) {
            snprintf(why, n, "waypoint signature %s has another target", sig[k].name); return -1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- player + waypoint */
static void read_wp(lb_row *row)
{
    static const int deref[2] = { 0x8, 0xB0 };
    uint64_t p, v;
    uint8_t b[8];
    int k;
    row->wp_status = 2;
    if (rd64(WP_G, &p)) { snprintf(wp_status, sizeof wp_status, "unmapped@0"); return; }
    if (!p) { row->wp_status = 1; snprintf(wp_status, sizeof wp_status, "null@0"); return; }
    for (k = 1; k <= 2; k++) {
        if (rd64(p + (uint64_t)deref[k - 1], &v)) { snprintf(wp_status, sizeof wp_status, "unmapped@%d", k); return; }
        if (!v) { row->wp_status = 1; snprintf(wp_status, sizeof wp_status, "null@%d", k); return; }
        p = v;
    }
    if (rd(p + 0x10, b, 8, 1, MAX_ONE)) { snprintf(wp_status, sizeof wp_status, "unmapped@fields"); return; }
    if (!isfinite(rf(b)) || !isfinite(rf(b + 4))) { snprintf(wp_status, sizeof wp_status, "nonfinite"); return; }
    row->wp_status = 0;
    row->has_wp = 1;
    row->wp_x = rf(b);
    row->wp_y = rf(b + 4);
    snprintf(wp_status, sizeof wp_status, "ok");
}

const char *rd_wp_status(void) { return wp_status; }

const char *rd_ped(double t, double wall, lb_row *row)
{
    uint64_t ped, veh = 0;
    uint8_t r[PED_READ];
    int16_t cx, cy;
    double x, y;
    float lz, fx, fy;
    poll_reads = 0; poll_bytes = 0; poll_refreshed = 0;
    memset(row, 0, sizeof *row);
    row->t = t; row->wall = wall; row->wp_status = 1;
    snprintf(wp_status, sizeof wp_status, "skipped");
    if (rd64(SLOT_PED, &ped)) return "ped slot unreadable";
    if (!ped) return "ped null";
    if (rd(ped, r, PED_READ, 1, MAX_ONE)) return "ped record unreadable";
    memcpy(&cx, r + 0x7C, 2); memcpy(&cy, r + 0x7E, 2);
    x = (double)cx * 32.0 + (double)rf(r + 0x70);
    y = (double)cy * 32.0 + (double)rf(r + 0x74);
    lz = rf(r + 0x78); fx = rf(r + 0x50); fy = rf(r + 0x54);
    if (!isfinite(x) || !isfinite(y) || !isfinite(lz) || !isfinite(fx) || !isfinite(fy)) return "ped non-finite";
    if (rd64(SLOT_VEH, &veh)) veh = 0;
    row->x = x; row->y = y; row->z = lz; row->fwd_x = fx; row->fwd_y = fy;
    row->in_vehicle = veh != 0;
    row->ped_ok = 1;
    read_wp(row);
    return NULL;
}

/* ---------------------------------------------------------------- the game's GPS line (LineSource) */
static const char *slots_check(uint64_t base, unsigned count, unsigned cap)
{
    const dmap_t *m;
    if (count != SLOT_COUNT || cap != SLOT_COUNT) return "count / capacity is not 4";
    m = find(base, SLOT_COUNT * SLOT_SIZE);
    if (!m) return "slots are not inside one readable mapping";
    return m->prot & 2 ? NULL : "slots are not writable memory";
}

static void regate(uint64_t base, unsigned count, unsigned cap, double t)
{
    const char *why;
    if (ls.tried_ok && base == ls.tried && t - ls.tried_t < REGATE_S) return;
    if (!ls.tried_ok || base != ls.tried) logf_("GPS slots: checking base %#llx", (unsigned long long)base);
    ls.tried_ok = 1; ls.tried = base; ls.tried_t = t; ls.have = 0;
    xmaps();
    why = slots_check(base, count, cap);
    if (why) { logf_("GPS slots %#llx refused: %s", (unsigned long long)base, why); return; }
    ls.have = 1; ls.base = base; ls.tried_ok = 0;
    logf_("GPS slots ok, base %#llx", (unsigned long long)base);
}

void rd_no_ped(lb_reading *r) { memset(r, 0, sizeof *r); r->why = "no_ped"; }

void rd_line(double t, lb_reading *r)
{
    uint8_t obj[OBJ_LEN], head[HEAD_LEN], tail[TAIL_LEN];
    uint64_t base;
    uint32_t flag, n;
    unsigned count, cap;
    memset(r, 0, sizeof *r);
    r->why = "refused";
    if (rd(OBJ_ADDR, obj, OBJ_LEN, 1, MAX_ONE)) return;
    flag = r32(obj + 0x0C); base = r64(obj + 0x30); count = r16(obj + 0x38); cap = r16(obj + 0x3A);
    r->have_flag = 1; r->flag = flag;
    if (!ls.have || base != ls.base || count != SLOT_COUNT || cap != SLOT_COUNT) {
        regate(base, count, cap, t);
        r->why = "slot_gate";
        return;
    }
    if (rd(base, head, HEAD_LEN, 1, MAX_ONE) || rd(base + TAIL_OFF, tail, TAIL_LEN, 1, TAIL_LEN)) return;
    n = r32(head + 0x10);
    r->have_n = 1; r->n = n;
    if ((flag & FLAG_WP) && n > PTS_MAX) { r->why = "n_range"; return; }
    if ((flag & FLAG_WP) && n >= 2) {
        if (rd(base + PTS_OFF, pts, 16 * (size_t)n, 1, 16 * PTS_MAX) || rd(base, head, HEAD_LEN, 1, MAX_ONE)
            || rd(base + TAIL_OFF, tail, TAIL_LEN, 1, TAIL_LEN)) return;
        if (r32(head + 0x10) != n) { r->why = "line_torn"; return; }
        r->pts = pts; r->npts = (int)n;
    }
    memcpy(r->dest, tail, 16);
    r->off = rf(tail + 0xD0); r->gap = rf(tail + 0xD4); r->togo = rf(tail + 0xD8);
    memcpy(r->snap, tail + 0xF0, 12);
    r->why = NULL;
}

/* ---------------------------------------------------------------- data files */
void *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    long n;
    void *p;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) || !(p = malloc((size_t)n))) { fclose(f); return NULL; }
    if (fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return p;
}

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,
        0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,
        0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,
        0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,
        0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,
        0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t w[64], v[8];
    int i;
    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    for (; i < 64; i++) w[i] = w[i-16] + (ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3)) + w[i-7]
                               + (ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10));
    memcpy(v, h, 32);
    for (i = 0; i < 64; i++) {
        uint32_t a = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t b = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 28);
        v[4] += a; v[0] = a + b;
    }
    for (i = 0; i < 8; i++) h[i] += v[i];
}

void sha256(const void *data, size_t n, char hex[65])
{
    uint32_t h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    const uint8_t *p = data;
    uint8_t b[128];
    size_t i, r = n % 64, m = r < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (i = 0; i + 64 <= n; i += 64) sha_block(h, p + i);
    memset(b, 0, sizeof b);
    if (r) memcpy(b, p + n - r, r);
    b[r] = 0x80;
    for (i = 0; i < 8; i++) b[m - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (i = 0; i < m; i += 64) sha_block(h, b + i);
    for (i = 0; i < 8; i++) snprintf(hex + 8 * i, 9, "%08x", h[i]);
}
