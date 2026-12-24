/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* voice.c -- stage7d_probe.py (973b0143) in C: arenas, arming, the hold loop, say, mute rules, re-arm, restore.
 * The cave is stage 10: 7d + a held line may be claimed again in its middle (7e, SPEC-9 section 13) + the radio drop while Emma
 * speaks (../stage10/SPEC-10-duck.md).
 * Differences from the probe: SPEC-9 section 5 (whole-drive hold). Every write goes through dbg_write (range gate). */
#include "emma.h"
#define EMBED_BYTES
#include "embed.h"                       /* CAVE5, CAVE7, ROWS (generated, sha256-checked at build time) */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>

#define TICKS_PER_S   187.5
#define HB_EVERY      1.0
#define HB_FRESH      5.0
#define ABANDON_S     2.0
#define ABANDON_TICKS 300u               /* 2 s x 187.5 x 0.8 */
#define VIRT_TICKS    8u                 /* the held player is virtual and was not called for this many mixer ticks (43 ms) */
#define GATE_TICKS    2u                 /* after the early abandon: every cave call of before is over */
#define RESUME_S      10.0               /* the resume words are cleared after this long */
#define CLEAN_START   0x800u             /* the cave's limit for a claim at the start of a line, in samples */
#define SAY_MARGIN    0.25
#define MAX_RESAYS    2
#define RESAY_TAIL    12000u
#define H1_S          0.3
#define H1_TICKS      20u
#define PAUSED_FROZEN_S  0.1
#define PAUSED_RISING_S  0.25
#define MUTE_PAUSE_CAP_S 15.0
#define PERIODIC      0.25
#define TICK_EVERY    0.1
#define STALL_SECS    3.0
#define STALL_MAX     600.0
#define LOST_S        5.0                /* a clip not confirmed served this long after its own length: it counts as lost */
#define HOLD_MAX_TICKS 16200000u
#define DBUF_OFF      0x114
#define RATE_OFF      0xB4
#define RATE_MAX      4.0f
#define PAUSE_OFF     0x38
#define PAUSE_HALF_S  2.0                /* +0x38 byte 0 at 1 or 2 without a break for this long: not a pause on its way any more */
#define RESUME_LEFT   0x2000u            /* the cave's margin for a claim in the middle (stage10.S n4r-margin), for the log only */
#define DEC_MAX_ADVANCE (2u * 3840u)
#define MUTE_RECYCLE_GRACE_S 0.3
#define RECYCLE_GRACE_S 1.0
#define WAVEBUF_SIZE  0x41300000ULL
#define NROWS         125
#define TAB_OFF       0x3000u
#define ENT_OFF       0x100u
#define PAIRHITS_OFF  0x4200u
#define PLAYS_OFF     0x4400u
#define MUTEEND_OFF   0x4604u
#define MPC_OFF       0x4608u
#define PSEEN_OFF     0x460Cu
#define O_BUFLO       0x80u
#define O_BUFHI       0x88u
#define O_LIM         0x90u
/* the radio drop, SPEC-10 4. 1 mixer tick = 256 samples = 5.33 ms */
#define DUCK_LEAD     (19u * 256u)       /* silence in front of a clip while the radio goes down: 101 ms */
#define DUCK_DOWN     19u                /* 101 ms */
#define DUCK_STAY     131u               /* 0.7 s after the last sample */
#define DUCK_UP       94u                /* 0.5 s */
#define DUCK_SOON     2u                 /* a plan starts this many ticks after it is made: it is in the game by then */
enum { H_STATE = 0x2200, H_RBY = 0x2204, H_RFIELD = 0x2208, H_WP = 0x2210, H_MAX = 0x221C, H_REL = 0x2220, H_SEQ = 0x2224,
       H_SEEN = 0x222C, H_POS = 0x2230, H_CALLS = 0x2238, H_BLOCKS = 0x223C, H_MDONE = 0x2240, H_MBLK = 0x2244,
       H_REFUSED = 0x2254, I_OBJ = 0x2260, I_40 = 0x2284, I_SLOT = 0x2288, I_IDC = 0x228C, HB_SEQ = 0x2290 };
#define HB_LEN 0xA8
#define PLAYER_LEN 0x2F0
#define DEC_LEN 0x100

static const char *const STATE_N[5] = { "IDLE", "CLAIMING", "HELD", "MUTING", "DONE" };
static const char *const RBY_N[7] = { "-", "host release", "absolute cap", "call cap", "identity change", "AUDG/OUTG missing", "heartbeat lost" };
static const char *const FIELD_N[12] = { "-", "slot", "+0x60 decoder", "+0x80 buffer", "+0xD0", "+0x68", "+0x24", "+0x40",
                                         "+0x00 vtable", "+0x118 bit 0", "+0x78", "clip pair" };
static const char *const MEND_N[11] = { "-", "line ended", "slot >= 4096", "slot changed", "+0x80 buffer changed", "+0xD0 changed (pause?)",
                                        "+0x60 changed", "row id out of range", "length pair changed", "replay guard", "slot changed while paused" };
static const char *nm(const char *const *t, unsigned n, unsigned i) { return i < n ? t[i] : "?"; }
#define STN(i) nm(STATE_N, 5, i)
#define RBN(i) nm(RBY_N, 7, i)
#define FDN(i) nm(FIELD_N, 12, i)
#define ULL(x) ((unsigned long long)(x))

/* ================================================================ the audio pack (SPEC-9 6) */
typedef struct { char id[97]; uint32_t frames; uint64_t off; } clip_t;
static clip_t *clips;
static int nclips, pack_fd = -1;
static int16_t pcm16[CLIP_MAX];
static float   blob[CLIP_MAX + PAD];
static uint32_t blob_frames, blob_lead;
static int drop_db;                      /* the setting radio_drop, 0 = off: no lead, no write, as before stage 10 */

int pack_open(const char *path, const char *index_sha)
{
    uint8_t h[16];
    uint8_t *ix;
    char hex[65];
    uint32_t i, n;
    size_t len;
    off_t end;
    pack_fd = open(path, O_RDONLY);
    if (pack_fd < 0) { logf_("pack: cannot open %s", path); return -1; }
    if (pread(pack_fd, h, 16, 0) != 16 || memcmp(h, "EMP9", 4) || r32(h + 4) != 1 || r32(h + 12) != 48000) { logf_("pack: bad header"); return -1; }
    n = r32(h + 8);
    if (n == 0 || n > 100000) { logf_("pack: bad clip count %u", n); return -1; }
    len = 16 + (size_t)n * 108;
    ix = malloc(len);
    clips = calloc(n, sizeof *clips);
    if (!ix || !clips) { logf_("pack: out of memory"); return -1; }
    if (pread(pack_fd, ix, len, 0) != (ssize_t)len) { logf_("pack: short index"); return -1; }
    sha256(ix, len, hex);
    if (strcmp(hex, index_sha)) { logf_("pack: index sha256 %s, expected %s", hex, index_sha); return -1; }
    end = lseek(pack_fd, 0, SEEK_END);
    for (i = 0; i < n; i++) {
        const uint8_t *e = ix + 16 + (size_t)i * 108;
        memcpy(clips[i].id, e, 96);
        clips[i].frames = r32(e + 96);
        clips[i].off = r64(e + 100);
        if (clips[i].frames == 0 || clips[i].frames > CLIP_MAX || clips[i].off < len
            || clips[i].off + 2ULL * clips[i].frames > (uint64_t)end || (i && strcmp(clips[i - 1].id, clips[i].id) >= 0)) {
            logf_("pack: clip %u (%s) is bad or the file is short", i, clips[i].id); return -1;
        }
    }
    free(ix);
    nclips = (int)n;
    logf_("pack: %d clips, index sha256 ok", nclips);
    return 0;
}

static const clip_t *clip_find(const char *id)
{
    int a = 0, b = nclips - 1;
    while (a <= b) {
        int m = (a + b) / 2, k = strcmp(id, clips[m].id);
        if (!k) return &clips[m];
        if (k < 0) b = m - 1; else a = m + 1;
    }
    return NULL;
}

/* the clips of one say joined with 60 ms of silence, as float, with PAD zero frames behind: 0 = blob is ready.
 * With the radio drop on, DUCK_LEAD zero frames come first (fewer if the clips would not fit otherwise) */
static int clip_join(const lb_say *s)
{
    uint32_t n = 0, i;
    int k;
    if (s->nclip < 1 || s->nclip > 3) { logf_("say %u: %d clips", s->seq, s->nclip); return -1; }
    blob_lead = 0;
    if (drop_db) {
        for (k = 0; k < s->nclip; k++) {
            const clip_t *c = s->clip[k] ? clip_find(s->clip[k]) : NULL;
            if (c) blob_lead += c->frames + (k ? 2880 : 0);        /* a missing clip is reported below */
        }
        blob_lead = blob_lead + DUCK_LEAD <= CLIP_MAX ? DUCK_LEAD : blob_lead < CLIP_MAX ? CLIP_MAX - blob_lead : 0;
        if (blob_lead != DUCK_LEAD) logf_("say %u: a long call, only %u samples of lead", s->seq, blob_lead);
        memset(blob, 0, blob_lead * sizeof(float));
        n = blob_lead;
    }
    for (k = 0; k < s->nclip; k++) {
        const clip_t *c = s->clip[k] ? clip_find(s->clip[k]) : NULL;
        uint32_t gap = k ? 2880 : 0;
        size_t want, got = 0;
        if (!c) { logf_("say %u: clip %s is not in the pack", s->seq, s->clip[k] ? s->clip[k] : "(null)"); return -1; }
        if (n + gap + c->frames > CLIP_MAX) { logf_("say %u: joined clip too long", s->seq); return -1; }
        for (i = 0; i < gap; i++) blob[n++] = 0.0f;
        want = 2 * (size_t)c->frames;
        while (got < want) {
            ssize_t r = pread(pack_fd, (uint8_t *)pcm16 + got, want - got, (off_t)(c->off + got));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { logf_("say %u: cannot read the pack", s->seq); return -1; }
            got += (size_t)r;
        }
        for (i = 0; i < c->frames; i++) {
            float v = (float)pcm16[i] / 32768.0f;
            if (v > 0.85f || v < -0.85f) { logf_("say %u: sample outside +-0.85", s->seq); return -1; }
            blob[n++] = v;
        }
    }
    memset(blob + n, 0, PAD * sizeof(float));
    blob_frames = n;
    return 0;
}

/* ================================================================ session state */
typedef struct {
    int active, done;                    /* a say was written; it ended (served / lost / cut) */
    uint32_t say, seq, ln, lead;         /* the brain's seq, our say_seq, frames, the silent ones of them in front */
    int slot, taken, cut, have_cut, menu_late, saw_lt, ge, ge_nolt, ready;
    uint32_t cut_pos, pos;
    double t_write, t_taken, unp;
} pass_t;

typedef struct {
    int on, n, seen_state, setup_done, have_p, have_d, rel_sent, tripwire, recycle, bad_trip, reclassified, abandoned, complete;
    int paused, half_logged, prestaged, told, says, resays, taken_n, abandon_state;
    uint32_t row, last38, rby, rfield, abandon_ticks;
    const char *rel_reason;
    uint64_t wp, obj;
    uint8_t snap_p[PLAYER_LEN], snap_d[DEC_LEN];
    double half_s;                       /* how long the pause byte has been 1 or 2 without a break */
    double t_claim, last_it, unpause_t, th_unp, rel_write_t, released_at, say_first_t;
    int have_dec_trip; double dec_trip_t;
    int pause_trip;                      /* the trip was a change of +0x38 (the pause word) and of nothing else */
    int p38_logged; uint32_t p38;        /* its values after the release, for the log */
    int have_calls; uint32_t calls, calls_tick; int calls_tick_ok; double calls_t;
    int virt, early; uint32_t virt_tk, virt_calls, gate_tk;   /* 7e: virtual since this tick; abandoned early at gate_tk */
    uint32_t pos0;                       /* the line's position at the claim, in samples */
    unsigned long diffs;
    float last_rate;
    /* muting */
    int have_mblk, have_mpc, have_mbprev, have_rise, have_seg, mpc_any, paused_resumed, chg_logged, h1_have_tk, mblk_tick_ok;
    uint32_t mblk, mblk_tick, mpc_prev, mb_prev, h1_prev_tk, h1_tk;
    double mblk_t, mute_last, mute_unp, mps, mps_unp, mpc_rise_t, seg_start, pz_unp, mb_adv_t, h1_s;
} hold_t;

static struct {
    int armed, touched;
    uint64_t code, state, ring, buf_lo, buf_hi;
    uint8_t nonce[16];
    uint32_t mode;                       /* the ver we believe is in the game */
    int waiting, pre_released, claimed_once, nholds, streak, lost_row;
    uint32_t hb_n, say_n, lims[2];
    int last_slot;                       /* the slot of the last say, -1 = none */
    char slot_key[2][400];               /* the clip ids each slot holds completely */
    double hb_t, last_tick_read, last_tick_t, next_periodic, last_done, stall_t;
    int tk_ok, last_tick_ok; uint32_t tk, last_tick;
    int stalled;
    uint32_t claimed_n[128], unc_n[128];
    int have_cnt; uint32_t rej_prev[10];
    int staged; uint32_t staged_say, staged_ln, staged_lead; int staged_slot, staged_replay; char staged_text[256];
    int want_replay, nreplay;
    char halt[200];
    int soft;                            /* the halt may be followed by a full restore and a new start */
    uint64_t res_wp, res_buf; double res_t;   /* the resume words we wrote last and have not seen cleared (0 = zero in the game) */
    uint32_t res_ref, res_row;           /* the cave's refusals when they were written, and the row they are for */
    int res_told;                        /* a refusal since then is in the log */
    uint32_t dseq;                       /* duck_seq as we wrote it last, 0 = off */
    uint32_t dn;                         /* the last one used: the next is dn + 1, so the two plan copies take turns */
    uint8_t plan[2][PLAN_LEN];           /* what we wrote into the two copies */
    int plan_fly;                        /* 1 + the copy being written: unknown content if the write fails */
    uint32_t dcnt[256];                  /* the cave's radio counters at the last log line */
} V;
static hold_t C;                         /* the hold in progress (C.on) */
static pass_t P;                         /* the last say of the hold in progress */
static uint8_t mirror[RING_SZ];          /* what we wrote into the PCM arena */
static uint32_t fly_off, fly_len;         /* the PCM chunk / clip length being written: unknown content if the write fails */
static int fly_lim = -1;
static uint8_t zero64k[0x10000];
static uint8_t hb[HB_LEN];               /* the hold block of this iteration */
#define H(off) r32(hb + ((off) - 0x2200))
#define HQ(off) r64(hb + ((off) - 0x2200))

int voice_armed(void) { return V.armed; }
int voice_touched(void) { return V.touched; }
int voice_holding(void) { return C.on; }
int voice_stalled(void) { return V.stalled; }
const char *voice_halt(void) { return V.halt[0] ? V.halt : NULL; }
int voice_halt_soft(void) { return V.halt[0] && V.soft; }
/* not before the menu has been closed for SAY_MARGIN: a replay in it would be cut again and use up MAX_RESAYS */
int voice_wants_replay(void)
{
    return V.want_replay && !(C.on && (C.paused || (C.unpause_t != 0 && plat_now() < C.unpause_t + SAY_MARGIN)));
}
void voice_no_replay(void) { V.want_replay = 0; logf_("the cut call is no longer valid: not said again"); }
void voice_told_claimed(void) { C.told = 1; }

void voice_reset(void)
{
    memset(&V, 0, sizeof V);
    memset(&C, 0, sizeof C);
    memset(&P, 0, sizeof P);
    memset(mirror, 0, sizeof mirror);
    V.last_slot = -1;
    fly_len = 0; fly_lim = -1;
    gate.code = gate.state = gate.ring = 0;
    gate.live = 0;
    gate.res_wp = gate.res_buf = 0;
    gate.duck = 0;
    gate.plan_ok[0] = gate.plan_ok[1] = 0;
}

static double rel(double now) { return now - S.t0; }
static uint32_t row_samples(uint32_t k) { return k < NROWS ? r32(ROWS + 0x100 + 32 * k) : 0; }
static uint32_t row_sid(uint32_t k) { return k < NROWS ? r32(ROWS + 0x100 + 32 * k + 24) : 0; }
static uint32_t row_nb(uint32_t k) { return (row_samples(k) + 255) / 256; }
static void w32(uint64_t a, uint32_t v, const char *what) { wverify(a, &v, 4, what); }

/* ================================================================ arena state file */
typedef struct { int ok, pid, complete; uint64_t code, table, ring; uint8_t nonce[16]; } arena_t;

static void arena_path(char *p, size_t n, const char *ext) { snprintf(p, n, "%s/arena.json%s", plat_dir(), ext); }

static arena_t arena_load(void)
{
    arena_t a;
    char p[480], b[512], hex[40];
    unsigned long long code, table, ring;
    size_t n;
    int i;
    FILE *f;
    memset(&a, 0, sizeof a);
    arena_path(p, sizeof p, "");
    if (!(f = fopen(p, "r"))) return a;
    n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    if (sscanf(b, "{\"pid\": %d, \"code\": %llu, \"table\": %llu, \"ring\": %llu, \"nonce\": \"%32[0-9a-f]\", \"complete\": %d}",
               &a.pid, &code, &table, &ring, hex, &a.complete) != 6 || strlen(hex) != 32) return a;
    a.code = code; a.table = table; a.ring = ring;
    for (i = 0; i < 16; i++) { unsigned v; if (sscanf(hex + 2 * i, "%2x", &v) != 1) return a; a.nonce[i] = (uint8_t)v; }
    a.ok = 1;
    return a;
}

static int arena_save(int pid, uint64_t code, uint64_t table, uint64_t ring, const uint8_t *nonce, int complete)
{
    char p[480], q[480], hex[33];
    int i, ok;
    FILE *f;
    for (i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", nonce[i]);
    arena_path(p, sizeof p, ".tmp");
    arena_path(q, sizeof q, "");
    if (!(f = fopen(p, "w"))) return -1;
    ok = fprintf(f, "{\"pid\": %d, \"code\": %llu, \"table\": %llu, \"ring\": %llu, \"nonce\": \"%s\", \"complete\": %d}\n",
                 pid, ULL(code), ULL(table), ULL(ring), hex, complete) > 0;
    if (fflush(f)) ok = 0;
    fsync(fileno(f));
    if (fclose(f)) ok = 0;
    if (!ok || rename(p, q)) return -1;
    return 0;
}

static void arena_must_save(uint64_t code, uint64_t table, uint64_t ring, int complete)
{
    if (arena_save(S.pid, code, table, ring, V.nonce, complete)) die(X_FATAL, "cannot write arena.json (disk full?)");
}

/* ================================================================ arming (probe lines 415-575) */
static const char *code_guard(uint64_t code)
{
    const dmap_t *m = covering(code, CODE_SZ);
    return !m || !(m->prot & 4) ? "code arena is not inside one executable mapping" : NULL;
}
static int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }
static const char *rw_guard(uint64_t a, uint64_t n, uint64_t align, uint64_t o1, uint64_t n1, uint64_t o2, uint64_t n2)
{
    const dmap_t *m = covering(a, n);
    if (!m) return "arena is not inside one mapping";
    if ((m->prot & 3) != 3) return "arena is not R+W";
    if (!a || (a & (align - 1))) return "arena is not aligned";
    if (n1 && overlap(a, n, o1, n1)) return "arenas overlap";
    if (n2 && overlap(a, n, o2, n2)) return "arenas overlap";
    return NULL;
}
static int nonce_matches(uint64_t code, const uint8_t *nonce)
{
    uint8_t b[16];
    const dmap_t *m = covering(code, CODE_SZ);
    if (!m || !(m->prot & 1)) return 0;
    xread(code + NONCE_OFF, b, 16);
    return !memcmp(b, nonce, 16);
}
static int random_bytes(uint8_t *p, size_t n)
{
    int f = open("/dev/urandom", O_RDONLY), ok;
    if (f < 0) return -1;
    ok = read(f, p, n) == (ssize_t)n;
    close(f);
    return ok ? 0 : -1;
}

static int restore_core(int post_check);

/* our own hook left behind by a program that died: 0 = restored (go on with REUSE), else ARM_REFUSED */
static int leftovers(const arena_t *a, char *why, size_t n)
{
    uint8_t cens[0x20], b[sizeof CAVE7];
    uint32_t hb0;
    double t;
    if (!a->ok || a->pid != S.pid || !a->complete || xr64(VT) != a->code + CAVE_OFF || !nonce_matches(a->code, a->nonce)) {
        snprintf(why, n, "the game is already hooked by something else"); return ARM_REFUSED;
    }
    xread(CENS, cens, sizeof cens);
    xread(a->code + CAVE_OFF, b, sizeof b);
    if (r64(cens) != a->ring || r64(cens + 8) != a->table || memcmp(b, CAVE7, sizeof b)) {
        snprintf(why, n, "leftover memory does not match"); return ARM_REFUSED;
    }
    hb0 = xr32(a->table + HB_SEQ);
    logf_("own leftovers found: watching the heartbeat for 3 s");
    for (t = plat_now(); plat_now() - t < 3.0; plat_sleep(0.1))
        if (xr32(a->table + HB_SEQ) != hb0) { snprintf(why, n, "another copy is running"); return ARM_REFUSED; }
    V.code = gate.code = a->code; V.state = gate.state = a->table; V.ring = gate.ring = a->ring;
    memcpy(V.nonce, a->nonce, 16);
    V.mode = r32(cens + 0x10);
    gate.live = V.mode != 0;
    V.armed = V.touched = 1;
    if (!restore_core(0)) die(X_FATAL, "cannot remove the leftover hook");
    V.armed = 0;
    logf_("own leftovers removed");
    plat_sleep(1.0);
    return 0;
}

int voice_arm(char *why, size_t n)
{
    uint8_t c0[0x20], b[0x40];
    static const uint8_t z32[0x20];
    arena_t a = arena_load();
    const char *e;
    uint64_t slot, x;
    uint32_t i, off, v;
    int cand = 0;
    if (!V.touched) V.last_slot = -1;
    slot = xr64(VT);
    logf_("arm: vtable slot %#llx (%s)", ULL(slot), slot == GENF ? "original" : "NOT the original");
    xmaps();
    if (slot != GENF && leftovers(&a, why, n)) return ARM_REFUSED;
    if (xr64(VT) != GENF) { snprintf(why, n, "the vtable slot is not the original"); return ARM_REFUSED; }
    xread(CENS, c0, sizeof c0);
    logf_("arm: CENS +0=%#llx +8=%#llx ver=%#x", ULL(r64(c0)), ULL(r64(c0 + 8)), r32(c0 + 0x10));
    /* the wave-buffer mapping: exactly one, checked before anything is written */
    for (i = 0; i < (uint32_t)S.maps.n; i++) {
        const dmap_t *m = &S.maps.v[i];
        if (m->end - m->start == WAVEBUF_SIZE && (m->prot & 3) == 3 && !(m->prot & ~7u)) { cand++; V.buf_lo = m->start; V.buf_hi = m->end; }
    }
    if (cand != 1) { snprintf(why, n, "%d wave-buffer mappings, need 1", cand); return ARM_LATER; }
    if (memcmp(c0, z32, sizeof c0)) {                              /* ---- REUSE or REFUSE */
        uint8_t c5[sizeof CAVE5];
        why[0] = 0;
        if (!a.ok) snprintf(why, n, "no arena.json");
        else if (a.pid != S.pid) snprintf(why, n, "pid differs");
        else if (!nonce_matches(a.code, a.nonce)) snprintf(why, n, "nonce mismatch or arena unmapped");
        else if (!a.complete) snprintf(why, n, "previous run did not finish setup");
        else if (r64(c0) != a.ring || r64(c0 + 8) != a.table) snprintf(why, n, "CENS pointers differ");
        else if (r32(c0 + 0x10)) snprintf(why, n, "ver not 0");
        else if ((e = code_guard(a.code)) || (e = rw_guard(a.table, TAB_SZ, 8, a.code, CODE_SZ, 0, 0))
                 || (e = rw_guard(a.ring, RING_SZ, 16, a.code, CODE_SZ, a.table, TAB_SZ))) snprintf(why, n, "%s", e);
        else { xread(a.code, c5, sizeof c5); if (memcmp(c5, CAVE5, sizeof c5)) snprintf(why, n, "stage 5 cave bytes differ"); }
        if (why[0]) { logf_("arm: REFUSED, nothing written: %s", why); return ARM_REFUSED; }
        V.code = gate.code = a.code; V.state = gate.state = a.table; V.ring = gate.ring = a.ring;
        memcpy(V.nonce, a.nonce, 16);
        V.touched = 1;
        logf_("arm: arenas REUSED code=%#llx state=%#llx pcm=%#llx", ULL(V.code), ULL(V.state), ULL(V.ring));
    } else {                                                       /* ---- FRESH */
        uint8_t rnd[4];
        if (random_bytes(rnd, 4) || random_bytes(V.nonce, 16)) die(X_FATAL, "no random numbers");
        x = 0xA110C0DE00000000ULL | r32(rnd);
        V.touched = 1;
        logf_("arm: FRESH, session marker");
        wverify(CENS, &x, 8, "session marker");
        if (dbg_alloc(&S.c, S.pid, CODE_SZ, &x)) die(X_REFUSE, "code arena: %s", S.c.err);
        V.code = gate.code = x;
        xmaps();
        if ((e = code_guard(x))) die(X_REFUSE, "%s", e);
        wverify(V.code, CAVE5, sizeof CAVE5, "stage 5 cave");
        wverify(V.code + NONCE_OFF, V.nonce, 16, "nonce");
        arena_must_save(V.code, 0, 0, 0);
        if (dbg_alloc(&S.c, S.pid, TAB_SZ, &x)) die(X_REFUSE, "table arena: %s", S.c.err);
        V.state = x;
        xmaps();
        if ((e = rw_guard(x, TAB_SZ, 8, V.code, CODE_SZ, 0, 0))) die(X_REFUSE, "table %s", e);
        gate.state = x;
        arena_must_save(V.code, V.state, 0, 0);
        if (dbg_alloc(&S.c, S.pid, RING_SZ, &x)) die(X_REFUSE, "ring arena: %s", S.c.err);
        V.ring = x;
        xmaps();
        if ((e = rw_guard(x, RING_SZ, 16, V.code, CODE_SZ, V.state, TAB_SZ))) die(X_REFUSE, "ring %s", e);
        gate.ring = x;
        arena_must_save(V.code, V.state, V.ring, 1);
        logf_("arm: arenas code=%#llx state=%#llx pcm=%#llx", ULL(V.code), ULL(V.state), ULL(V.ring));
    }
    /* the caves, the state and the row table: only with the original vtable slot and ver == 0 */
    if (xr64(VT) != GENF) die(X_FATAL, "the vtable slot changed under us");
    if (xr32(CENS + 0x10)) die(X_FATAL, "ver is not 0 before the state is written");
    wverify(V.code + CAVE_OFF, CAVE7, sizeof CAVE7, "stage 10 cave");
    wverify(V.state, zero64k, TAB_SZ, "state zero");
    wverify(V.state + TAB_OFF, ROWS, sizeof ROWS, "row table");
    V.lims[0] = V.lims[1] = 0;
    v = 0; memcpy(b, &v, 4); memcpy(b + 8, &v, 4); memcpy(b + 4, &v, 4); v = HALF; memcpy(b + 12, &v, 4);
    wverify(V.state + O_LIM, b, 16, "clip limits");
    wverify(V.state + O_BUFLO, &V.buf_lo, 8, "buf_lo");
    wverify(V.state + O_BUFHI, &V.buf_hi, 8, "buf_hi");
    memset(mirror, 0, sizeof mirror);
    for (off = 0; off < RING_SZ; off += 0x10000) wverify(V.ring + off, mirror + off, 0x10000, "pcm zero");
    memset(b, 0, 0x20);
    memcpy(b, &V.ring, 8); memcpy(b + 8, &V.state, 8);
    wverify(CENS, b, 0x20, "CENS");
    logf_("arm: cave, state, row table and PCM written and verified; wave buffer %#llx-%#llx", ULL(V.buf_lo), ULL(V.buf_hi));
    V.armed = 1;                                                   /* set first: the restore must run even if this write fails */
    x = V.code + CAVE_OFF;
    wverify(VT, &x, 8, "vtable");
    logf_("arm: vtable -> stage 10 cave %#llx", ULL(x));
    plat_sleep(1.0);
    if (xr32(V.state)) die(X_FATAL, "the cave counted with the gate off");
    xmaps();
    V.mode = SWPC;
    w32(CENS + 0x10, SWPC, "ver=SWPC");
    w32(V.state + H_MAX, HOLD_MAX_TICKS, "hold_max_ticks");
    V.last_tick_t = plat_now();
    V.last_slot = -1;
    logf_("arm: ver=SWPC, armed");
    return ARM_OK;
}

/* ================================================================ hold loop helpers */
/* +0x38 byte 0 of the held player (console, drives 1 and 2): a menu opens 0 -> 1 -> 3 and closes 3 -> 2 -> 0, two bits set and cleared one
 * after the other. 3 = paused. 1 and 2 = a pause on its way, seen for less than 0.1 s: paused as well, so that no clip starts in it. If one
 * of them stays for PAUSE_HALF_S it is something else: then it counts as not paused, so nothing waits for its end. dt = since the last poll. */
static int pause_now(uint32_t byte0, double dt)
{
    if (byte0 != 1 && byte0 != 2) { C.half_s = 0; C.half_logged = 0; return byte0 == 3; }
    if (C.half_s < PAUSE_HALF_S) { C.half_s += dt > 0 ? dt : 0; return 1; }
    if (!C.half_logged) { C.half_logged = 1; logf_("hold #%d: pause byte %u for %.0f s: not a menu on its way, taken as not paused", C.n, byte0, PAUSE_HALF_S); }
    return 0;
}
static const char *pause_text(uint32_t byte0)
{
    static const char *const t[4] = { "menu closed", "menu opening", "menu closing", "menu open" };
    return byte0 < 4 ? t[byte0] : "?";
}
static void heartbeat(double now)
{
    V.hb_n++;
    w32(V.state + HB_SEQ, V.hb_n, "hb_seq");
    V.hb_t = now;
}
static void read_hb(void) { xread(V.state + 0x2200, hb, HB_LEN); }
static uint32_t read_hs(void) { return xr32(V.state + H_STATE); }
static int readable_now(uint64_t a, uint64_t n)
{
    const dmap_t *m = covering(a, n);
    return m && (m->prot & 1) && !(m->prot & ~7u);
}
static void halt(const char *why)
{
    if (!V.halt[0]) snprintf(V.halt, sizeof V.halt, "%s", why);
    logf_("not re-arming: %s", why);
}

typedef struct { uint16_t off[200]; int n; } diffs_t;
static void diff_words(const uint8_t *a, const uint8_t *b, int len, diffs_t *d)
{
    int o;
    d->n = 0;
    for (o = 0; o < len; o += 4)
        if (memcmp(a + o, b + o, 4)) d->off[d->n++] = (uint16_t)o;
    C.diffs += (unsigned long)d->n;
}
static void drop_tolerated(diffs_t *d)
{
    int i, k = 0;
    for (i = 0; i < d->n; i++)
        if (d->off[i] != DBUF_OFF && d->off[i] != RATE_OFF && d->off[i] != PAUSE_OFF) d->off[k++] = d->off[i];
    d->n = k;
}
/* the fields that changed when the game reused the player: +0x08 and +0x60 changed and nothing outside the set */
static int is_recycle(const diffs_t *d)
{
    static const uint16_t set[12] = { 0x08, 0x24, 0x40, 0x48, 0x50, 0x54, 0x60, 0x64, 0xA8, 0xAC, 0xB0, 0x118 };
    int i, k, a = 0, b = 0;
    for (i = 0; i < d->n; i++) {
        for (k = 0; k < 12 && set[k] != d->off[i]; k++) {}
        if (k == 12) return 0;
        a |= d->off[i] == 0x08; b |= d->off[i] == 0x60;
    }
    return a && b;
}
static const char *offs_text(const diffs_t *d)
{
    static char s[80];
    int i;
    size_t n = 0;
    s[0] = 0;
    for (i = 0; i < d->n && i < 6; i++) n += (size_t)snprintf(s + n, sizeof s - n, "%s+%#x", i ? ", " : "", d->off[i]);
    return s;
}

/* ---------------------------------------------------------------- the radio drop (SPEC-10-duck.md 3.2, 3.3)
 * A plan is a gain as a function of the mixer tick. It is written into the copy that is not in use, read back, and named by
 * duck_seq. It ends by itself: whatever happens to Emma after that, the radio is back at t1 + up. */
#define D_ON() (V.dseq != 0)
static const uint8_t *cur_plan(void) { return V.plan[V.dseq & 1]; }
static uint32_t plan_end(void) { return r32(cur_plan() + 8) + r32(cur_plan() + 12); }

/* the gain of the plan in use at the beginning of a tick, as the cave calculates it */
static float duck_gain(uint32_t tk)
{
    const uint8_t *p = cur_plan();
    int32_t e = (int32_t)(tk - r32(p));
    uint32_t down = r32(p + 4), len = r32(p + 8) - r32(p), up = r32(p + 12);
    float from = rf(p + 16), fl = rf(p + 20);
    if (!D_ON() || e < -(int32_t)PLAN_FADE || e >= (int32_t)(len + up)) return 1.0f;
    if (e < 0) return from;
    if ((uint32_t)e < down) return from + (fl - from) * (float)e / (float)down;
    if ((uint32_t)e < len) return fl;
    return fl + (1.0f - fl) * (float)((uint32_t)e - len) / (float)up;
}
static int duck_tick(uint32_t *tk)
{
    uint64_t g = xr64(AUDG_H);
    if (g) *tk = xr32(g + 0x1548);
    return g != 0;
}
/* a write that may be refused by the guard: then Emma speaks without the drop. Everything else as wverify. 0 = written */
static int duck_write(uint32_t off, const void *d, size_t n, const char *what)
{
    uint8_t b[PLAN_LEN];
    unsigned ref = gate.refused;
    if (dbg_write(&S.c, S.pid, V.state + off, d, n)) {
        if (gate.refused == ref) die(X_CONN, "%s", S.c.err);
        logf_("radio drop: %s", gate.last);
        return -1;
    }
    xread(V.state + off, b, n);
    if (memcmp(b, d, n)) die(X_FATAL, "%s: read-back mismatch", what);
    return 0;
}
static int duck_plan(uint32_t t0, uint32_t down, uint32_t t1, uint32_t up, float from, float fl)       /* 0 = in the game */
{
    uint8_t p[PLAN_LEN];
    uint32_t seq = V.dn + 1 ? V.dn + 1 : 2, k = seq & 1, old = V.dseq;
    if (from < PLAN_GMIN) from = PLAN_GMIN;
    if (from > 1.0f) from = 1.0f;
    memset(p, 0, sizeof p);
    memcpy(p, &t0, 4); memcpy(p + 4, &down, 4); memcpy(p + 8, &t1, 4); memcpy(p + 12, &up, 4); memcpy(p + 16, &from, 4); memcpy(p + 20, &fl, 4);
    V.plan_fly = 1 + (int)k;
    if (duck_write(H_PLAN + PLAN_LEN * k, p, PLAN_LEN, "radio plan")) { V.plan_fly = 0; return -1; }
    memcpy(V.plan[k], p, PLAN_LEN);
    V.plan_fly = 0;
    V.dseq = seq;                                                  /* set first: the restore clears it even if this write fails */
    if (duck_write(H_DUCK, &seq, 4, "duck_seq")) { V.dseq = old; return -1; }
    V.dn = seq;
    return 0;
}
static void duck_off(void)
{
    static const uint32_t z4;
    if (!D_ON()) return;
    if (duck_write(H_DUCK, &z4, 4, "duck_seq=0")) die(X_FATAL, "duck_seq=0 was refused");      /* the guard never does */
    V.dseq = 0;
}
/* before a say: down to the floor within its silent lead, up again after its last sample. *t0 = the plan's start; 1 = the radio will drop */
static int duck_start(uint32_t frames, uint32_t *t0)
{
    static const float fl[3] = { 0.5f, 0.25f, 0.125f };
    uint32_t tk;
    if (!drop_db) return 0;
    if (!duck_tick(&tk)) { logf_("radio drop: no mixer tick"); return 0; }
    *t0 = tk + DUCK_SOON;
    return !duck_plan(*t0, DUCK_DOWN, *t0 + (frames + 255) / 256 + DUCK_STAY, DUCK_UP, duck_gain(*t0), fl[drop_db / 6 - 1]);
}
/* Emma was cut: the radio comes back now, from where it is */
static void duck_end(const char *why)
{
    uint32_t tk, t0;
    float g;
    if (!D_ON() || r32(cur_plan() + 4) == 1) return;               /* no plan, or it is one of these */
    if (!duck_tick(&tk) || (int32_t)(r32(cur_plan() + 8) - (tk + DUCK_SOON)) <= 0) return;      /* already on its way back */
    t0 = tk + DUCK_SOON;
    g = duck_gain(t0);
    if (g < PLAN_GMIN) g = PLAN_GMIN;
    if (!duck_plan(t0, 1, t0 + 1, DUCK_UP, g, g)) logf_("radio drop: back up now (%s), from gain %.3f at tick %u", why, (double)g, t0);
}
static int duck_over(uint32_t tk) { return (int32_t)(tk - plan_end()) >= 0; }
int voice_ducking(void) { return D_ON() && V.tk_ok && !duck_over(V.tk); }      /* no tick: nobody waits for the radio */
void voice_radio_drop(int db) { drop_db = db == 6 || db == 12 || db == 18 ? db : 0; }

/* which stations were lowered since the last call: one log line. b = the 256 counters */
static void duck_counters(const uint8_t *b, const char *where)
{
    char t[2][240];
    size_t n[2] = { 0, 0 };
    int i;
    t[0][0] = t[1][0] = 0;
    for (i = 0; i < 256; i++) {
        uint32_t v = r32(b + 4 * i), d = v - V.dcnt[i];
        int k = i >= 128;
        V.dcnt[i] = v;
        if (d && n[k] + 32 < sizeof t[k]) n[k] += (size_t)snprintf(t[k] + n[k], sizeof t[k] - n[k], " %d:%u", i, d);
    }
    logf_("%s: radio blocks lowered, station:blocks%s; seen, not lowered%s", where, n[0] ? t[0] : " none", n[1] ? t[1] : " none");
}

/* ---------------------------------------------------------------- says */
static void pass_done(int served, int cut, const char *how)
{
    if (!P.active || P.done) return;
    P.done = 1;
    logf_("hold #%d: say %u %s (say_pos %u of %u)", C.n, P.say, how, P.pos, P.ln);
    on_served(P.say, served, cut);
}

int voice_playing(double now, double *end)
{
    if (V.staged) { if (end) *end = now + V.staged_ln / RATE; return 1; }
    if (V.want_replay) { if (end) *end = now; return 1; }
    if (C.on && P.active && !P.done) {
        if (end) *end = now + (P.taken ? (P.ln > P.pos ? P.ln - P.pos : 0) : P.ln) / RATE;
        return 1;
    }
    return 0;
}

int voice_mode(double now)
{
    if (!C.on || H(H_STATE) != 2 || !C.setup_done || C.rel_sent || C.tripwire || V.halt[0] || V.stalled || now - V.hb_t > HB_FRESH)
        return LB_NOT_HELD;
    if (C.paused || (C.unpause_t != 0 && now < C.unpause_t + SAY_MARGIN) || V.want_replay || V.staged || (P.active && !P.done && P.cut))
        return LB_PAUSED;
    return C.told ? LB_SPEAK : LB_CLAIMED;
}

/* the clip + PAD zero frames into the slot that did not play last, then its length. hold_state is re-read before every chunk */
int voice_say(double now, const lb_say *say, int replay)
{
    static char key[400];
    int slot = -1, k;
    uint32_t o, len, base, ls = 0;
    if (!replay) V.nreplay = 0; else V.nreplay++;
    V.want_replay = 0;
    if (!C.on || C.rel_sent || C.abandoned) { logf_("say %u: no line held", say->seq); on_served(say->seq, 0, 1); return 0; }
    if (clip_join(say)) { on_served(say->seq, 0, 1); return 0; }
    snprintf(key, sizeof key, "%s|%s|%s", say->clip[0], say->nclip > 1 ? say->clip[1] : "", say->nclip > 2 ? say->clip[2] : "");
    for (k = 0; k < 2; k++) if (!strcmp(V.slot_key[k], key) && V.lims[k] == blob_frames) slot = k;
    if (slot < 0) {
        slot = V.last_slot < 0 ? 0 : 1 - V.last_slot;
        if (P.active && !P.done && P.slot == slot) die(X_FATAL, "upload into the playing slot %d", slot);
        base = 4 * (slot ? HALF : 0);
        len = 4 * (blob_frames + PAD);
        V.slot_key[slot][0] = 0;                                   /* partial until the length is written */
        for (o = 0; o < len; o += 0x10000) {
            uint32_t n = len - o < 0x10000 ? len - o : 0x10000;
            if ((ls = read_hs()) != 2) {
                logf_("say %u: the hold ended during the upload (%s), not said", say->seq, STN(ls));
                on_served(say->seq, 0, 1);
                return 0;
            }
            if (o && o % 0x40000 == 0) heartbeat(plat_now());
            memcpy(mirror + base + o, (const uint8_t *)blob + o, n);
            fly_off = base + o; fly_len = n;
            wverify(V.ring + base + o, (const uint8_t *)blob + o, n, "pcm");
            fly_len = 0;
        }
        V.lims[slot] = blob_frames;
        fly_lim = slot;
        w32(V.state + O_LIM + 8 * (uint32_t)slot, blob_frames, "clip length");
        fly_lim = -1;
        snprintf(V.slot_key[slot], sizeof V.slot_key[slot], "%s", key);
    }
    V.staged = 1; V.staged_slot = slot; V.staged_say = say->seq; V.staged_ln = blob_frames; V.staged_lead = blob_lead; V.staged_replay = replay;
    snprintf(V.staged_text, sizeof V.staged_text, "%s", say->text);
    logf_("say %u uploaded into slot %d (%.2f s, %.0f ms): %s", say->seq, slot, blob_frames / RATE, 1000 * (plat_now() - now), say->text);
    return 1;
}

/* say_seq = (n << 8) | slot, only into a HELD hold: hold_state is re-read right before the write */
static void write_say(void)
{
    uint32_t seq, t0 = 0, tk = 0;
    int drop, have_tk;
    float from;
    if (P.active && !P.done && !P.cut) return;                     /* never over a clip that is still playing */
    if (read_hs() != 2) return;
    drop = duck_start(V.staged_ln, &t0);
    if (drop && read_hs() != 2) { duck_end("the hold ended before the say"); return; }
    V.say_n++;
    seq = (V.say_n << 8) | (uint32_t)V.staged_slot;
    memset(&P, 0, sizeof P);
    P.active = 1; P.say = V.staged_say; P.seq = seq; P.ln = V.staged_ln; P.lead = V.staged_lead; P.slot = V.staged_slot;
    P.t_write = plat_now();
    V.last_slot = V.staged_slot;
    V.staged = 0;
    w32(V.state + H_SEQ, seq, "say_seq");
    have_tk = drop && duck_tick(&tk);
    C.says++;
    if (V.staged_replay) C.resays++;
    if (C.say_first_t == 0) C.say_first_t = P.t_write;
    logf_("hold #%d: %s say %u (slot %d, n %u, %.2f s): %s", C.n, V.staged_replay ? "RE-SAY" : "SAY", P.say, P.slot, V.say_n, P.ln / RATE, V.staged_text);
    if (drop) {
        from = rf(cur_plan() + 16);
        logf_("hold #%d: radio drop %d dB, plan %u: ticks %u +%u .. %u +%u, gain %.3f -> %.3f -> 1, lead %u samples; say_seq in the game by tick %+d", C.n,
              drop_db, V.dseq, t0, r32(cur_plan() + 4), r32(cur_plan() + 8), r32(cur_plan() + 12), (double)from, (double)rf(cur_plan() + 20), P.lead,
              have_tk ? (int)(tk - t0) : 0);
    }
    on_said(P.say, rel(P.t_write));
    xmaps();
}

/* ---------------------------------------------------------------- ending a hold */
static int abandon(uint32_t expect, const char *msg, uint32_t rby, uint32_t rfield, uint32_t tick0, int tick0_ok)
{
    static const uint64_t z8;
    if (read_hs() != expect) return 0;                             /* a release / mute may have just happened */
    logf_("hold #%d: %s", C.n, msg);
    wverify(V.state + H_WP, &z8, 8, "held_wp=0 (abandon)");
    w32(V.state + H_STATE, 4, "hold_state=4 (abandon)");
    C.abandoned = 1;
    C.abandon_ticks = V.tk_ok && tick0_ok ? V.tk - tick0 : 0;
    C.abandon_state = (int)expect;
    C.rby = rby; C.rfield = rfield;
    return 1;
}
static void host_release(double now, const char *reason)
{
    w32(V.state + H_REL, 1, "release");
    C.rel_sent = 1; C.rel_reason = reason; C.rel_write_t = now;
    logf_("hold #%d: host release (%s)", C.n, reason);
}
void voice_release(double now, const char *reason)
{
    if (!C.on || C.rel_sent || C.abandoned || H(H_STATE) != 2 || !C.setup_done || C.paused || voice_playing(now, NULL)) return;
    if (voice_ducking()) return;                                   /* at most 1.2 s: after the release the gate may go to SWPC, a jump of the radio */
    host_release(now, reason);
}
static void trip_release(double now, const char *why, int dec)
{
    logf_("hold #%d: %s -- TRIPWIRE: releasing now", C.n, why);
    w32(V.state + H_REL, 1, "release (tripwire)");
    C.rel_sent = 1; C.tripwire = 1;
    if (!C.rel_reason) C.rel_reason = "trip";
    if (C.rel_write_t == 0) C.rel_write_t = plat_now();
    if (!C.recycle) {
        C.bad_trip = 1;                                            /* a trip that is not a recycle: never re-arm after it */
        if (dec) { C.have_dec_trip = 1; C.dec_trip_t = now; }      /* 7b-3: the player may show a recycle next */
    }
}
static void reclassify(double now)
{
    C.bad_trip = 0; C.reclassified = 1;
    logf_("hold #%d: the decoder change %.2f s earlier was the game reusing the player (recycle)", C.n, now - C.dec_trip_t);
}

/* ---------------------------------------------------------------- the resume words (stage 7e, SPEC-9 section 13)
 * Read by the cave in one place only: a claim (hold_state IDLE) of a line that is past its start. */
static void resume_clear(const char *why)                          /* wp first: half cleared matches nothing */
{
    static const uint64_t z8;
    if (!V.res_wp && !V.res_buf) return;
    wverify(V.state + H_RESWP, &z8, 8, "resume_wp=0");
    wverify(V.state + H_RESBUF, &z8, 8, "resume_buf=0");
    V.res_wp = V.res_buf = 0;
    if (why) logf_("resume words cleared (%s)", why);
}
static void resume_set(uint64_t wp, uint64_t buf)                  /* only from rearm(), in DONE */
{
    V.res_wp = wp; V.res_buf = buf; V.res_t = plat_now();          /* set first: the restore clears them even if a write fails */
    V.res_ref = H(H_REFUSED); V.res_row = C.row; V.res_told = 0;   /* in DONE the cave refuses nothing: the count stands still until IDLE */
    gate.res_wp = wp; gate.res_buf = buf;
    wverify(V.state + H_RESBUF, &buf, 8, "resume_buf");
    wverify(V.state + H_RESWP, &wp, 8, "resume_wp");
    gate.res_wp = gate.res_buf = 0;
}
/* the cave refused a play "as already begun" while the words were set: say why. Host reads only, once per re-arm: the running plays of the
 * cave's own table (which player it was) and that player. The position runs on, so the one at the refusal is worked out from its calls since. */
static void resume_refused(void)
{
    static uint8_t e[256 * 32], p[PLAYER_LEN];
    uint64_t g = xr64(AUDG_H), wp = 0, left;
    uint32_t tk = g ? xr32(g + 0x1548) : 0, best = 0xFFFFFFFFu, blocks = 0, k = 0, pos, was, b24;
    double ran;
    float rate;
    int i;
    V.res_told = 1;
    if (!g) return;
    xread(V.state + ENT_OFF, e, sizeof e);
    for (i = 0; i < 256; i++) {                                    /* the play that began last, of those called in the last 0.2 s */
        const uint8_t *q = e + 32 * i;
        if (!r64(q) || !r32(q + 0x10) || tk + 2 - r32(q + 0x14) > 40 || r32(q + 0x1C) >= best) continue;
        best = blocks = r32(q + 0x1C); wp = r64(q); k = r32(q + 0x18);
    }
    if (!wp) { logf_("resume refused: the play is over already, no more to see"); return; }
    if (!readable_now(wp, PLAYER_LEN)) { logf_("resume refused: player %#llx is not readable", ULL(wp)); return; }
    xread(wp, p, PLAYER_LEN);
    pos = r32(p + 0x40); b24 = r32(p + 0x24);
    blocks = blocks > 1 ? blocks - 1 : 0;                          /* calls since the refused one */
    rate = rf(p + RATE_OFF);
    ran = 256.0 * blocks * (rate >= 0.0f && rate <= RATE_MAX ? (double)rate : 1.0);
    was = ran < pos ? pos - (uint32_t)ran : 0;
    left = row_samples(k) > was ? row_samples(k) - was : 0;
    logf_("resume refused: player %#llx (wanted %#llx%s), buffer %#llx (wanted %#llx%s), row %u (held: %u), +0x24 %#x (byte 2 = %u, wanted 2%s)",
          ULL(wp), ULL(V.res_wp), wp == V.res_wp ? "" : ", DIFFERS", ULL(r64(p + 0x80)), ULL(V.res_buf), r64(p + 0x80) == V.res_buf ? "" : ", DIFFERS",
          k, V.res_row, b24, (b24 >> 16) & 0xFF, ((b24 >> 16) & 0xFF) == 2 ? "" : ", DIFFERS");
    logf_("resume refused: +0x40 is %u, %u calls after the refusal at rate %.3f; at the refusal about %u of %u, %llu left (wanted %u%s), slot %u",
          pos, blocks, (double)rate, was, row_samples(k), ULL(left), RESUME_LEFT, left >= RESUME_LEFT ? "" : ", TOO FEW", r16(p + 8));
}
static void resume_poll(double now, int want_hold)
{
    if (!V.res_wp && !V.res_buf) return;
    if (!V.res_told && !C.on && H(H_REFUSED) != V.res_ref) resume_refused();
    if (C.on) { if (C.setup_done || H(H_STATE) != 2) resume_clear("the next claim"); }    /* C.on: a claim after they were written */
    else if (now - V.res_t >= RESUME_S) resume_clear("10 s without a claim");
    else if (!want_hold) resume_clear("no line");
}

/* hold_state DONE -> IDLE: every field the cave reads is cleared and read back first (probe finalize_hold).
 * wp / buf not 0: the held player is virtual; the cave may claim its line again in the middle */
static void rearm(uint64_t wp, uint64_t buf)
{
    static const uint64_t z8;
    read_hb();
    if (H(H_STATE) != 4) die(X_FATAL, "re-arm in state %u", H(H_STATE));
    if (H(H_REL)) xwrite(V.state + H_REL, &z8, 4);
    if (H(H_SEQ)) xwrite(V.state + H_SEQ, &z8, 4);
    if (H(H_RBY) || H(H_RFIELD)) xwrite(V.state + H_RBY, &z8, 8);
    if (H(H_MDONE) || H(H_MBLK)) xwrite(V.state + H_MDONE, &z8, 8);
    if (HQ(H_WP)) xwrite(V.state + H_WP, &z8, 8);
    xwrite(V.state + PSEEN_OFF, &z8, 4);
    read_hb();
    if (H(H_REL) || H(H_SEQ) || HQ(H_RBY) || HQ(H_MDONE) || HQ(H_WP)) die(X_FATAL, "re-arm: the hold block did not clear");
    if (xr32(V.state + PSEEN_OFF)) die(X_FATAL, "re-arm: paused_seen did not clear");
    if (wp && buf) resume_set(wp, buf); else resume_clear(NULL);
    if (V.mode != HOLD || (V.tk_ok && D_ON() && duck_over(V.tk))) duck_off();      /* a radio that is still coming back does so */
    xwrite(V.state + H_STATE, &z8, 4);                             /* a claim may land at once: 0..4 all read back fine */
    if (read_hs() > 4) die(X_FATAL, "hold_state=0 (re-arm) read-back mismatch");
    xmaps();
}

static void finalize_hold(double now, int want_hold, int stopping)
{
    static char lj[1400];
    uint32_t rby = C.abandoned ? C.rby : H(H_RBY), rfield = C.abandoned ? C.rfield : H(H_RFIELD);
    uint32_t mdone = H(H_MDONE), mblk = H(H_MBLK), mec = 0;
    double done_t = plat_now(), mps_total, rearm_t = 0, base_rel;
    const char *outcome;
    int unknown_rel, good, no_mdone, breaker, ab = C.abandoned && !C.complete;
    char msg[160];
    V.last_done = done_t;
    if (P.active && !P.done) pass_done(0, 1, "cut by the end of the hold");
    if (V.staged) { V.staged = 0; on_served(V.staged_say, 0, 1); }
    V.want_replay = 0;
    outcome = ab ? "abandoned" : C.recycle ? "recycle" : C.rel_reason && !strcmp(C.rel_reason, "trip") ? "trip"
              : rby == 1 ? "released" : "released by the cave";
    unknown_rel = !ab && (rby == 3 || rby == 5 || (rby == 4 && rfield != 1 && rfield != 2));
    good = !C.bad_trip && !unknown_rel && (C.recycle || rby == 1 || rby == 2 || rby == 6 || (C.abandoned && C.abandon_state == 2));
    no_mdone = !C.abandoned && mdone != 1;
    if (C.abandoned && rby == 0) { /* abandon while HELD: neutral for the breaker */ }
    else if (rby > 1 && !C.taken_n && !C.recycle) V.streak++;
    else V.streak = 0;
    breaker = good && V.streak >= 3;
    if (!C.abandoned) mec = xr32(V.state + MUTEEND_OFF);           /* before the re-arm: the cave may overwrite it */
    V.nholds++;
    logf_("hold #%d DONE: %s, by %s%s%s, mute %u blocks%s, end code %u (%s)", C.n, outcome, RBN(rby), rby == 4 ? " / " : "",
          rby == 4 ? FDN(rfield) : "", mblk, C.complete ? " (complete)" : "", mec, nm(MEND_N, 11, mec));
    mps_total = C.mps + (C.have_seg ? C.mpc_rise_t - C.seg_start : 0);
    if (good && !breaker && !no_mdone && !stopping) {
        if (!want_hold) {                                          /* no line any more: the gate goes to SWPC while the cave rests in DONE */
            w32(CENS + 0x10, SWPC, "ver=SWPC");
            V.mode = SWPC;
        }
        rearm(C.early && want_hold ? C.wp : 0, C.early && want_hold ? r64(C.snap_p + 0x80) : 0);
        rearm_t = plat_now();
        V.waiting = want_hold;
        logf_("%s", !want_hold ? "re-armed with ver=SWPC (no line): the game keeps its voice" : V.res_wp
              ? "re-armed: the next game GPS line will be held, this one too if it comes back in its middle"
              : "re-armed: the next game GPS line will be held");
    } else if (C.bad_trip) {
        /* only the pause word changed, and the cave muted the line to its end: the game may be restored and armed anew */
        V.soft = C.pause_trip && rby == 1 && !no_mdone && (!C.abandoned || C.complete);
        halt("the held player changed in an unknown way");
    }
    else if (!good) { snprintf(msg, sizeof msg, "released by %s field %u: not understood", RBN(rby), rfield); halt(msg); }
    else if (no_mdone) halt("DONE without mute_done: not understood");
    else if (breaker) halt("3 holds in a row were released before Emma spoke");
    else logf_("not re-arming (stopping)");
    base_rel = C.rel_write_t != 0 ? C.rel_write_t : C.released_at;
#define MS(cond, v) (cond) ? 1000.0 * (v) : -1.0
    snprintf(lj, sizeof lj,
        "{\"n\": %d, \"t\": %.2f, \"row\": %u, \"stream_id\": %u, \"held_s\": %.1f, \"claim_to_say_ms\": %.1f, \"release_to_done_ms\": %.1f, "
        "\"done_to_rearm_ms\": %.1f, \"says\": %d, \"taken\": %d, \"resays\": %d, \"outcome\": \"%s\", \"rel_reason\": \"%s\", \"released_by\": %u, "
        "\"release_field\": %u, \"mute_done\": %u, \"mute_blocks\": %u, \"mute_end_code\": %u, \"cave_cap\": %s, \"complete_at_end\": %s, "
        "\"mute_paused_s\": %.2f, \"paused_resumed\": %s, \"recycle\": %s, \"bad_trip\": %s, \"dec_first\": %s, \"abandon_state\": %d, "
        "\"abandon_ticks\": %u, \"held_calls\": %u, \"held_blocks\": %u, \"diffs\": %lu, \"virtual\": %s, \"from_sample\": %u}",
        C.n, rel(C.t_claim), C.row, row_sid(C.row), (C.released_at != 0 ? C.released_at : now) - C.t_claim,
        MS(C.say_first_t != 0, C.say_first_t - C.t_claim), MS(base_rel != 0, done_t - base_rel), MS(rearm_t != 0, rearm_t - done_t),
        C.says, C.taken_n, C.resays, outcome, C.rel_reason ? C.rel_reason : "", rby, rfield, mdone, mblk, mec, rby == 2 ? "true" : "false",
        C.complete ? "true" : "false", mps_total, C.paused_resumed ? "true" : "false", C.recycle ? "true" : "false",
        C.bad_trip ? "true" : "false", C.reclassified ? "true" : "false", C.abandon_state, C.abandon_ticks, H(H_CALLS), H(H_BLOCKS), C.diffs,
        C.early ? "true" : "false", C.pos0);
    log_line(LF_HOLDS, lj);
    if (C.says && drop_db) {                                       /* after the re-arm: nothing waits for it */
        static uint8_t dc[4 * 256];
        xread(V.state + H_DCNT, dc, sizeof dc);
        snprintf(msg, sizeof msg, "hold #%d", C.n);
        duck_counters(dc, msg);
    }
    C.on = 0;
    memset(&P, 0, sizeof P);
}

/* ---------------------------------------------------------------- the gate between HOLD and SWPC, no hold in progress */
static void set_gate(double now, int want_hold)
{
    uint32_t hs;
    if (V.mode == SWPC && want_hold) {
        if (read_hs() != 0) die(X_FATAL, "hold_state is not 0 under SWPC");
        heartbeat(now);                                            /* fresh before the first claim */
        V.mode = HOLD;                                             /* set first: the restore must release even if this write fails */
        V.waiting = 1;
        w32(CENS + 0x10, HOLD, "ver=HOLD");
        logf_("ver=HOLD: the next game GPS line will be held");
    } else if (V.mode == HOLD && !want_hold && V.waiting) {
        if (read_hs() != 0) return;                                /* a claim: the next poll registers it */
        w32(CENS + 0x10, SWPC, "ver=SWPC");
        plat_sleep(0.05);
        hs = read_hs();
        if (hs == 0) { V.mode = SWPC; V.waiting = 0; logf_("ver=SWPC: no line, the game keeps its own voice"); return; }
        /* a claim landed during the switch. The release flag goes in BEFORE HOLD: the cave checks it first, while the player
         * has already run for 50 ms and would otherwise be released as an identity change (+0x40) = "not understood". */
        logf_("a line was claimed during the switch (%s): releasing it", STN(hs));
        w32(V.state + H_REL, 1, "release (switch)");
        heartbeat(plat_now());
        w32(CENS + 0x10, HOLD, "ver=HOLD (switch)");
        V.pre_released = 1;
    }
}

/* ---------------------------------------------------------------- one claim (probe detect_claim) */
static void detect_claim(double now)
{
    uint32_t hs = H(H_STATE), k;
    if (C.on || !V.waiting || hs < 2 || hs > 4) return;
    V.waiting = 0;
    k = H(I_IDC);
    memset(&C, 0, sizeof C);
    memset(&P, 0, sizeof P);
    C.on = 1; C.n = V.nholds + 1; C.t_claim = now; C.wp = HQ(H_WP); C.obj = HQ(I_OBJ); C.row = k; C.seen_state = (int)hs;
    C.last_it = C.calls_t = C.mblk_t = C.mute_last = C.mb_adv_t = now;
    C.calls_tick = V.tk; C.calls_tick_ok = V.tk_ok; C.mblk_tick = V.tk; C.mblk_tick_ok = V.tk_ok;
    C.last_rate = 1.0f;
    C.pos0 = H(I_40);
    if (V.pre_released) { C.rel_sent = 1; C.rel_reason = "no line (switch)"; C.rel_write_t = now; V.pre_released = 0; }
    if (k < 128) V.claimed_n[k]++;
    logf_(">>> HELD #%d: player %#llx slot %u row %u (stream %#x)%s%s", C.n, ULL(C.wp), H(I_SLOT), k, row_sid(k),
          hs == 2 ? "" : " -- already ", hs == 2 ? "" : STN(hs));
    if (C.pos0 >= CLEAN_START) logf_("hold #%d: claimed in its middle, at sample %u of %u", C.n, C.pos0, row_samples(k));
    if (!V.claimed_once) { V.claimed_once = 1; on_first_claim(); }
}

/* GPS plays the cave counted without a claim: logged only */
static void periodic(double now)
{
    static const uint32_t off[9] = { 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x2C, 0x50 };
    static const char *const name[9] = { "inactive", "notmono", "noobj", "noslot", "rej_buf", "rej_prefix", "lost_claim", "full", "noout" };
    static uint8_t blk[0x408], sb[0xA0];
    int i, rose = 0;
    if (now < V.next_periodic) return;
    V.next_periodic = now + PERIODIC;
    xread(V.state + PAIRHITS_OFF, blk, sizeof blk);
    xread(V.state, sb, sizeof sb);
    for (i = 0; i < 9; i++) {
        uint32_t v = r32(sb + off[i]);
        if (V.have_cnt && i > 3 && v != V.rej_prev[i]) logf_("cave counter %s %u -> %u (last row %u)", name[i], V.rej_prev[i], v, r32(blk + 0x400));
        V.rej_prev[i] = v;
    }
    V.have_cnt = 1;
    for (i = 0; i < NROWS; i++) if (r32(blk + 0x200 + 4 * i) > V.claimed_n[i] + V.unc_n[i]) rose = 1;
    if (!rose) return;
    read_hb();                                                     /* re-read after plays_r: a claim of that very play comes first */
    detect_claim(now);
    for (i = 0; i < NROWS; i++) {
        uint32_t p = r32(blk + 0x200 + 4 * i);
        while (p > V.claimed_n[i] + V.unc_n[i]) {
            V.unc_n[i]++;
            logf_("game GPS line not claimed: row %d (stream %#x), ver %s, state %s, refused by the cave as already begun: %u in all", i,
                  row_sid((uint32_t)i), V.mode == HOLD ? "HOLD" : "SWPC", STN(H(H_STATE)), H(H_REFUSED));
        }
    }
}

/* ---------------------------------------------------------------- HELD */
/* the held player against its snapshot (probe: "the held player: tripwire"). 1 = go to the next iteration */
static int tripwire(double now, double dt, int *pb3)
{
    static uint8_t p[PLAYER_LEN], dn[DEC_LEN];
    static char trip[200];
    diffs_t d;
    int have = 0, dec_trip = 0, only38 = 0, prev_recycle = C.recycle;
    trip[0] = 0;
    *pb3 = 0;
    if (C.have_p && readable_now(C.wp, PLAYER_LEN)) { xread(C.wp, p, PLAYER_LEN); have = 1; }
    if (have) {
        uint32_t v114 = r32(p + DBUF_OFF), s114 = r32(C.snap_p + DBUF_OFF), v38 = r32(p + PAUSE_OFF), s38 = r32(C.snap_p + PAUSE_OFF);
        uint32_t pb = v38 & 0xFF;
        float rate = rf(p + RATE_OFF);
        diff_words(C.snap_p, p, PLAYER_LEN, &d);
        drop_tolerated(&d);
        *pb3 = pause_now(pb, dt);
        if (((v38 ^ s38) & 0xFFFFFF00u) || (pb != (s38 & 0xFF) && pb > 3)) d.off[d.n++] = PAUSE_OFF;      /* 0..3: see pause_now */
        else if (pb != C.last38) logf_("hold #%d: pause byte %u -> %u (%s)", C.n, C.last38, pb, pause_text(pb));
        C.last38 = pb;
        if (!(rate >= 0.0f && rate <= RATE_MAX)) d.off[d.n++] = RATE_OFF;
        else if (fabsf(rate - C.last_rate) > 0.01f * fmaxf(fabsf(C.last_rate), 0.001f)) {
            logf_("hold #%d: playback rate %.4f (slow motion) -- tolerated", C.n, (double)rate);
            C.last_rate = rate;
        }
        if (((v114 ^ s114) & 0x0FFFFFFFu) || ((v114 >> 28) != 1 && (v114 >> 28) != 2)) d.off[d.n++] = DBUF_OFF;
        if (d.n) {
            int rc = is_recycle(&d);
            only38 = d.n == 1 && d.off[0] == PAUSE_OFF;
            if (only38 && !C.rel_sent) logf_("hold #%d: +0x38 %#x -> %#x", C.n, s38, v38);
            snprintf(trip, sizeof trip, "held player changed at %s%s", offs_text(&d), rc ? " (the game reused the player)" : "");
            if (rc) {
                C.recycle = 1;
                if (C.have_dec_trip && C.bad_trip && !C.reclassified && now - C.dec_trip_t <= RECYCLE_GRACE_S) reclassify(now);
            } else if (C.have_dec_trip && !C.reclassified) C.have_dec_trip = 0;   /* a non-recycle change after it: the trip stands */
        }
    }
    if (!trip[0] && C.have_d && have && r64(p + 0x60) == r64(C.snap_p + 0x60) && readable_now(C.obj, DEC_LEN)) {
        uint32_t adv;
        xread(C.obj, dn, DEC_LEN);
        adv = r32(dn + 0x58) - r32(C.snap_d + 0x58);
        if (adv > DEC_MAX_ADVANCE) {
            snprintf(trip, sizeof trip, "decoder advanced %u samples while held (more than %u)", adv, DEC_MAX_ADVANCE);
            dec_trip = 1;
        }
    }
    if (trip[0] && !C.rel_sent) {
        read_hb();
        if (H(H_STATE) != 2) { C.recycle = prev_recycle; return 1; }   /* released since: its mute changes the player, not a trip */
        trip_release(now, trip, dec_trip);
        C.pause_trip = only38;
    }
    return 0;
}

/* 7e: the game made the held player virtual (slot 0xFFFF, no decoder: a proven recycle) and does not call it. Let go at once
 * instead of after 2 s, so that the state is IDLE when the line comes back. 1 = abandoned.
 * The player may come back at any moment here; SPEC-9 section 13 says why every order of its calls and our two writes ends in DONE. */
static int early_abandon(void)
{
    uint8_t p[0x88];
    uint64_t g;
    uint32_t tk;
    if (!C.recycle || C.bad_trip || !C.rel_sent || !C.have_p || C.abandoned || !readable_now(C.wp, PLAYER_LEN)) return 0;
    g = xr64(AUDG_H);
    tk = g ? xr32(g + 0x1548) : 0;
    xread(C.wp, p, sizeof p);                                      /* the player last: as close to the writes as possible */
    if (!g || r16(p + 8) != 0xFFFF || r64(p + 0x60) || r64(p) != r64(C.snap_p) || !r64(p + 0x80) || r64(p + 0x80) != r64(C.snap_p + 0x80)) {
        C.virt = 0;
        return 0;
    }
    if (!C.virt || H(H_CALLS) != C.virt_calls) { C.virt = 1; C.virt_tk = tk; C.virt_calls = H(H_CALLS); return 0; }
    if (tk - C.virt_tk < VIRT_TICKS) return 0;
    if (!abandon(2, "the held player is virtual (slow motion?) -- letting go, ready for its return", 0, 0, C.virt_tk, 1)) return 0;
    g = xr64(AUDG_H);
    C.early = 1;
    C.gate_tk = g ? xr32(g + 0x1548) : tk;
    return 1;
}
/* a cave call that began before held_wp = 0 could still write DONE. It is over when the mixer tick has moved on twice */
static int early_gate(void)
{
    uint64_t g = xr64(AUDG_H);
    return g && xr32(g + 0x1548) - C.gate_tk >= GATE_TICKS;
}

static void held_setup(double now)
{
    C.setup_done = 1;
    if (readable_now(C.wp, PLAYER_LEN)) { xread(C.wp, C.snap_p, PLAYER_LEN); C.have_p = 1; }
    if (C.obj && readable_now(C.obj, DEC_LEN)) { xread(C.obj, C.snap_d, DEC_LEN); C.have_d = 1; }
    if (!C.rel_sent) {
        if (!C.have_p) trip_release(now, "the held player is not readable", 0);
        else if (!C.have_d) trip_release(now, "the held line's decoder is not readable", 0);
    }
    C.last38 = C.have_p ? C.snap_p[PAUSE_OFF] : 0;
    C.paused = pause_now(C.last38, 0);
}

/* the clip in progress: cut by a menu, served, lost (probe: gate bookkeeping, V4-H3) */
static void follow_pass(double now, double dt, int pb3)
{
    uint32_t seen = H(H_SEEN), pos = H(H_POS);
    int quiet = C.unpause_t == 0 || now >= C.unpause_t + SAY_MARGIN;
    double done_at;
    if (P.active && !P.done) {
        if (!pb3) P.unp += dt;
        if (pb3 && !P.have_cut) {
            P.have_cut = 1;
            P.cut_pos = seen == P.seq ? pos : 0;
            done_at = P.lead + 0.80 * (P.ln - P.lead);
            if ((double)P.ln - RESAY_TAIL > done_at) done_at = (double)P.ln - RESAY_TAIL;
            if (P.cut_pos < done_at) P.cut = 1; else P.menu_late = 1;
            logf_("hold #%d: menu opened at %.1f %% of say %u (%s)", C.n, 100.0 * (P.cut_pos < P.ln ? P.cut_pos : P.ln) / P.ln, P.say,
                  P.cut ? "cut early" : "after the instruction");
            duck_end("menu");
        }
        if (seen == P.seq && H(H_SEQ) == P.seq) {                  /* one read covers say_seen and say_pos */
            if (!P.taken) { P.taken = 1; P.t_taken = now; C.taken_n++; }
            P.pos = pos;
            if (pos < P.ln) { P.saw_lt = 1; P.ge = P.ge_nolt = 0; }
            else if (P.saw_lt) P.ge++;
            else P.ge_nolt++;
            P.ready = P.ge >= 2 || (!P.saw_lt && P.ge_nolt >= 2 && now - P.t_taken > P.ln / RATE + 1.0);
        }
    }
    if (C.rel_sent) return;
    if (V.staged && pb3) {                                         /* a menu before the say was written: it counts as cut at 0 */
        V.staged = 0;
        logf_("hold #%d: menu opened before say %u was written", C.n, V.staged_say);
        if (V.nreplay < MAX_RESAYS) V.want_replay = 1; else on_served(V.staged_say, 0, 1);
    }
    if (pb3 || !quiet) return;
    if (P.active && !P.done) {
        if (P.cut) {
            if (V.nreplay < MAX_RESAYS) { pass_done(0, 1, "cut by the menu"); V.want_replay = 1; }
            else if (P.ready) pass_done(0, 1, "cut by the menu, re-says used up");
        } else if (P.menu_late) {
            if ((seen == P.seq && pos >= P.ln) || now >= C.unpause_t + P.ln / RATE + 1.0) pass_done(1, 0, "served (menu after the instruction)");
        } else if (P.ready) { pass_done(1, 0, "served"); V.lost_row = 0; }
        if (!P.done && P.unp > P.ln / RATE + LOST_S) {
            pass_done(0, 0, "NOT confirmed served");
            if (++V.lost_row >= 3) halt("3 clips in a row were not served");
        }
    }
    if (V.staged) write_say();
}

/* ---------------------------------------------------------------- MUTING (probe: "MUTING: pre-stage the re-arm, watch the mute") */
static void psnap(const char *why)
{
    static uint8_t q[PLAYER_LEN];
    if (!C.have_p || !readable_now(C.wp, PLAYER_LEN)) return;
    xread(C.wp, q, PLAYER_LEN);
    logf_("hold #%d: held player %s: +0xD0 %#x slot %#x +0x60 %#llx +0x80 %#llx +0x40 %#x (claim: %#x %#x %#llx %#llx %#x)", C.n, why,
          r32(q + 0xD0), r16(q + 8), ULL(r64(q + 0x60)), ULL(r64(q + 0x80)), r32(q + 0x40), r32(C.snap_p + 0xD0), r16(C.snap_p + 8),
          ULL(r64(C.snap_p + 0x60)), ULL(r64(C.snap_p + 0x80)), r32(C.snap_p + 0x40));
}

/* returns 1 when the hold was ended here (hold_state 4, hb re-read) */
static int muting(double now)
{
    static uint8_t pm[PLAYER_LEN];
    uint8_t pb[0x68];
    int mpaused = 0, intact = 0, mb_adv, rising, h1_end = 0, ended = 0;
    uint32_t mb = H(H_MBLK), idc;
    double mdt, row_len, cap;
    char msg[200];
    if (!C.prestaged) {
        C.prestaged = 1;
        if (H(H_REL)) w32(V.state + H_REL, 0, "release=0 (pre-staged re-arm)");
        if (H(H_SEQ)) w32(V.state + H_SEQ, 0, "say_seq=0 (pre-staged re-arm)");
    }
    mb_adv = mb > 0 && (!C.have_mblk || mb != C.mblk || now - C.mblk_t <= MUTE_RECYCLE_GRACE_S);
    if (C.have_dec_trip && C.bad_trip && !C.reclassified && mb_adv && now - C.dec_trip_t <= MUTE_RECYCLE_GRACE_S && C.have_p
        && readable_now(C.wp, PLAYER_LEN)) {                       /* 7b-3 decoder first, judged in MUTING as well */
        diffs_t d;
        xread(C.wp, pm, PLAYER_LEN);
        diff_words(C.snap_p, pm, PLAYER_LEN, &d);
        drop_tolerated(&d);
        if (is_recycle(&d)) { C.recycle = 1; logf_("held player changed at %s (the game reused the player)", offs_text(&d)); reclassify(now); }
    }
    if (C.have_p && readable_now(C.wp, 0x68)) {
        xread(C.wp, pb, 0x68);
        intact = !memcmp(pb + 8, C.snap_p + 8, 2) && !memcmp(pb + 0x60, C.snap_p + 0x60, 8);
        if (intact) mpaused = pause_now(pb[PAUSE_OFF], now - C.mute_last);
        if (C.pause_trip && C.p38_logged < 8 && (!C.p38_logged || r32(pb + PAUSE_OFF) != C.p38)) {
            C.p38 = r32(pb + PAUSE_OFF); C.p38_logged++;
            logf_("hold #%d: +0x38 is %#x while muting%s", C.n, C.p38, intact ? "" : " (the player was reused)");
        }
    }
    mdt = now - C.mute_last; C.mute_last = now;
    if (!mpaused) C.mute_unp += mdt;
    if (!C.have_mblk || mb != C.mblk || mpaused) { C.have_mblk = 1; C.mblk = mb; C.mblk_t = now; C.mblk_tick = V.tk; C.mblk_tick_ok = V.tk_ok; }
    row_len = C.row < NROWS ? row_samples(C.row) / RATE : 4.0;
    /* V4-H2: mute progress / the cave's paused calls */
    if (!C.have_mpc) { C.have_mpc = 1; C.mpc_prev = xr32(V.state + MPC_OFF); }
    if (!C.have_mbprev) { C.have_mbprev = 1; C.mb_prev = mb; C.mb_adv_t = now; }
    if (mb != C.mb_prev) {
        C.mb_prev = mb; C.mb_adv_t = now; C.pz_unp = 0; C.h1_s = 0; C.h1_tk = 0;
        if (C.mpc_any && !C.paused_resumed) { C.paused_resumed = 1; psnap("after the pause, mute progress"); }
    }
    if (now - C.mb_adv_t > PAUSED_FROZEN_S) {
        uint32_t mpc = xr32(V.state + MPC_OFF);
        if (mpc != C.mpc_prev) {
            C.mpc_prev = mpc; C.have_rise = 1; C.mpc_rise_t = now;
            if (!C.have_seg) { C.have_seg = 1; C.seg_start = now; }
            if (!C.mpc_any) { C.mpc_any = 1; psnap("paused calls rising"); }
        }
    }
    rising = C.have_rise && now - C.mpc_rise_t <= PAUSED_RISING_S;
    if (!rising && C.have_seg) { C.mps += C.mpc_rise_t - C.seg_start; C.have_seg = 0; }
    if (rising) {
        if (!mpaused) C.mps_unp += mdt;
        if (intact && !mpaused) C.pz_unp += mdt;
        if (!intact && !C.chg_logged) { C.chg_logged = 1; logf_("hold #%d: player changed while paused -- the 2 s rule applies", C.n); }
    }
    /* V4-H1: the mute is complete at the line's end (the game stopped calling the player at its last block) */
    if (C.h1_have_tk && V.tk_ok && !mpaused) C.h1_tk += V.tk - C.h1_prev_tk;
    C.h1_have_tk = V.tk_ok; C.h1_prev_tk = V.tk;
    idc = H(I_IDC);
    if (idc < NROWS && (uint64_t)(H(I_40) >> 8) + mb + 2 >= row_nb(idc)) {
        if (!mpaused) C.h1_s += mdt;
        h1_end = C.h1_s >= H1_S && C.h1_tk >= H1_TICKS;
    } else { C.h1_s = 0; C.h1_tk = 0; }
    cap = C.mps_unp < MUTE_PAUSE_CAP_S ? C.mps_unp : MUTE_PAUSE_CAP_S;
    if (h1_end) {
        C.complete = 1;
        snprintf(msg, sizeof msg, "mute complete (player stopped at its end), %u blocks", mb);
        ended = abandon(3, msg, H(H_RBY), H(H_RFIELD), C.mblk_tick, C.mblk_tick_ok);
        if (!ended) C.complete = 0;
    } else if (V.tk_ok && C.mblk_tick_ok && now - C.mblk_t >= ABANDON_S && V.tk - C.mblk_tick >= ABANDON_TICKS && !(rising && intact))
        ended = abandon(3, "the held player has not been muted any further for 2 s -- ABANDON", H(H_RBY), H(H_RFIELD), C.mblk_tick, 1);
    else if (rising && intact && C.pz_unp >= MUTE_PAUSE_CAP_S)
        ended = abandon(3, "the paused player did not resume in 15 s of game time -- ABANDON", H(H_RBY), H(H_RFIELD), C.mblk_tick, C.mblk_tick_ok);
    else if (C.mute_unp >= row_len + 2.0 + cap) {
        snprintf(msg, sizeof msg, "still muted %.1f s after the release (the line is %.2f s) -- ABANDON", C.mute_unp, row_len);
        ended = abandon(3, msg, H(H_RBY), H(H_RFIELD), C.mblk_tick, C.mblk_tick_ok);
    }
    if (ended) read_hb();
    return ended;
}

static void just_released(double now)
{
    static uint8_t p[PLAYER_LEN];
    uint32_t rby = H(H_RBY), rf_ = H(H_RFIELD);
    C.released_at = now; C.mute_last = now;
    if (C.have_p) {
        xmaps();
        if (readable_now(C.wp, PLAYER_LEN)) {
            diffs_t d;
            xread(C.wp, p, PLAYER_LEN);
            diff_words(C.snap_p, p, PLAYER_LEN, &d);
            if (d.n) logf_("hold #%d: player at the release differs at %s", C.n, offs_text(&d));
        }
    }
    logf_("hold #%d released by %s%s%s; held_calls %u, held_blocks %u", C.n, RBN(rby), rby == 4 ? " / " : "", rby == 4 ? FDN(rf_) : "",
          H(H_CALLS), H(H_BLOCKS));
    if (rby == 4 && (rf_ == 1 || rf_ == 2) && !C.recycle) {
        int virt = readable_now(C.wp + 8, 2);
        if (virt) { uint8_t s[2]; xread(C.wp + 8, s, 2); virt = r16(s) == 0xFFFF; }
        C.recycle = 1;
        logf_("hold #%d: the game %s the held player -- will re-arm", C.n, virt ? "virtualised" : "reused");
    }
}

/* ================================================================ one iteration of the hold loop */
static void mixer_tick(double now)
{
    uint64_t g;
    if (now - V.last_tick_read < TICK_EVERY && V.tk_ok) return;
    V.last_tick_read = now;
    g = xr64(AUDG_H);
    V.tk_ok = g != 0;
    if (g) V.tk = xr32(g + 0x1548);
    if (V.tk_ok != V.last_tick_ok || V.tk != V.last_tick) {
        V.last_tick_ok = V.tk_ok; V.last_tick = V.tk; V.last_tick_t = now;
        if (V.stalled) {                                           /* unpaused-time counters must not jump */
            V.stalled = 0;
            C.last_it = C.mute_last = C.calls_t = C.mblk_t = C.mb_adv_t = now;
            C.calls_tick = C.mblk_tick = V.tk;
            logf_("the mixer runs again after %.0f s", now - V.stall_t);
        }
    } else if (!V.stalled && now - V.last_tick_t > STALL_SECS) {
        V.stalled = 1; V.stall_t = V.last_tick_t;
        logf_("mixer tick stalled for 3 s (home menu / suspended?): waiting, heartbeat only");
    } else if (V.stalled && now - V.stall_t > STALL_MAX) die(X_STALL, "the mixer stood still for 10 minutes");
}

void voice_poll(double now, int want_hold, int stopping)
{
    uint32_t hs;
    read_hb();
    if (H(H_STATE) > 4) die(X_FATAL, "hold_state %u", H(H_STATE));
    mixer_tick(now);
    if (now - V.hb_t >= HB_EVERY) heartbeat(now);
    resume_poll(now, want_hold);
    if (V.stalled) return;
    if (D_ON() && V.tk_ok && duck_over(V.tk)) duck_off();
    periodic(now);
    detect_claim(now);
    if (!C.on) {
        if (!stopping) set_gate(now, want_hold);
        return;
    }
    hs = H(H_STATE);
    if (hs == 2) {
        double dt = now - C.last_it;
        int pb3;
        uint32_t hc;
        C.last_it = now;
        if (!C.setup_done) { held_setup(now); return; }
        if (tripwire(now, dt, &pb3)) return;
        if (pb3) C.paused = 1;
        else if (C.paused) { C.paused = 0; C.unpause_t = now; }
        follow_pass(now, dt, pb3);
        hc = H(H_CALLS);
        if (early_abandon()) read_hb();
        else if (!C.have_calls || hc != C.calls) { C.have_calls = 1; C.calls = hc; C.calls_t = now; C.calls_tick = V.tk; C.calls_tick_ok = V.tk_ok; }
        else if (!C.abandoned && V.tk_ok && C.calls_tick_ok && now - C.calls_t >= ABANDON_S && V.tk - C.calls_tick >= ABANDON_TICKS)
            if (abandon(2, "the held player has not been called for 2 s while the game runs -- ABANDON", 0, 0, C.calls_tick, 1)) read_hb();
        hs = H(H_STATE);
    }
    if (P.active && !P.done && (hs != 2 || C.rel_sent || C.abandoned)) duck_end("the hold ended in mid-line");
    if (hs >= 3 && C.released_at == 0 && !C.abandoned) just_released(now);
    if (hs == 3 && !C.abandoned) { muting(now); hs = H(H_STATE); }
    if (hs == 4 && (!C.early || stopping || early_gate())) finalize_hold(now, want_hold, stopping);     /* a stop leaves it in DONE */
}

double voice_sleep(void)
{
    if (V.stalled) return 0.25;
    if (C.on && H(H_STATE) == 2) return C.paused ? 0.04 : 0.008;
    return C.on && H(H_STATE) == 3 ? 0.004 : 0.008;
}

/* ================================================================ restore: never throws, always over a fresh connection */
static dbg_t R;

static int reconnect(void)
{
    int i;
    dbg_close(&R);
    for (i = 0; i < 8; i++) {
        if (!dbg_open(&R, plat_host(), plat_port(), 15)) return 1;
        plat_sleep(0.5);
    }
    logf_("restore: no connection to ps5debug (%s)", R.err);
    return 0;
}
/* probe wretry: write + verify; any error closes that connection and opens a fresh one */
static int rwrite(uint64_t a, const void *d, size_t n, const char *what)
{
    uint8_t b[8];
    unsigned ref = gate.refused;
    int i;
    for (i = 0; i < 8; i++) {
        if (!R.dead) {
            if (!dbg_write(&R, S.pid, a, d, n) && !dbg_read(&R, S.pid, a, b, n) && !memcmp(b, d, n)) return 1;
            if (gate.refused != ref) { logf_("restore: %s", gate.last); return 0; }
            logf_("restore: %s attempt %d failed: %s", what, i + 1, R.dead ? R.err : "read-back mismatch");
        }
        if (R.dead && !reconnect()) return 0;
        plat_sleep(0.3);
    }
    return 0;
}
static int rread(uint64_t a, void *d, size_t n)
{
    int i;
    for (i = 0; i < 8; i++) {
        if (!R.dead && !dbg_read(&R, S.pid, a, d, n)) return 1;
        if (!reconnect()) return 0;
        plat_sleep(0.1);
    }
    return 0;
}

static int post_check(void)
{
    static const uint32_t zr[16][2] = { { 0x04, 0x10 }, { 0x30, 0x3C }, { 0x40, 0x44 }, { 0x44, 0x50 }, { 0x54, 0x58 }, { 0x60, 0x80 },
        { 0xA0, 0x100 }, { 0x2100, 0x2200 }, { 0x22B8, 0x3000 }, { 0x3004, 0x3100 }, { 0x4100, 0x4200 }, { 0x43F4, 0x4400 },
        { 0x45F4, 0x4600 }, { 0x4610, H_PLAN }, { H_DUCK + 4, H_DCNT }, { H_DCNT + 0x400, TAB_SZ } };
    static uint8_t st[TAB_SZ], b[0x10000], cv[sizeof CAVE7];
    uint32_t o, k, bad = 0;
    for (o = 0; o < TAB_SZ; o += 0x4000) if (!rread(V.state + o, st + o, 0x4000)) return -1;
    for (o = 0; o < RING_SZ; o += 0x10000) {
        if (!rread(V.ring + o, b, 0x10000)) return -1;
        if (fly_len && fly_off < o + 0x10000 && o < fly_off + fly_len) {        /* the write that failed: not judged */
            uint32_t a = fly_off > o ? fly_off - o : 0, e = fly_off + fly_len - o;
            if (e > 0x10000) e = 0x10000;
            memcpy(b + a, mirror + o + a, e - a);
        }
        if (memcmp(b, mirror + o, 0x10000)) { logf_("post-run check: PCM differs at +%#x", o); bad = 1; }
    }
    if (!rread(V.code + CAVE_OFF, cv, sizeof cv)) return -1;
    if (memcmp(cv, CAVE7, sizeof cv)) { logf_("post-run check: cave bytes differ"); bad = 1; }
    for (k = 0; k < 16; k++)
        for (o = zr[k][0]; o < zr[k][1]; o++) if (st[o]) { logf_("post-run check: state +%#x is not zero", o); bad = 1; break; }
    if ((r64(st + H_RESWP) && r64(st + H_RESWP) != V.res_wp) || (r64(st + H_RESBUF) && r64(st + H_RESBUF) != V.res_buf)) {
        logf_("post-run check: resume words differ"); bad = 1;     /* zero, or (their clear failed) exactly what we wrote */
    }
    if (r32(st + H_DUCK) && r32(st + H_DUCK) != V.dseq) { logf_("post-run check: duck_seq differs"); bad = 1; }
    for (k = 0; k < 2; k++)
        if (V.plan_fly != 1 + (int)k && memcmp(st + H_PLAN + PLAN_LEN * k, V.plan[k], PLAN_LEN)) { logf_("post-run check: radio plan %u differs", k); bad = 1; }
    if (memcmp(st + TAB_OFF, ROWS, sizeof ROWS)) { logf_("post-run check: row table differs"); bad = 1; }
    if (r64(st + O_BUFLO) != V.buf_lo || r64(st + O_BUFHI) != V.buf_hi) { logf_("post-run check: buffer range differs"); bad = 1; }
    if ((fly_lim != 0 && r32(st + O_LIM) != V.lims[0]) || r32(st + O_LIM + 4) != 0 || (fly_lim != 1 && r32(st + O_LIM + 8) != V.lims[1])
        || r32(st + O_LIM + 12) != HALF) {
        logf_("post-run check: clip limits differ"); bad = 1;
    }
    logf_("cave counters: calls %u inactive %u noslot %u rej_buf %u rej_prefix %u lost_claim %u full %u noout %u claims_refused %u paused_calls %u",
          r32(st), r32(st + 0x10), r32(st + 0x1C), r32(st + 0x20), r32(st + 0x24), r32(st + 0x28), r32(st + 0x2C), r32(st + 0x50),
          r32(st + H_REFUSED), r32(st + MPC_OFF));
    if (V.dn) duck_counters(st + H_DCNT, "since then");
    return bad ? 1 : 0;
}

static int restore_core(int check)
{
    static const uint32_t z4, one = 1;
    static const uint64_t genf = GENF, z8;
    uint64_t slot = 0;
    uint8_t rw[16];
    uint32_t hs = 9, ver = 1;
    uint8_t nb[16];
    int ok_ver, ok_vt, calm = 0;
    double t;
    logf_("restore: fresh connection");
    R.fd = -1; R.dead = 1;
    if (!reconnect()) return 0;
    /* only a game that still carries our mark is written to */
    if (!rread(VT, &slot, 8)) return 0;
    if (slot != V.code + CAVE_OFF) {
        if (!rread(V.code + NONCE_OFF, nb, 16) || memcmp(nb, V.nonce, 16)) {
            logf_("restore: vtable slot %#llx and no nonce: this is not the game we armed, nothing written", ULL(slot));
            dbg_close(&R);
            V.soft = 0;
            return slot == GENF;
        }
    }
    /* the resume words first (also those of a program that died): from here on no line is claimed in its middle */
    if (rread(V.state + H_RESWP, rw, 16) && (r64(rw) || r64(rw + 8)) && rwrite(V.state + H_RESWP, &z8, 8, "resume_wp=0")
        && rwrite(V.state + H_RESBUF, &z8, 8, "resume_buf=0")) {
        V.res_wp = V.res_buf = 0;
        logf_("restore: resume words cleared");
    }
    if (V.mode == HOLD) {
        /* always release first (also a claim that lands now), then wait until the cave has muted the line */
        double row_len = C.on && C.row < NROWS ? row_samples(C.row) / RATE : 3.5, wait = row_len + 1.0 < 4.5 ? row_len + 1.0 : 4.5;
        rwrite(V.state + H_REL, &one, 4, "release");
        for (t = plat_now(); plat_now() - t < wait; plat_sleep(0.012)) {
            if (!rread(V.state + H_STATE, &hs, 4)) break;
            calm = hs == 0 || hs == 4 ? calm + 1 : 0;
            if (calm >= 2) break;
        }
        logf_("restore: hold released, state %s", STN(hs));
    }
    /* the radio drop last, right before ver = 0 (also that of a program that died): until then a plan ends as it was written */
    if (rread(V.state + H_DUCK, rw, 4) && r32(rw) && rwrite(V.state + H_DUCK, &z4, 4, "duck_seq=0")) {
        V.dseq = 0;
        logf_("restore: radio drop off");
    }
    ok_ver = rwrite(CENS + 0x10, &z4, 4, "ver=0");
    ok_vt = rwrite(VT, &genf, 8, "vtable");
    if (!rread(CENS + 0x10, &ver, 4) || !rread(VT, &slot, 8)) { ok_ver = 0; ver = 1; }
    logf_("restore: vtable %#llx (%s), ver %#x (%s)", ULL(slot), slot == GENF ? "original" : "STILL HOOKED", ver, ver ? "NOT cleared" : "cleared");
    if (!(ok_ver && ok_vt && ver == 0 && slot == GENF)) { dbg_close(&R); return 0; }
    V.mode = 0;
    if (check) {
        int k = post_check();
        logf_("restore: post-run check %s", k == 0 ? "OK" : k < 0 ? "not readable" : "STRAY WRITE?");
        if (k) V.soft = 0;
        if (k > 0) arena_save(S.pid, V.code, V.state, V.ring, V.nonce, 0);      /* never reuse these arenas */
    }
    dbg_close(&R);
    return 1;
}

int voice_restore(void)
{
    int ok = restore_core(1);
    if (ok) V.armed = 0;
    return ok;
}
