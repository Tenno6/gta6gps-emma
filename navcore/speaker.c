/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
#include "speaker.h"

#define MAX_WAIT 3.0

void nav_speaker_reset(nav_speaker_t *sp)
{
    sp->busy_until = 0.0;
    sp->has_waiting = 0;
}

int nav_speaker_busy(const nav_speaker_t *sp, double now)
{
    return now < sp->busy_until;
}

static int start(nav_speaker_t *sp, const nav_callout_t *c, double now, double delay, nav_speak_t *ev)
{
    double dur = c->phrase.clip >= 0 ? nav_clips[c->phrase.clip].seconds : 0.0;
    sp->busy_until = now + dur;
    ev->what = SPK_PLAY;
    ev->now = now;
    ev->delay = delay;
    ev->c = *c;
    return 1;
}

int nav_speaker_say(nav_speaker_t *sp, const nav_callout_t *c, double now, nav_speak_t *ev)
{
    if (c->phrase.clip < 0) {
        ev->what = SPK_LOG_ONLY;
        ev->now = now;
        ev->delay = 0.0;
        ev->c = *c;
        return 1;
    }
    if (!nav_speaker_busy(sp, now) && !sp->has_waiting)
        return start(sp, c, now, 0.0, ev);
    if (!sp->has_waiting || c->priority >= sp->waiting.priority) {
        sp->waiting = *c;
        sp->has_waiting = 1;
    }
    return 0;
}

int nav_speaker_tick(nav_speaker_t *sp, double now, nav_speak_t *ev)
{
    if (sp->has_waiting && !nav_speaker_busy(sp, now)) {
        nav_callout_t c = sp->waiting;
        double delay = now - c.t;
        sp->has_waiting = 0;
        if (delay > MAX_WAIT && c.priority < 3 && c.call != CALL_STATUS) {
            ev->what = SPK_DROPPED;
            ev->now = now;
            ev->delay = -delay;
            ev->c = c;
            return 1;
        }
        return start(sp, &c, now, delay, ev);
    }
    return 0;
}
