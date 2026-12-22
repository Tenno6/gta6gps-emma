/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* Clip playback policy (navproto/audio.py SimSink): one clip at a time, one waiting slot, a newer
 * callout of the same or higher priority replaces the waiting one, waiting callouts older than
 * MAX_WAIT s are dropped (except arrival / status). Busy time = the clip's catalogue duration.
 * No audio here: starting a clip is reported to the caller as a speak event. */
#ifndef SPEAKER_H
#define SPEAKER_H
#include "announcer.h"

enum { SPK_PLAY = 0, SPK_LOG_ONLY, SPK_DROPPED };

typedef struct {
    int what;               /* SPK_* */
    double now;             /* when the clip starts / is dropped */
    double delay;           /* how long it waited (s) */
    nav_callout_t c;
} nav_speak_t;

typedef struct {
    double busy_until;
    int has_waiting;
    nav_callout_t waiting;
} nav_speaker_t;

void nav_speaker_reset(nav_speaker_t *sp);
int nav_speaker_busy(const nav_speaker_t *sp, double now);
/* Each returns 0 or 1 events written to *ev. */
int nav_speaker_say(nav_speaker_t *sp, const nav_callout_t *c, double now, nav_speak_t *ev);
int nav_speaker_tick(nav_speaker_t *sp, double now, nav_speak_t *ev);

#endif
