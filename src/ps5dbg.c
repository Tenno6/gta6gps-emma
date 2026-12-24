/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* ps5dbg.c -- ps5debug-NG client: the protocol of ingame-audio/inject.py PS5DebugRW, plus the write gate (SPEC-9 2). */
#include "emma.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define MAGIC          0xFFAABBCCu
#define CMD_PROC_LIST  0xBDAA0001u
#define CMD_PROC_READ  0xBDAA0002u
#define CMD_PROC_WRITE 0xBDAA0003u
#define CMD_PROC_MAPS  0xBDAA0004u
#define CMD_PROC_ALLOC 0xBDAA000Bu
#define CMD_FOREGROUND 0xBDDD0006u
#define ST_SUCCESS     0x40000000u
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

gate_t gate;

static int fail(dbg_t *c, const char *what, uint64_t a, size_t n, const char *why)
{
    if (!c->dead)
        snprintf(c->err, sizeof c->err, "%s %#llx+%zu: %s", what, (unsigned long long)a, n, why);
    c->dead = 1;
    return -1;
}

int dbg_open(dbg_t *c, const char *host, int port, double timeout)
{
    struct sockaddr_in a;
    struct timeval tv;
    int one = 1;
    memset(c, 0, sizeof *c);
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) { c->fd = -1; return fail(c, "socket", 0, 0, strerror(errno)); }
    tv.tv_sec = (long)timeout;
    tv.tv_usec = 0;
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(c->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1 || connect(c->fd, (struct sockaddr *)&a, sizeof a) != 0) {
        fail(c, "connect", 0, 0, strerror(errno));
        dbg_close(c);
        return -1;
    }
    return 0;
}

void dbg_close(dbg_t *c)
{
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    if (!c->dead) snprintf(c->err, sizeof c->err, "closed");
    c->dead = 1;
}

static int tx(dbg_t *c, const void *p, size_t n)
{
    const uint8_t *b = p;
    if (c->dead) return -1;
    while (n) {
        ssize_t k = send(c->fd, b, n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return fail(c, "send", 0, n, k ? strerror(errno) : "closed");
        b += k; n -= (size_t)k;
    }
    return 0;
}

static int rx(dbg_t *c, void *p, size_t n)
{
    uint8_t *b = p;
    if (c->dead) return -1;
    while (n) {
        ssize_t k = recv(c->fd, b, n, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return fail(c, "recv", 0, n, k ? strerror(errno) : "ps5debug closed the connection");
        b += k; n -= (size_t)k;
    }
    return 0;
}

static int req(dbg_t *c, uint32_t cmd, const void *body, uint32_t n)
{
    uint8_t m[12 + 32];
    uint32_t h[3] = { MAGIC, cmd, n };
    if (n > 32) return fail(c, "request", 0, n, "body too long");
    memcpy(m, h, 12);
    if (n) memcpy(m + 12, body, n);
    return tx(c, m, 12 + n);
}

/* the server's status arrives with neighbouring bits swapped (inject.py _unswap) */
static int status(dbg_t *c, const char *what, uint64_t a, size_t n)
{
    uint32_t x, u;
    char why[40];
    if (rx(c, &x, 4)) return -1;
    u = ((x << 1) & 0xAAAAAAAAu) | ((x >> 1) & 0x55555555u);
    if (u == ST_SUCCESS) return 0;
    snprintf(why, sizeof why, "status %#x", u);
    return fail(c, what, a, n, why);
}

static void cstr(char *out, const uint8_t *in, size_t n)
{
    size_t i;
    for (i = 0; i < n && in[i]; i++) out[i] = (in[i] < 32 || in[i] > 126) ? '?' : (char)in[i];
    out[i] = 0;
}

int dbg_foreground(dbg_t *c, fg_t *o)
{
    uint8_t b[140];
    if (req(c, CMD_FOREGROUND, NULL, 0) || status(c, "foreground", 0, 0) || rx(c, b, sizeof b)) return -1;
    o->pid = (int)r32(b);
    cstr(o->title, b + 4, 16);
    cstr(o->name, b + 84, 40);
    cstr(o->ver, b + 124, 16);
    return 0;
}

int dbg_has_pid(dbg_t *c, int pid, int *present)
{
    uint32_t n, i;
    uint8_t e[36];
    *present = 0;
    if (req(c, CMD_PROC_LIST, NULL, 0) || status(c, "proc list", 0, 0) || rx(c, &n, 4)) return -1;
    if (n > 100000) return fail(c, "proc list", 0, n, "bad count");
    for (i = 0; i < n; i++) {
        if (rx(c, e, sizeof e)) return -1;
        if ((int)r32(e + 32) == pid) *present = 1;
    }
    return 0;
}

int dbg_maps(dbg_t *c, int pid, maps_t *m)
{
    uint32_t p = (uint32_t)pid, n, i;
    uint8_t e[58];
    if (req(c, CMD_PROC_MAPS, &p, 4) || status(c, "maps", 0, 0) || rx(c, &n, 4)) return -1;
    if (n > 200000) return fail(c, "maps", 0, n, "bad count");
    if ((int)n > m->cap) {
        dmap_t *v = realloc(m->v, (n + 1024) * sizeof *v);
        if (!v) return fail(c, "maps", 0, n, "out of memory");
        m->v = v; m->cap = (int)n + 1024;
    }
    m->n = 0;
    for (i = 0; i < n; i++) {
        dmap_t *d = &m->v[i];
        if (rx(c, e, sizeof e)) return -1;
        cstr(d->name, e, 32);
        d->start = r64(e + 32); d->end = r64(e + 40); d->prot = r16(e + 56);
        m->n = (int)i + 1;
    }
    return 0;
}

int dbg_read(dbg_t *c, int pid, uint64_t addr, void *buf, size_t len)
{
    uint8_t *o = buf;
    while (len) {                              /* chunked so one bad page only fails one chunk */
        uint32_t n = len > 0x40000 ? 0x40000 : (uint32_t)len;
        uint8_t b[16];
        uint32_t p = (uint32_t)pid;
        memcpy(b, &p, 4); memcpy(b + 4, &addr, 8); memcpy(b + 12, &n, 4);
        if (req(c, CMD_PROC_READ, b, 16) || status(c, "read", addr, n) || rx(c, o, n)) return -1;
        o += n; addr += n; len -= n;
    }
    return 0;
}

int dbg_alloc(dbg_t *c, int pid, uint32_t len, uint64_t *addr)
{
    uint32_t b[2] = { (uint32_t)pid, len };
    char why[48];
    if (req(c, CMD_PROC_ALLOC, b, 8) || status(c, "alloc", 0, len) || rx(c, addr, 8)) return -1;
    if (*addr == 0 || *addr == 0xFFFFFFFFFFFFFFFFULL || (*addr & 0x3FFF)) {
        snprintf(why, sizeof why, "returned %#llx", (unsigned long long)*addr);
        return fail(c, "alloc", 0, len, why);
    }
    return 0;
}

/* ---------------------------------------------------------------- the write gate */
static int inside(uint64_t a, size_t n, uint64_t base, uint64_t size)
{
    return base && a >= base && a - base < size && n <= size - (a - base);
}

/* one plan of the radio drop: the same limits as in the cave (stage10.S). Written so that a NaN is refused */
static int plan_good(const uint8_t *d)
{
    uint32_t down = r32(d + 4), up = r32(d + 12), len = r32(d + 8) - r32(d);
    float from = rf(d + 16), fl = rf(d + 20);
    return down >= 1 && down <= PLAN_FADE && up >= 1 && up <= PLAN_FADE && len >= down && len <= PLAN_MAX && from >= PLAN_GMIN && from <= 1.0f
           && fl >= PLAN_GMIN && fl <= 1.0f && !r64(d + 24);
}

/* NULL = allowed. While a non-zero ver may be in the game only the writes of the hold protocol pass. */
static const char *gate_check(uint64_t a, const uint8_t *d, size_t n)
{
    static const struct { uint32_t off, len; } ok[] = {          /* the state words the host owns (SPEC-7d) */
        { 0x90, 4 }, { 0x98, 4 }, { 0x2200, 4 }, { 0x2204, 8 }, { 0x2210, 8 }, { 0x221C, 4 }, { 0x2220, 4 },
        { 0x2224, 4 }, { 0x2240, 8 }, { 0x2290, 4 }, { 0x460C, 4 } };
    uint64_t o;
    size_t i;
    if (n == 0 || a + n < a) return "bad length";
    if ((a & 0xFF) == 0xFF) return "low byte 0xFF";              /* the server's preserve-and-shift quirk */
    if (a == VT) {
        uint64_t v;
        if (n != 8) return "vtable write is not 8 bytes";
        v = r64(d);
        if (v == GENF) return NULL;
        if (gate.code && v == gate.code + CAVE_OFF && !gate.live) return NULL;
        return "vtable value";
    }
    if (inside(a, n, CENS, 0x20)) {
        if (a == CENS + 0x10 && n == 4) {
            uint32_t v = r32(d);
            return v == 0 || v == SWPC || v == HOLD ? NULL : "ver value";
        }
        if (gate.live) return "CENS while live";
        if (a <= CENS + 0x10 && a + n >= CENS + 0x14 && r32(d + (CENS + 0x10 - a)) != 0) return "ver inside a block write";
        return NULL;
    }
    if (inside(a, n, gate.code, CODE_SZ)) return gate.live ? "code arena while live" : NULL;
    if (inside(a, n, gate.state, TAB_SZ)) {
        if (!gate.live) return NULL;
        o = a - gate.state;
        if (n == 8 && (o == H_RESWP || o == H_RESBUF)) {         /* stage 7e: zero at any time, else exactly the pair voice.c opened */
            uint64_t v = r64(d);
            return !v || v == (o == H_RESWP ? gate.res_wp : gate.res_buf) ? NULL : "resume word value";
        }
        if (n == PLAN_LEN && (o == H_PLAN || o == H_PLAN + PLAN_LEN)) {      /* stage 10: a valid plan, never into the copy in use */
            if (gate.duck && (gate.duck & 1) == (o != H_PLAN)) return "plan copy in use";
            return plan_good(d) ? NULL : "plan value";
        }
        if (n == 4 && o == H_DUCK) {                             /* off at any time, else a copy that was just written */
            uint32_t v = r32(d);
            return !v || gate.plan_ok[v & 1] ? NULL : "duck_seq value";
        }
        for (i = 0; i < sizeof ok / sizeof ok[0]; i++)
            if (a - gate.state == ok[i].off && n == ok[i].len) return NULL;
        return "state offset while live";
    }
    if (inside(a, n, gate.ring, RING_SZ)) return NULL;
    return "address outside our memory";
}

int dbg_write(dbg_t *c, int pid, uint64_t addr, const void *data, size_t len)
{
    uint8_t b[16];
    uint32_t p = (uint32_t)pid, n = (uint32_t)len;
    int is_ver = addr == CENS + 0x10 && len == 4;
    const char *why = gate_check(addr, data, len);
    if (!why && len > 0x40000) why = "write too long";
    if (why) {
        gate.refused++;
        snprintf(gate.last, sizeof gate.last, "write refused %#llx+%zu: %s", (unsigned long long)addr, len, why);
        snprintf(c->err, sizeof c->err, "%s", gate.last);
        return -1;                             /* nothing was sent: the connection itself is still good */
    }
    if (is_ver && r32(data)) gate.live = 1;    /* before it is sent */
    if (gate.state && addr >= gate.state && addr < gate.state + TAB_SZ) {     /* the radio drop, before it is sent as well */
        uint64_t o = addr - gate.state;
        if (len == 4 && o == H_DUCK) { gate.duck = r32(data); gate.plan_ok[0] = gate.plan_ok[1] = 0; }
    }
    memcpy(b, &p, 4); memcpy(b + 4, &addr, 8); memcpy(b + 12, &n, 4);
    if (req(c, CMD_PROC_WRITE, b, 16) || status(c, "write ack", addr, len) || tx(c, data, len)
        || status(c, "write final", addr, len)) return -1;
    gate.writes++;
    if (len == PLAN_LEN && gate.state && (addr == gate.state + H_PLAN || addr == gate.state + H_PLAN + PLAN_LEN))
        gate.plan_ok[addr != gate.state + H_PLAN] = 1;           /* acknowledged by the server */
    if (is_ver && !r32(data)) gate.live = 0;
    return 0;
}
