/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "timer.h"

bool CoreTimerUpdate(CoreTimer *timer, float dt)
{
    if (!timer || !timer->running)
        return false;
    timer->left -= dt;
    if (timer->left >= 0.0f)
        return false;
    /* Rescheduled before anyone hears of it, so a caller that restarts or stops it wins. */
    if (timer->oneShot)
        timer->running = false;
    else
        timer->left += timer->wait;
    return true;
}