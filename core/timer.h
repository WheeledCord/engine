/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#ifndef CORE_TIMER_H
#define CORE_TIMER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Something that happens after a while, as an event rather than a countdown a game keeps itself.
   A timer counts down as its owner steps it and reports a timeout when it runs out, then starts
   again unless it is one-shot -- the same order Godot's Timer uses (scene/main/timer.cpp).
   Set wait in seconds and the one-shot flag, then start it running with left = wait. */
typedef struct CoreTimer
{
    float wait;     /* seconds from start to timeout */
    float left;     /* seconds still to go */
    bool oneShot;   /* stop after one timeout instead of starting again */
    bool running;
} CoreTimer;

/* Advances a running timer by dt seconds and reports whether it timed out on this step. A
   repeating timer is rescheduled before the timeout is reported, so a caller that restarts or
   stops it in response wins; a one-shot stops. NULL or stopped timers answer false. */
bool CoreTimerUpdate(CoreTimer *timer, float dt);

#endif
