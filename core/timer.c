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
       countdown backwards; a non-finite or non-positive wait makes the period meaningless (NaN
       comparisons fire forever, +Inf never fires, zero/negative fire every step). Refuse all of
       them without touching the timer. */
    if (!isfinite(dt) || dt <= 0.0f || !isfinite(timer->wait) || timer->wait <= 0.0f)
        return false;
    /* A poisoned countdown restarts from a full period rather than spreading NaN. */
    if (!isfinite(timer->left))
        timer->left = timer->wait;
    timer->left -= dt;
    /* Timeout at left <= 0, Godot's rule: landing exactly on zero fires on that step, not one
       tick late every period. */
    if (timer->left > 0.0f)
        return false;
    /* Rescheduled before anyone hears of it, so a caller that restarts or stops it wins. */
    if (timer->oneShot)
        timer->running = false;
    else if (timer->left <= 0.0f)
    {
        /* A stall longer than one period resyncs in O(1), reporting one timeout rather than
           firing once per frame until the backlog is paid off: fmodf folds any dt/wait ratio
           (even 1e12/1e-6) into a single remainder inside the next period. */
        float rem = fmodf(-timer->left, timer->wait);
        if (!isfinite(rem) || rem < 0.0f)
            rem = 0.0f;
        timer->left = timer->wait - rem;
        if (!(timer->left > 0.0f) || !isfinite(timer->left))
            timer->left = timer->wait;
    }
    return true;
}
