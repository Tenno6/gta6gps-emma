/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* main.c -- Emma on the console (SPEC-9 4): one instance, wait for the game, arm, main loop, restore. */
#include "emma.h"
#include "embed.h"
#include "mapgen.h"
#include "bizgen.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define PED_OK_S      10.0
#define TICK_S        0.25
#define RECONNECT_S   120.0
#define STOP_CLIP_S   5.5               /* a stop lets the clip end, at most this long */
#define NOLINE_VEH_S  10.0
#define NOLINE_S      30.0
#define QUIET_FOOT_S  60.0
#define MAP_TRIES     3                 /* the game's road file cannot be read: a game that is just closing */
#define BIZ_TRIES     3

sess_t S;
static jmp_buf J;
static int j_on, err_kind;
static char err_msg[240];
static volatile sig_atomic_t g_sig;
static int ctl_fd = -1, ctl_client = -1, stopping;
static lb_t *LB;
static int told_waiting, told_ready;
static int drop_test = -1;                                     /* radio_drop=test: how many destinations were counted, -1 = no test */

/* ================================================================ errors and throwing wrappers */
void die(int kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_msg, sizeof err_msg, fmt, ap);
    va_end(ap);
    err_kind = kind;
    if (!j_on) { logf_("internal: error outside a session: %s", err_msg); log_close(); _exit(4); }
    j_on = 0;
    longjmp(J, 1);
}
void xread(uint64_t a, void *b, size_t n) { if (dbg_read(&S.c, S.pid, a, b, n)) die(X_CONN, "%s", S.c.err); }
uint32_t xr32(uint64_t a) { uint8_t b[4]; xread(a, b, 4); return r32(b); }
uint64_t xr64(uint64_t a) { uint8_t b[8]; xread(a, b, 8); return r64(b); }
void xmaps(void) { if (dbg_maps(&S.c, S.pid, &S.maps)) die(X_CONN, "%s", S.c.err); }
void xwrite(uint64_t a, const void *d, size_t n)
{
    unsigned ref = gate.refused;
    if (dbg_write(&S.c, S.pid, a, d, n)) die(gate.refused != ref ? X_FATAL : X_CONN, "%s", S.c.err);
}
void wverify(uint64_t a, const void *d, size_t n, const char *what)
{
    static uint8_t back[0x40000];
    xwrite(a, d, n);
    xread(a, back, n);
    if (memcmp(back, d, n)) die(X_FATAL, "%s: read-back mismatch", what);
}
const dmap_t *covering(uint64_t a, uint64_t n)
{
    int i;
    for (i = 0; i < S.maps.n; i++) {
        const dmap_t *m = &S.maps.v[i];
        if (m->start <= a && a < m->end && n <= m->end - a) return m;
    }
    return NULL;
}

/* ================================================================ one instance, stop requests */
static void popup(const char *msg) { logf_("POPUP %s", msg); plat_notify(msg); }
static void on_signal(int s) { (void)s; g_sig = 1; }

static int ctl_listen(void)                                     /* 0 listening, 1 taken, -1 error */
{
    struct sockaddr_in a;
    int one = 1, e;
    ctl_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (ctl_fd < 0) return -1;
    setsockopt(ctl_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)plat_ctrl_port());
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ctl_fd, (struct sockaddr *)&a, sizeof a) || listen(ctl_fd, 4)) {
        e = errno;
        close(ctl_fd);
        ctl_fd = -1;
        return e == EADDRINUSE ? 1 : -1;
    }
    fcntl(ctl_fd, F_SETFL, O_NONBLOCK);
    return 0;
}

/* a second start turns the first one off: 0 = it confirmed */
static int ctl_stop_other(void)
{
    struct sockaddr_in a;
    struct timeval tv = { 20, 0 };
    char b[16];
    ssize_t n;
    int f = socket(AF_INET, SOCK_STREAM, 0);
    if (f < 0) return -1;
    setsockopt(f, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)plat_ctrl_port());
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(f, (struct sockaddr *)&a, sizeof a) || send(f, "stop\n", 5, 0) != 5) { close(f); return -1; }
    n = recv(f, b, sizeof b, 0);
    close(f);
    if (n >= 4 && !memcmp(b, "fail", 4)) return 1;
    return n >= 2 && !memcmp(b, "ok", 2) ? 0 : -1;
}

static void stop_file(char *p, size_t n) { snprintf(p, n, "%s/stop", plat_dir()); }

static int ctl_pending(void)                                    /* never rely on O_NONBLOCK alone: a blocking accept would stop the heartbeat */
{
    struct timeval z = { 0, 0 };
    fd_set f;
    if (ctl_fd < 0 || ctl_fd >= FD_SETSIZE) return 0;
    FD_ZERO(&f);
    FD_SET(ctl_fd, &f);
    return select(ctl_fd + 1, &f, NULL, NULL, &z) > 0;
}

static int poll_stop(void)
{
    static double next_file;
    double now = plat_now();
    int f;
    if (stopping) return 1;
    if (g_sig) { logf_("stop: signal"); return stopping = 1; }
    if (ctl_pending() && (f = accept(ctl_fd, NULL, NULL)) >= 0) {
        struct timeval tv = { 0, 200000 };
        char b[8];
        fcntl(f, F_SETFL, 0);
        setsockopt(f, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        if (recv(f, b, sizeof b, 0) >= 4 && !memcmp(b, "stop", 4)) {
            ctl_client = f;
            logf_("stop: started a second time");
            return stopping = 1;
        }
        close(f);
    }
    if (now >= next_file) {
        char p[480];
        next_file = now + 0.5;
        stop_file(p, sizeof p);
        if (!access(p, F_OK)) { unlink(p); logf_("stop: stop file"); return stopping = 1; }
    }
    return 0;
}
static int wait_s(double s)                                     /* 1 = stop requested */
{
    double end = plat_now() + s, now;
    for (;;) {
        if (poll_stop()) return 1;
        now = plat_now();
        log_tick(now);
        if (now >= end) return 0;
        plat_sleep(end - now < 0.1 ? end - now : 0.1);
    }
}

/* ================================================================ calls.jsonl: a played call is written once its fate is known */
static char call_line[8192], call_after[32768];
static int call_open;
static size_t after_n;
static struct { uint32_t seq; int said, known; double said_t; int served, cut; } fate;

static void call_flush(void)
{
    size_t n = strlen(call_line);
    if (!call_open) return;
    call_open = 0;
    while (n && (call_line[n - 1] == '\n' || call_line[n - 1] == ' ')) n--;
    if (n && call_line[n - 1] == '}' && n + 80 < sizeof call_line) {
        if (fate.said) snprintf(call_line + n - 1, sizeof call_line - n + 1, ", \"said_t\": %.3f, \"served\": %s, \"cut\": %s}", fate.said_t,
                                fate.served ? "true" : "false", fate.cut ? "true" : "false");
        else snprintf(call_line + n - 1, sizeof call_line - n + 1, ", \"said_t\": null, \"served\": false, \"cut\": %s}", fate.cut ? "true" : "false");
    }
    log_line(LF_CALLS, call_line);
    if (after_n) log_line(LF_CALLS, call_after);
    after_n = 0;
    call_after[0] = 0;
}
/* ================================================================ settings.txt: radio_drop = 0, 6, 12, 18 or test (SPEC-10 4 and 5.2) */
static void settings_read(void)
{
    static const char *const val[5] = { "0", "6", "12", "18", "test" };
    char p[480], b[2048], *s, *e;
    int db = 12, k, bad = 0, found = 0;
    size_t n = 0;
    FILE *f;
    snprintf(p, sizeof p, "%s/settings.txt", plat_dir());
    if ((f = fopen(p, "r"))) { n = fread(b, 1, sizeof b - 1, f); fclose(f); }
    b[n] = 0;
    for (s = b; s && *s; s = e) {                                /* the last radio_drop line counts */
        char *v, *z;
        if ((e = strpbrk(s, "\r\n"))) *e++ = 0;
        s += strspn(s, " \t");
        if (strncmp(s, "radio_drop", 10)) continue;
        v = s + 10; v += strspn(v, " \t");
        if (*v != '=') continue;
        v++; v += strspn(v, " \t");
        for (z = v + strlen(v); z > v && (z[-1] == ' ' || z[-1] == '\t'); z--) {}
        *z = 0;
        found = 1; bad = 0; drop_test = -1;
        for (k = 0; k < 5 && strcmp(v, val[k]); k++) {}
        if (k < 4) db = 6 * k; else { db = 12; if (k == 4) drop_test = 0; else bad = 1; }
    }
    voice_radio_drop(db);
    logf_("radio drop while Emma speaks: %d dB (%s)%s", db, !found ? "default" : bad ? "settings.txt: not 0, 6, 12, 18 or test" : "settings.txt",
          drop_test == 0 ? ", test: another one at each new destination" : "");
}
/* radio_drop=test: 12, 18, 6 dB, .. a new destination = more than 160 feet from the last one that counted */
static void drop_test_dest(const char *line)
{
    static const int db[3] = { 12, 18, 6 };
    static double lx, ly;
    static char msg[48];
    double x, y;
    const char *s = strstr(line, " DEST ");
    if (drop_test < 0 || !s || (sscanf(s, " DEST SET %lf, %lf", &x, &y) != 2 && sscanf(s, " DEST MOVED %lf, %lf", &x, &y) != 2)) return;
    if (drop_test && hypot(x - lx, y - ly) <= 50.0) return;      /* the same one: Emma started over, or the waypoint blinked */
    lx = x; ly = y;
    voice_radio_drop(db[drop_test % 3]);
    snprintf(msg, sizeof msg, "Radio drop: %d dB", db[drop_test % 3]);
    drop_test++;
    popup(msg);
}
static void brain_log(void *u, const char *file, const char *line)
{
    size_t n = strlen(line);
    (void)u;
    if (!strcmp(file, "calls")) {
        if (strstr(line, "\"state\": \"played\"") && n + 100 < sizeof call_line) {
            call_flush();
            memcpy(call_line, line, n + 1);
            memset(&fate, 0, sizeof fate);
            call_open = 1;
        } else if (call_open && after_n + n + 2 < sizeof call_after) {
            memcpy(call_after + after_n, line, n + 1);
            after_n += n;
            if (n && line[n - 1] != '\n') { call_after[after_n++] = '\n'; call_after[after_n] = 0; }
        } else { call_flush(); log_line(LF_CALLS, line); }
    } else if (!strcmp(file, "lines")) log_line(LF_LINES, line);
    else if (!strcmp(file, "ticks")) log_line(LF_TICKS, line);
    else {
        logf_("brain: %.*s", (int)(n && line[n - 1] == '\n' ? n - 1 : n), line);
        drop_test_dest(line);
    }
}
void on_said(uint32_t seq, double t) { (void)seq; if (!fate.said) { fate.said = 1; fate.said_t = t; } }
void on_served(uint32_t seq, int served, int cut)
{
    (void)seq;
    fate.known = 1; fate.served = served; fate.cut |= cut;
    if (!cut || !voice_holding()) call_flush();                 /* a cut call may be said again: keep it open */
}
void on_first_claim(void) { if (!told_ready) { told_ready = 1; popup("Emma is ready"); } }

/* ================================================================ is the game gone? (4.6) */
static int alive_probe(dbg_t *c, int *present)
{
    if (c->dead) { dbg_close(c); if (dbg_open(c, plat_host(), plat_port(), 15)) return -1; }
    return dbg_has_pid(c, S.pid, present);
}
/* 1 gone, 0 still running, -1 ps5debug itself does not answer (2 min). A dying game stays in the list for a moment, so it
 * only counts as running after 4 good reads in a row; after 10 s the list alone decides. */
static int game_gone(void)
{
    dbg_t c;
    double t0 = plat_now(), first = 0, now;
    int present, good = 0;
    uint8_t b[8];
    memset(&c, 0, sizeof c);
    c.fd = -1; c.dead = 1;
    for (;;) {
        now = plat_now();
        if (alive_probe(&c, &present)) {
            good = 0;
            if (now - t0 > RECONNECT_S) { dbg_close(&c); return -1; }
            plat_sleep(first != 0 ? 0.25 : 1.0);
            continue;
        }
        if (!present) { dbg_close(&c); return 1; }
        if (first == 0) first = now;
        good = dbg_read(&c, S.pid, VT, b, 8) ? 0 : good + 1;
        if (good >= 4 || now - first > 10.0) { dbg_close(&c); return 0; }
        plat_sleep(0.25);
    }
}

/* ================================================================ waiting for the game (4.3) */
enum { NEXT_WAIT, NEXT_EXIT, NEXT_STOP };
static int conn_fail_total;

static int wait_game(void)
{
    double down_since = -1;
    fg_t fg;
    for (;;) {
        if (poll_stop()) return NEXT_STOP;
        if (S.c.dead) {
            dbg_close(&S.c);
            if (dbg_open(&S.c, plat_host(), plat_port(), 15)) {
                double now = plat_now();
                if (down_since < 0) { down_since = now; logf_("ps5debug does not answer: %s", S.c.err); popup("Emma: start ps5debug first"); }
                if (now - down_since > RECONNECT_S) { logf_("giving up: no ps5debug for 2 minutes"); return NEXT_EXIT; }
                if (wait_s(5)) return NEXT_STOP;
                continue;
            }
            if (down_since >= 0) logf_("ps5debug answers");
            down_since = -1;
        }
        if (!dbg_foreground(&S.c, &fg) && !strcmp(fg.title, TITLE_ID) && !strcmp(fg.name, PROC_NAME) && fg.pid > 0) {
            if (strcmp(fg.ver, APP_VER)) {
                logf_("game version %s, need %s", fg.ver, APP_VER);
                popup("Emma stopped: this game version is not supported");
                return NEXT_EXIT;
            }
            S.pid = fg.pid;
            logf_("GTA VI found: pid %d, version %s", fg.pid, fg.ver);
            return NEXT_WAIT;
        }
        if (!told_waiting) { told_waiting = 1; popup("Emma: waiting for GTA VI"); }
        if (wait_s(2)) return NEXT_STOP;
    }
}

/* the world must be loaded: player readable and the mixer running for 10 s, signatures ok. 0 = go, 1 = stop, 2 = unsupported */
static int wait_ready(void)
{
    double ok_since = -1, sig_since = plat_now(), now;
    char why[160];
    uint32_t tk0 = 0;
    lb_row row;
    for (;;) {
        xmaps();
        if (!rd_signatures(why, sizeof why)) break;
        now = plat_now();
        if (now - sig_since > 60) { logf_("signature check failed: %s", why); return 2; }
        logf_("signature check: %s, trying again", why);
        if (wait_s(5)) return 1;
    }
    logf_("signatures ok; waiting until the world has been loaded for 10 s");
    for (;;) {
        const char *w = rd_ped(plat_now() - S.t0, plat_wall(), &row);
        now = plat_now();
        if (w) ok_since = -1;
        else if (ok_since < 0) {
            uint64_t g = xr64(AUDG_H);
            ok_since = now;
            tk0 = g ? xr32(g + 0x1548) : 0;
        } else if (now - ok_since >= PED_OK_S) {
            uint64_t g = xr64(AUDG_H);
            if (g && xr32(g + 0x1548) != tk0) return 0;
            ok_since = -1;                                      /* the mixer stands still: start again */
        }
        if (wait_s(0.5)) return 1;
    }
}

/* ================================================================ the brain tick (every 250 ms) */
static double r3(double t) { return floor(t * 1000 + 0.5) / 1000; }
static size_t jnum(char *o, size_t n, double v) { return (size_t)(isfinite(v) ? snprintf(o, n, "%.9g", v) : snprintf(o, n, "null")); }

static void log_tick_row(const lb_row *w, const lb_reading *r, int mode)
{
    static char b[1400];
    size_t n;
    int i;
    n = (size_t)snprintf(b, sizeof b, "{\"t\": %.3f, \"wall\": %.3f, ", w->t, w->wall);
    if (w->ped_ok) n += (size_t)snprintf(b + n, sizeof b - n, "\"x\": %.17g, \"y\": %.17g, \"z\": %.17g, \"fwd_x\": %.17g, \"fwd_y\": %.17g, \"in_vehicle\": %s, "
                                         "\"ped_ok\": true, ", w->x, w->y, w->z, w->fwd_x, w->fwd_y, w->in_vehicle ? "true" : "false");
    else n += (size_t)snprintf(b + n, sizeof b - n, "\"x\": null, \"y\": null, \"z\": null, \"fwd_x\": null, \"fwd_y\": null, \"in_vehicle\": null, \"ped_ok\": false, ");
    n += (size_t)snprintf(b + n, sizeof b - n, "\"wp_status\": \"%s\", ", rd_wp_status());
    if (w->has_wp) n += (size_t)snprintf(b + n, sizeof b - n, "\"wp_xy\": [%.17g, %.17g], ", w->wp_x, w->wp_y);
    else n += (size_t)snprintf(b + n, sizeof b - n, "\"wp_xy\": null, ");
    if (r->have_flag) n += (size_t)snprintf(b + n, sizeof b - n, "\"gps_flag\": %u, ", r->flag);
    else n += (size_t)snprintf(b + n, sizeof b - n, "\"gps_flag\": null, ");
    if (r->have_n) n += (size_t)snprintf(b + n, sizeof b - n, "\"gps_n\": %u, ", r->n);
    else n += (size_t)snprintf(b + n, sizeof b - n, "\"gps_n\": null, ");
    if (r->why) n += (size_t)snprintf(b + n, sizeof b - n, "\"raw_why\": \"%s\", ", r->why);
    else {
        n += (size_t)snprintf(b + n, sizeof b - n, "\"raw_why\": null, \"raw\": [");
        n += jnum(b + n, sizeof b - n, r->togo); b[n++] = ','; n += jnum(b + n, sizeof b - n, r->off); b[n++] = ',';
        n += jnum(b + n, sizeof b - n, r->gap);
        for (i = 0; i < 3; i++) { b[n++] = ','; n += jnum(b + n, sizeof b - n, r->dest[i]); }
        for (i = 0; i < 3; i++) { b[n++] = ','; n += jnum(b + n, sizeof b - n, r->snap[i]); }
        n += (size_t)snprintf(b + n, sizeof b - n, "], ");
    }
    snprintf(b + n, sizeof b - n, "\"mode\": %d}", mode);
    log_line(LF_TICKS, b);
}

static double busy_until, foot_t;              /* foot_t: on foot since, -1 = in a vehicle */
static void brain_busy(double until) { busy_until = until; lb_busy(LB, until - S.t0); }

static void brain_tick(double now)
{
    static lb_reading rd;
    static lb_say say;
    static double worst;
    lb_row row;
    double t = r3(now - S.t0), end, dt;
    int mode, r;
    const char *skip = rd_ped(t, r3(plat_wall()), &row);
    if (skip) rd_no_ped(&rd); else rd_line(t, &rd);
    if (row.ped_ok) foot_t = row.in_vehicle ? -1 : foot_t < 0 ? now : foot_t;
    mode = voice_mode(now);
    if (mode == LB_CLAIMED && !row.ped_ok) mode = LB_PAUSED;    /* the brain skips such a tick: keep the claimed one for later */
    if (voice_playing(now, &end) && end > busy_until + 0.05) brain_busy(end);
    dt = plat_now();
    r = lb_tick(LB, &row, &rd, mode, &say);
    dt = plat_now() - dt;
    if (dt > 0.05 && dt > worst) { worst = dt; logf_("brain tick took %.0f ms", dt * 1000); }
    log_tick_row(&row, &rd, mode);
    if (mode == LB_CLAIMED) voice_told_claimed();
    if (!r) return;
    if (mode != LB_SPEAK && mode != LB_CLAIMED) { logf_("brain: say %u in mode %d ignored", say.seq, mode); on_served(say.seq, 0, 1); return; }
    if (voice_say(now, &say, 0) && voice_playing(plat_now(), &end)) brain_busy(end);
}

/* the game's lines are Emma's: she has something to say, or has said the arrival and its waypoint is still set (SPEC-9 16) */
static int want_hold(void) { return lb_has_line(LB) || lb_quiet(LB); }

/* ================================================================ one game session */
static int run_game(const char **fail)
{
    char why[200];
    int k, tries = 0;
    double now, next = 0, stop_t = 0, noline = -1;
    lb_say say;
    *fail = NULL;
    k = wait_ready();
    if (k == 1) return NEXT_STOP;
    if (k == 2) { *fail = "Emma stopped: this game version is not supported"; return NEXT_EXIT; }
    while ((k = voice_arm(why, sizeof why)) == ARM_LATER) {
        logf_("arm: %s, trying again", why);
        if (++tries > 12) { *fail = "Emma stopped: the game's sound memory was not found"; return NEXT_EXIT; }
        if (wait_s(5)) return NEXT_STOP;
    }
    if (k == ARM_REFUSED) { logf_("arm refused: %s", why); *fail = "Emma: restart the game first"; return NEXT_EXIT; }
    busy_until = 0; foot_t = -1;
    for (;;) {
        double end;
        int line;
        now = plat_now();
        log_tick(now);
        if (!stop_t && poll_stop()) stop_t = now;
        line = want_hold();
        voice_poll(now, line, stop_t != 0);
        if (voice_halt()) return NEXT_EXIT;
        if (stop_t && (voice_stalled() || !(voice_playing(now, NULL) || voice_ducking()) || now - stop_t > STOP_CLIP_S)) return NEXT_STOP;
        if (voice_stalled()) { next = 0; plat_sleep(voice_sleep()); continue; }
        if (!stop_t) {
            if (voice_wants_replay()) {
                if (lb_replay(LB, r3(now - S.t0), &say)) {
                    if (voice_say(now, &say, 1) && voice_playing(plat_now(), &end)) brain_busy(end);
                } else { voice_no_replay(); call_flush(); }
            }
            if (now >= next) {
                next = next + TICK_S > now ? next + TICK_S : now + TICK_S;
                brain_tick(now);
                line = want_hold();
                if (line || voice_mode(now) == LB_PAUSED) noline = -1; else if (noline < 0) noline = now;
            }
            if (voice_holding() && !voice_playing(now, NULL)) {
                if (lb_quiet(LB)) {                                /* the line stays held; not for good when the player walks away. The next one is held again */
                    if (foot_t >= 0 && now - foot_t > QUIET_FOOT_S) voice_release(now, "on foot after the arrival");
                } else if (lb_finished(LB)) voice_release(now, "destination reached or cleared");
                else if (lb_noline_s(LB) > NOLINE_VEH_S) voice_release(now, "no line for 10 s");
                else if (noline >= 0 && now - noline > NOLINE_S) voice_release(now, "no line for 30 s");
            }
        }
        plat_sleep(voice_sleep());
    }
}

/* after a trip on the pause word alone: a full restore, then the same as loading Emma again. At most 3 in 10 minutes */
static int may_restart(double now)
{
    static double at[3];
    static int n;
    if (n >= 3 && now - at[n % 3] < 600) return 0;
    at[n++ % 3] = now;
    return 1;
}

/* returns NEXT_*; *okp = 0 when the game could not be restored */
static int session(int *okp)
{
    static const char *fail;
    static int next;
    static char msg[300];
    *okp = 1;
    voice_reset();
    rd_reset();
    j_on = 1;
    if (!setjmp(J)) {
        next = run_game(&fail);
        j_on = 0;
        if (next == NEXT_STOP || voice_armed() || fail) {
            if (voice_halt()) logf_("stopping: %s", voice_halt());
            *okp = !voice_armed() || voice_restore();
            if ((!*okp || voice_halt()) && next != NEXT_STOP && game_gone() == 1) {   /* a closing game can first look like a bad trip */
                logf_("the game is gone: nothing to restore");
                *okp = 1;
                dbg_close(&S.c);
                return NEXT_WAIT;
            }
            if (*okp && next == NEXT_EXIT && !stopping && voice_halt_soft() && may_restart(plat_now())) {
                logf_("restored cleanly after a change of the pause word alone: starting over");
                popup("Emma is starting over");
                dbg_close(&S.c);
                return NEXT_WAIT;
            }
            if (!*okp) popup("Emma: close and restart the game");
            if (*okp && voice_halt()) { snprintf(msg, sizeof msg, "Emma stopped: %s", voice_halt()); popup(msg); }
            else if (*okp && fail) popup(fail);
        }
        dbg_close(&S.c);
        return next;
    }
    /* ---- an error */
    logf_("ERROR %s: %s", err_kind == X_CONN ? "connection" : err_kind == X_STALL ? "stall" : err_kind == X_REFUSE ? "arm" : "fatal", err_msg);
    dbg_close(&S.c);
    if (err_kind != X_STALL) {
        int g = game_gone();
        if (g == 1) { logf_("the game is gone: nothing to restore"); call_flush(); return NEXT_WAIT; }
        if (g < 0) {
            logf_("ps5debug does not answer any more");
            popup(voice_armed() ? "Emma: close and restart the game" : "Emma: start ps5debug first");
            *okp = !voice_armed();
            return NEXT_EXIT;
        }
    }
    if (err_kind == X_CONN && !voice_touched() && ++conn_fail_total < 30) {      /* nothing was written: just start over */
        plat_sleep(2);
        return NEXT_WAIT;
    }
    if (voice_armed() && !voice_restore()) {
        if (game_gone() == 1) { logf_("the game went away during the restore"); return NEXT_WAIT; }
        popup("Emma: close and restart the game");
        *okp = 0;
        return NEXT_EXIT;
    }
    if (err_kind == X_STALL) { logf_("restored after the stall: waiting for the game again"); return stopping ? NEXT_STOP : NEXT_WAIT; }
    if (err_kind == X_REFUSE) snprintf(msg, sizeof msg, "Emma: restart the game first");
    else snprintf(msg, sizeof msg, "Emma stopped: %s", err_msg);
    popup(msg);
    return NEXT_EXIT;
}

/* ================================================================ */
static int brain_start(void *graph, size_t glen)                /* 1 ok; the brain keeps the graph */
{
    LB = lb_new(graph, glen, brain_log, NULL);
    if (LB) popup("Emma is on");
    else popup("Emma stopped: the map file cannot be used");
    return LB != NULL;
}

static void *data_load(const char *name, const char *sha, size_t *len)    /* NULL = missing or not the right one */
{
    char p[480], hex[65];
    void *g;
    snprintf(p, sizeof p, "%s/%s", plat_dir(), name);
    if (!(g = read_file(p, len))) { logf_("no %s yet: cannot read %s", name, p); return NULL; }
    sha256(g, *len, hex);
    if (!strcmp(hex, sha)) return g;
    logf_("%s sha256 %s, expected %s: it will be built again", name, hex, sha);
    free(g);
    return NULL;
}
/* over a temporary file, read back before the rename; 0 = saved */
static int data_save(const char *name, const void *g, size_t n, char *why, size_t cap)
{
    char tmp[480], p[480];
    void *back;
    size_t bn = 0;
    int same;
    snprintf(p, sizeof p, "%s/%s", plat_dir(), name);
    snprintf(tmp, sizeof tmp, "%s/%s.tmp", plat_dir(), name);
    if (mapgen_write(tmp, g, n, why, cap)) return -1;
    back = read_file(tmp, &bn);
    same = back && bn == n && !memcmp(back, g, n);
    free(back);
    if (!same) snprintf(why, cap, "%s: read-back mismatch", tmp);
    else if (rename(tmp, p)) snprintf(why, cap, "rename to %s: %s", p, strerror(errno));
    else return 0;
    unlink(tmp);
    return -1;
}

/* SPEC-9 14: which business and which place of the map is where, for the arrival line. Never needed: without it Emma says the general line. */
static int biz_ready;
static void biz_use(void *d, size_t n)                          /* the brain keeps d */
{
    if (lb_business(LB, d, n)) { logf_("businesses: the brain does not take the table"); free(d); return; }
    biz_ready = 1;
    logf_("businesses: ready");
}
static int biz_build(void)                                      /* the game runs, nothing in it has been touched. NEXT_STOP or NEXT_WAIT = go on */
{
    static int tries;
    char hex[65], why[600];
    void *d;
    size_t n;
    mapgen_t info;
    double t0 = plat_now();
    int r;
    if (tries++ >= BIZ_TRIES) return NEXT_WAIT;
    r = bizgen_build(plat_gamedir(), poll_stop, &d, &n, &info);
    if (r == MG_STOP) return NEXT_STOP;
    if (r) { logf_("businesses: %s; arrivals without names", info.why); return NEXT_WAIT; }
    sha256(d, n, hex);
    logf_("businesses: %u, %u icons, %u of them matched, %u outlines, from %zu bytes in %.2f s, %zu bytes of memory, sha256 %s", info.nodes, info.links, info.names, info.places,
          info.bytes_read, plat_now() - t0, info.peak, hex);
    if (strcmp(hex, BIZ_SHA)) { logf_("businesses: expected %s; arrivals without names", BIZ_SHA); free(d); return NEXT_WAIT; }
    if (data_save("businesses.bin", d, n, why, sizeof why)) logf_("businesses: not saved: %s", why);
    biz_use(d, n);
    return NEXT_WAIT;
}

/* SPEC-9 10: the game runs, nothing in it has been touched yet. Builds and saves the map from the game's files, starts the brain.
 * NEXT_WAIT with LB still NULL = try again */
static int map_build(void)
{
    static int tries;
    char hex[65], why[600];
    void *g;
    size_t n;
    mapgen_t info;
    double t0 = plat_now();
    int r = mapgen_build(plat_gamedir(), poll_stop, &g, &n, &info);
    if (r == MG_STOP) return NEXT_STOP;
    if (r == MG_IO && ++tries < MAP_TRIES) {
        logf_("map: %s, trying again", info.why);
        return wait_s(5) ? NEXT_STOP : NEXT_WAIT;
    }
    if (r) logf_("map: %s", info.why);
    else {
        sha256(g, n, hex);
        logf_("map: %u nodes, %u links, %u names from %zu bytes in %.2f s, %zu bytes of memory, sha256 %s", info.nodes, info.links, info.names,
              info.bytes_read, plat_now() - t0, info.peak, hex);
        if (strcmp(hex, GRAPH_SHA)) { free(g); r = MG_FORMAT; }
    }
    if (r) {
        popup(r == MG_IO ? "Emma stopped: the game's map files could not be read" : "Emma stopped: the map could not be built from this game version");
        return NEXT_EXIT;
    }
    if (data_save("navgraph.bin", g, n, why, sizeof why)) {
        free(g);
        logf_("map: %s", why);
        popup("Emma stopped: the map file could not be saved");
        return NEXT_EXIT;
    }
    popup("Emma: map data built");
    return brain_start(g, n) ? NEXT_WAIT : NEXT_EXIT;
}

int main(void)
{
    struct sigaction sa;
    char p[480];
    void *graph, *biz;
    size_t glen, blen;
    int k, ok = 1, next;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
    S.t0 = plat_now();
    S.c.fd = -1;
    S.c.dead = 1;
    k = ctl_listen();
    if (k == 1) {
        k = ctl_stop_other();
        if (k == 0) popup("Emma is off");
        else if (k < 0) popup("Emma: the running copy does not answer");
        return k == 0 ? 0 : 3;                                   /* 1 = it has already shown its own message */
    }
    log_open(plat_dir());
    logf_("gta6gps-emma, built " BUILD_ID ", control port %d%s", plat_ctrl_port(), k < 0 ? " NOT open" : "");
    if (k < 0) { popup("Emma stopped: control port not available"); return 2; }
    stop_file(p, sizeof p);
    unlink(p);
    settings_read();
    snprintf(p, sizeof p, "%s/emma.pack", plat_dir());
    if (pack_open(p, PACK_INDEX_SHA)) {
        popup(access(p, F_OK) ? "Emma stopped: emma.pack is missing"
                               : "Emma stopped: emma.pack is damaged or from another version, use the one that came with this version");
        log_close();
        return 2;
    }
    if ((graph = data_load("navgraph.bin", GRAPH_SHA, &glen))) {
        if (!brain_start(graph, glen)) { log_close(); return 2; }
    } else {
        popup("Emma: open GTA VI so she can build the map");
        told_waiting = 1;                                       /* that says it all */
    }
    for (;;) {
        next = wait_game();
        if (next == NEXT_WAIT && !LB) {
            next = map_build();
            if (next == NEXT_WAIT && !LB) continue;
        }
        if (next == NEXT_WAIT && !biz_ready) {
            if ((biz = data_load("businesses.bin", BIZ_SHA, &blen))) biz_use(biz, blen);
            else next = biz_build();
        }
        if (next == NEXT_WAIT) {
            next = session(&ok);
            call_flush();
        }
        if (next != NEXT_WAIT) break;
        told_ready = 0;
        lb_reset(LB);
        logf_("back to waiting for the game");
        if (wait_s(2)) { next = NEXT_STOP; break; }             /* a closing game can still be named as the one in front */
    }
    if (next == NEXT_STOP && ok && ctl_client < 0) popup("Emma is off");   /* else the second start shows it */
    logf_("exit (%s)", next == NEXT_STOP ? "stopped" : "error");
    log_close();
    if (ctl_client >= 0) {
        const char *a = ok ? "ok\n" : "fail\n";
        if (send(ctl_client, a, strlen(a), 0) < 0) popup("Emma is off");
        close(ctl_client);
    }
    return next == NEXT_STOP && ok ? 0 : 1;
}
