/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* emma.h -- shared declarations of the stage 9 host (SPEC-9). C99, one thread, big buffers static (small PS5 stacks). */
#ifndef EMMA_H
#define EMMA_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "linebrain.h"

/* ---------------------------------------------------------------- game constants (stage7d_probe.py, nav8.py) */
#define TITLE_ID   "PPSA38500"
#define APP_VER    "01.002.001"
#define PROC_NAME  "eboot.bin"
#define BASE       0x400000ULL
#define VT         (BASE + 0xA395598ULL)
#define GENF       (BASE + 0x6049F0ULL)
#define CENS       (BASE + 0xE7C6E00ULL)
#define AUDG_H     (BASE + 0xE7BB860ULL)
#define SWAP_VER   0x50415753u
#define SWPC       0x43505753u
#define HOLD       0x444C4F48u
#define CODE_SZ    0x4000u
#define CAVE_OFF   0x1000u
#define NONCE_OFF  (CODE_SZ - 16u)
#define TAB_SZ     0x10000u
#define RING_SZ    0x210000u
#define PCM_FLOATS (RING_SZ / 4u)
#define HALF       (PCM_FLOATS / 2u)
#define PAD        512u
#define CLIP_MAX   (HALF - PAD - 256u)
#define RATE       48000.0
#define H_RESWP    0x22A8u                  /* stage 7e cave: u64 resume_wp, u64 resume_buf */
#define H_RESBUF   0x22B0u
#define H_PLAN     0x4700u                  /* stage 10 cave, the radio drop: two plan copies of 32 bytes, u32 duck_seq, 256 counters */
#define H_DUCK     0x4740u
#define H_DCNT     0x4800u
#define PLAN_LEN   32u
#define PLAN_FADE  375u                     /* the cave's limits: down, up 1..375 ticks; down <= t1 - t0 <= 3000; gains 0.0625..1 */
#define PLAN_MAX   3000u
#define PLAN_GMIN  0.0625f

/* ---------------------------------------------------------------- little-endian helpers */
static inline uint16_t r16(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t r32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t r64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline float    rf(const void *p)  { float v; memcpy(&v, p, 4); return v; }

/* ---------------------------------------------------------------- platform (plat_ps5.c / plat_linux.c) */
const char *plat_host(void);
int         plat_port(void);
int         plat_ctrl_port(void);
const char *plat_dir(void);
const char *plat_gamedir(void);             /* the installed game's files, read-only */
void        plat_notify(const char *msg);
double      plat_now(void);                 /* monotonic seconds */
double      plat_wall(void);
void        plat_sleep(double s);
int         plat_stdout(void);              /* 1 = log lines also go to stdout */

/* ---------------------------------------------------------------- ps5debug client (ps5dbg.c)
 * Every call returns 0 or -1. After any -1 the connection is dead and is never used again. */
typedef struct { int fd; int dead; char err[160]; } dbg_t;
typedef struct { char name[33]; uint64_t start, end; uint32_t prot; } dmap_t;
typedef struct { dmap_t *v; int n, cap; } maps_t;
typedef struct { int pid; char title[17], name[41], ver[17]; } fg_t;

int  dbg_open(dbg_t *c, const char *host, int port, double timeout);
void dbg_close(dbg_t *c);
int  dbg_foreground(dbg_t *c, fg_t *out);
int  dbg_has_pid(dbg_t *c, int pid, int *present);
int  dbg_maps(dbg_t *c, int pid, maps_t *m);
int  dbg_read(dbg_t *c, int pid, uint64_t addr, void *buf, size_t n);
int  dbg_alloc(dbg_t *c, int pid, uint32_t len, uint64_t *addr);
/* The ONLY function that writes to the game. The range gate runs first; a refusal is -1 with gate.refused counted and
 * nothing sent. */
int  dbg_write(dbg_t *c, int pid, uint64_t addr, const void *data, size_t n);
typedef struct { uint64_t code, state, ring; int live; unsigned refused; unsigned long writes; char last[120];
                 uint64_t res_wp, res_buf;      /* the only non-zero values the resume words may get; 0 = closed (voice.c rearm) */
                 uint32_t duck;                 /* the last duck_seq sent, 0 = off: its low bit names the plan copy in use */
                 int plan_ok[2];                /* this copy holds a checked plan that was written since the last duck_seq */
} gate_t;
extern gate_t gate;                         /* live = a non-zero ver may be in the game: only the hold protocol's writes pass */

/* ---------------------------------------------------------------- errors: one longjmp target per game session (main.c) */
enum { X_CONN = 1, X_FATAL, X_REFUSE, X_STALL };
void die(int kind, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));

/* ---------------------------------------------------------------- the live session */
typedef struct {
    dbg_t c;                                /* the game connection of the session */
    int   pid;
    maps_t maps;                            /* latest map list */
    double t0;                              /* plat_now() at program start: every logged t */
} sess_t;
extern sess_t S;

/* throwing wrappers on S.c */
void xread(uint64_t addr, void *buf, size_t n);
uint32_t xr32(uint64_t addr);
uint64_t xr64(uint64_t addr);
void xmaps(void);
void xwrite(uint64_t addr, const void *data, size_t n);
void wverify(uint64_t addr, const void *data, size_t n, const char *what);
const dmap_t *covering(uint64_t addr, uint64_t n);

/* ---------------------------------------------------------------- reads (reads.c) */
void rd_reset(void);
int  rd_signatures(char *why, size_t n);                      /* 0 = all signatures ok */
const char *rd_ped(double t, double wall, lb_row *row);       /* NULL or the skip reason; fills the waypoint too */
const char *rd_wp_status(void);                               /* nav8's wp_status text of the last rd_ped */
void rd_line(double t, lb_reading *r);                        /* the slot reads; r->why on refusal */
void rd_no_ped(lb_reading *r);
extern unsigned rd_refused;
void sha256(const void *data, size_t n, char hex[65]);
void *read_file(const char *path, size_t *len);

/* ---------------------------------------------------------------- voice (voice.c): pack, arm, hold, say, restore */
int  pack_open(const char *path, const char *index_sha);      /* 0 ok */
void voice_reset(void);                                       /* a new game session */
enum { ARM_OK = 0, ARM_REFUSED, ARM_LATER };
int  voice_arm(char *why, size_t n);
int  voice_armed(void);
int  voice_touched(void);                                     /* something was written into this game session */
void voice_poll(double now, int want_hold, int stopping);     /* one iteration of the hold loop */
double voice_sleep(void);
int  voice_mode(double now);                                  /* LB_* for the next brain tick */
void voice_told_claimed(void);
int  voice_say(double now, const lb_say *say, int replay);    /* 1 = uploaded, will be said */
int  voice_wants_replay(void);
void voice_no_replay(void);
int  voice_playing(double now, double *end);                  /* a clip is playing / pending; *end = its real end */
int  voice_holding(void);
void voice_release(double now, const char *reason);           /* host release once nothing plays and no menu is open */
int  voice_stalled(void);
const char *voice_halt(void);                                 /* not NULL: clean stop, the reason */
int  voice_halt_soft(void);                                  /* ... and after a clean restore Emma may start over by herself */
int  voice_ducking(void);                                     /* the radio is lowered or on its way back */
void voice_radio_drop(int db);                                /* 0 = off, 6, 12, 18; from the next say on */
int  voice_restore(void);                                     /* 1 = restored and verified; never throws */
/* main.c: what became of the last say */
void on_said(uint32_t seq, double said_t);
void on_served(uint32_t seq, int served, int cut);
void on_first_claim(void);

/* ---------------------------------------------------------------- logs (log.c): never fail the program */
int  log_open(const char *dir);
void log_close(void);
void log_tick(double now);                                    /* flush every second */
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
enum { LF_TICKS, LF_LINES, LF_CALLS, LF_HOLDS, LF_N };
void log_line(int file, const char *line);
size_t json_str(char *out, size_t cap, const char *s);        /* quoted and escaped */
#endif
