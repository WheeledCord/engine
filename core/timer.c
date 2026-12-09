/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "timer.h"
#include <math.h>

bool CoreTimerUpdate(CoreTimer *timer, float dt)
{
    if (!timer || !timer->running)
        return false;
    /* A non-finite or negative dt would poison left (NaN fires every frame forever) or run the
       countdown backwards; refuse it without touching the timer. */
    if (!isfinite(dt) || dt < 0.0f)
        return false;
    timer->left -= dt;
    /* Timeout at left <= 0, Godot's rule: landing exactly on zero fires on that step, not one
       tick late every period. */
    if (timer->left > 0.0f)
        return false;
    /* Rescheduled before anyone hears of it, so a caller that restarts or stops it wins. */
    if (timer->oneShot)
        timer->running = false;
    else
    {
        /* A stall longer than one period resyncs in a single step, reporting one timeout rather
           than firing once per frame until the backlog is paid off. */
        do { timer->left += timer->wait; } while (timer->left <= 0.0f && timer->wait > 0.0f);
    }
    return true;
}