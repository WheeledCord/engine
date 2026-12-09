/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* The headless half of the engine, linked with libtrench_sim alone: no raylib, no GL, no X11, no
   window. Everything here runs on a server with no display at all. */
#include "core/bin_assets.h"
#include "core/canvas.h"
#include "core/collision2d.h"
#include "core/file.h"
#include "core/iso_grid.h"
#include "core/mealy_net.h"
#include "core/mealy_tick.h"
#include "core/net_clock.h"
#include "core/network.h"
#include "core/rig_file.h"
#include "core/timer.h"
#include "core/transform.h"
#include "core/trench_schema_gen.h"
#include "core/trench_verified.h"
#include "game_ext_gen.h"
#include "game_ext_gen.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static void Check(bool ok, const char *what)
{
    if (!ok)
    {
        failures++;
        printf("FAIL: %s\n", what);
    }
}
/* ---- TrenchCanvas: skinless auto-layout, scissor clips and reverse-Z pointer state ------------ */
static CanvasInput CanvasMouse(float x, float y, bool pressed, bool down, bool released)
{
    CanvasInput in = {0};
    in.mouseX = x;
    in.mouseY = y;
    in.mousePressed = pressed;
    in.mouseDown = down;
    in.mouseReleased = released;
    return in;
}

static bool CanvasRectIs(CanvasRect r, float x, float y, float w, float h)
{
    return fabsf(r.x - x) < 0.01f && fabsf(r.y - y) < 0.01f &&
           fabsf(r.width - w) < 0.01f && fabsf(r.height - h) < 0.01f;
}

static void CanvasHeadlessChecks(void)
{
    TrenchCanvas *c = CanvasCreate(64 * 1024);
    Check(c != NULL, "a canvas allocates headlessly");
    if (!c)
        return;
    CanvasId panel = CanvasHashStr("panel");
    CanvasId a = CanvasHashStr("a");
    CanvasId b = CanvasHashStr("b");
    CanvasId leaf = CanvasHashStr("leaf");
    CanvasId btn = CanvasHashStr("btn");
    Check(panel == CanvasHashStr("panel") && panel != CanvasHashStr("other"),
          "string ids hash deterministically and apart");
    Check(CanvasHashU32(panel, 7) == CanvasHashU32(panel, 7) &&
              CanvasHashU32(panel, 7) != CanvasHashU32(panel, 8),
          "u32 id chaining is deterministic and distinguishes its value");

    /* Fixed sizes, padding and gaps in a column: children stack from the padded top-left. */
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    Check(CanvasBoxBegin(c, panel, (CanvasStyle){.axis = CANVAS_AXIS_COLUMN, .width = 300, .height = 200,
                                                 .padLeft = 10, .padTop = 10, .padRight = 10, .padBottom = 10,
                                                 .gap = 8}),
          "a fixed panel box begins");
    Check(CanvasBoxBegin(c, a, (CanvasStyle){.width = 100, .height = 40}), "a fixed child begins");
    CanvasBoxEnd(c);
    Check(CanvasBoxBegin(c, b, (CanvasStyle){.width = 100, .height = 40}), "a second fixed child begins");
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, panel), 0, 0, 300, 200), "a fixed box keeps its exact size at the origin");
    Check(CanvasRectIs(CanvasGetRect(c, a), 10, 10, 100, 40), "padding insets the first child");
    Check(CanvasRectIs(CanvasGetRect(c, b), 10, 58, 100, 40), "the gap separates stacked children");

    /* Row flex: a fixed child keeps its size, grow weights share what is left after gaps. */
    CanvasId row = CanvasHashStr("row");
    CanvasId fixed = CanvasHashStr("fixed");
    CanvasId g1 = CanvasHashStr("g1");
    CanvasId g2 = CanvasHashStr("g2");
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    Check(CanvasBoxBegin(c, row, (CanvasStyle){.axis = CANVAS_AXIS_ROW, .width = 400, .height = 100, .gap = 10}),
          "a row box begins");
    CanvasBoxBegin(c, fixed, (CanvasStyle){.width = 100, .height = 50});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, g1, (CanvasStyle){.width = 0, .height = 50, .grow = 1});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, g2, (CanvasStyle){.width = 0, .height = 50, .grow = 2});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    /* 400 - 100 fixed - 2 gaps of 10 = 280 shared 1:2. */
    Check(CanvasRectIs(CanvasGetRect(c, fixed), 0, 0, 100, 50), "a fixed row child keeps its width");
    Check(CanvasRectIs(CanvasGetRect(c, g1), 110, 0, 280.0f / 3, 50), "grow weight 1 takes a third of the remainder");
    Check(CanvasRectIs(CanvasGetRect(c, g2), 110 + 280.0f / 3 + 10, 0, 560.0f / 3, 50),
          "grow weight 2 takes two thirds after the gap");

    /* Column flex shares height the same way. */
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    CanvasBoxBegin(c, panel, (CanvasStyle){.axis = CANVAS_AXIS_COLUMN, .width = 100, .height = 300, .gap = 5});
    CanvasBoxBegin(c, fixed, (CanvasStyle){.width = 100, .height = 50});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, g1, (CanvasStyle){.width = 100, .height = 0, .grow = 1});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, g2, (CanvasStyle){.width = 100, .height = 0, .grow = 2});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, g1), 0, 55, 100, 80), "column grow weight 1 takes a third of the height");
    Check(CanvasRectIs(CanvasGetRect(c, g2), 0, 140, 100, 160), "column grow weight 2 takes two thirds");

    /* Negative sizes are fractions of the parent's padded inner size. */
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    CanvasBoxBegin(c, panel, (CanvasStyle){.width = 300, .height = 200,
                                           .padLeft = 10, .padTop = 10, .padRight = 10, .padBottom = 10});
    CanvasBoxBegin(c, a, (CanvasStyle){.width = -0.5f, .height = -0.5f});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, a), 10, 10, 140, 90), "-0.5 sizes to half the parent's inner size");

    /* Zero sizes fit the children: max width, summed heights, gaps and padding included. */
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    CanvasBoxBegin(c, panel, (CanvasStyle){.axis = CANVAS_AXIS_COLUMN, .width = 0, .height = 0,
                                           .padLeft = 5, .padTop = 5, .padRight = 5, .padBottom = 5, .gap = 4});
    CanvasBoxBegin(c, a, (CanvasStyle){.width = 100, .height = 30});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, b, (CanvasStyle){.width = 60, .height = 20});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, panel), 0, 0, 110, 64), "a fit-children box wraps its children plus padding and gap");
    Check(CanvasRectIs(CanvasGetRect(c, a), 5, 5, 100, 30) && CanvasRectIs(CanvasGetRect(c, b), 5, 39, 60, 20),
          "fit-children lays its children out from the padded corner");

    /* Nested clips intersect: the leaf's scissor is the overlap of every clipping ancestor. */
    CanvasId outer = CanvasHashStr("outer");
    CanvasId middle = CanvasHashStr("middle");
    CanvasBegin(c, 640, 480, CanvasMouse(25, 25, false, false, false));
    CanvasBoxBegin(c, outer, (CanvasStyle){.width = 200, .height = 150, .clip = true});
    CanvasBoxBegin(c, middle, (CanvasStyle){.width = 160, .height = 120, .clip = true});
    CanvasBoxBegin(c, leaf, (CanvasStyle){.width = 250, .height = 50, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, middle), 0, 0, 160, 120), "the middle clip box keeps its fixed size");
    Check(CanvasRectIs(CanvasGetRect(c, leaf), 0, 0, 250, 50), "the leaf keeps its fixed size inside the clips");
    Check(CanvasRectIs(CanvasGetClip(c, leaf), 0, 0, 160, 50), "nested clips intersect into one scissor rect");
    Check(CanvasHovered(c, leaf), "a pointer inside the leaf and every clip hovers it");

    /* A pointer inside the rect but outside the clip must not hover. */
    CanvasBegin(c, 640, 480, CanvasMouse(180, 25, false, false, false));
    CanvasBoxBegin(c, outer, (CanvasStyle){.width = 200, .height = 150, .clip = true});
    CanvasBoxBegin(c, middle, (CanvasStyle){.width = 160, .height = 120, .clip = true});
    CanvasBoxBegin(c, leaf, (CanvasStyle){.width = 250, .height = 50, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(!CanvasHovered(c, leaf), "a pointer outside the clip rect does not hover, even inside the box rect");

    /* Scroll offsets move the content and the scissor follows the moved rect. */
    CanvasBegin(c, 640, 480, CanvasMouse(225, 25, false, false, false));
    CanvasBoxBegin(c, outer, (CanvasStyle){.width = 200, .height = 150, .clip = true, .scrollX = 20, .scrollY = 10});
    CanvasBoxBegin(c, leaf, (CanvasStyle){.width = 250, .height = 50, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    CanvasRect lr = CanvasGetRect(c, leaf);
    CanvasRect clip = CanvasGetClip(c, leaf);
    Check(fabsf(fabsf(lr.x) - 20) < 0.01f && fabsf(fabsf(lr.y) - 10) < 0.01f,
          "scrollX/scrollY offset the scrolled content by exactly their amounts");
    float cx = fmaxf(lr.x, 0);
    float cy = fmaxf(lr.y, 0);
    float cw = fminf(lr.x + lr.width, 200) - cx;
    float ch = fminf(lr.y + lr.height, 150) - cy;
    Check(CanvasRectIs(clip, cx, cy, fmaxf(cw, 0), fmaxf(ch, 0)), "the scissor follows the scrolled rect");
    Check(!CanvasHovered(c, leaf), "a scrolled pointer outside the clip does not hover");
    CanvasBegin(c, 640, 480, CanvasMouse(25, 25, false, false, false));
    CanvasBoxBegin(c, outer, (CanvasStyle){.width = 200, .height = 150, .clip = true, .scrollX = 20, .scrollY = 10});
    CanvasBoxBegin(c, leaf, (CanvasStyle){.width = 250, .height = 50, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasHovered(c, leaf), "a scrolled pointer inside the clip still hovers");

    /* Reverse-Z hit-testing: the higher zLayer wins; at equal zLayer the later box wins. */
    CanvasId base = CanvasHashStr("base");
    CanvasId overlay = CanvasHashStr("overlay");
    CanvasBegin(c, 640, 480, CanvasMouse(50, 50, false, false, false));
    CanvasBoxBegin(c, base, (CanvasStyle){.width = 100, .height = 100, .zLayer = 0, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, overlay, (CanvasStyle){.width = 100, .height = 100, .zLayer = 10, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasHovered(c, overlay) && !CanvasHovered(c, base), "a zLayer 10 overlay wins over zLayer 0");
    Check(CanvasCapturesMouse(c), "an interactive box under the pointer captures the mouse");
    CanvasBegin(c, 640, 480, CanvasMouse(50, 50, false, false, false));
    CanvasBoxBegin(c, base, (CanvasStyle){.width = 100, .height = 100, .zLayer = 3, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, overlay, (CanvasStyle){.width = 100, .height = 100, .zLayer = 3, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasHovered(c, overlay) && !CanvasHovered(c, base), "at equal zLayer the later box wins");
    CanvasBegin(c, 640, 480, CanvasMouse(500, 500, false, false, false));
    CanvasBoxBegin(c, base, (CanvasStyle){.width = 100, .height = 100, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(!CanvasHovered(c, base) && !CanvasCapturesMouse(c), "a pointer off every box hovers nothing");

    /* Press, drag inside, release inside: active through the drag, clicked for exactly one frame. */
    CanvasBegin(c, 640, 480, CanvasMouse(50, 20, true, true, false));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasActive(c, btn) && !CanvasClicked(c, btn), "a press makes the button active without clicking");
    CanvasBegin(c, 640, 480, CanvasMouse(60, 25, false, true, false));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasActive(c, btn) && !CanvasClicked(c, btn), "dragging inside keeps the button active");
    CanvasBegin(c, 640, 480, CanvasMouse(60, 25, false, false, true));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasClicked(c, btn) && !CanvasActive(c, btn), "release inside fires the click for one frame");
    CanvasBegin(c, 640, 480, CanvasMouse(60, 25, false, false, false));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(!CanvasClicked(c, btn), "the click does not repeat on the next frame");

    /* Release outside clears the active state without a click. */
    CanvasBegin(c, 640, 480, CanvasMouse(50, 20, true, true, false));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    CanvasBegin(c, 640, 480, CanvasMouse(300, 300, false, true, false));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    CanvasBegin(c, 640, 480, CanvasMouse(300, 300, false, false, true));
    CanvasBoxBegin(c, btn, (CanvasStyle){.width = 100, .height = 40, .interactive = true});
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(!CanvasClicked(c, btn) && !CanvasActive(c, btn), "release outside clears active without a click");
    CanvasDestroy(c);

    /* Arena exhaustion: 5,000 boxes into 2 KB never crashes, and the next frame recovers. */
    c = CanvasCreate(2048);
    Check(c != NULL, "a tiny canvas allocates");
    if (!c)
        return;
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    for (uint32_t i = 0; i < 5000; i++)
    {
        CanvasBoxBegin(c, CanvasHashU32(1, i), (CanvasStyle){.width = 10, .height = 10});
        CanvasBoxEnd(c);
    }
    CanvasEnd(c);
    Check(true, "5,000 boxes into a 2 KB arena survive with matching ends");
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    Check(CanvasBoxBegin(c, panel, (CanvasStyle){.width = 100, .height = 40}), "the arena recovers on the next frame");
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, panel), 0, 0, 100, 40), "the recovered frame lays out normally");
    CanvasDestroy(c);

    /* Non-finite styles: refused outright, and each paired End still unwinds, so the tree stays
       balanced and the next sibling lays out normally. */
    c = CanvasCreate(64 * 1024);
    Check(c != NULL, "a canvas allocates for the style checks");
    if (!c)
        return;
    CanvasBegin(c, 640, 480, CanvasMouse(0, 0, false, false, false));
    Check(CanvasBoxBegin(c, panel, (CanvasStyle){.width = 200, .height = 200}), "a parent box opens");
    Check(!CanvasBoxBegin(c, a, (CanvasStyle){.width = NAN, .height = 10}), "a NaN width is refused");
    CanvasBoxEnd(c);
    Check(!CanvasBoxBegin(c, leaf, (CanvasStyle){.width = 10, .height = 10, .scrollY = INFINITY}),
          "an infinite scroll is refused");
    CanvasBoxEnd(c);
    Check(CanvasBoxBegin(c, b, (CanvasStyle){.width = 50, .height = 20}), "the sibling after refused boxes still opens");
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
    Check(CanvasRectIs(CanvasGetRect(c, b), 0, 0, 50, 20), "the tree stays balanced after refused styles");
    CanvasDestroy(c);
}
static void FileChecks(void)
{
    const char *path = "headless_sim_file.txt";
    CoreAtomicFile atomic;
    FILE *file = CoreAtomicBegin(&atomic, path);
    Check(file != NULL, "an atomic save opens its temporary");
    if (file)
        fputs("headless\n", file);
    Check(CoreAtomicCommit(&atomic, true), "a successful atomic save replaces the destination");
    char *text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the saved text reads back whole");
    CoreFreeFile(text);
    /* A failed save leaves the old file intact and takes the temporary with it. */
    file = CoreAtomicBegin(&atomic, path);
    if (file)
        fputs("interrupted", file);
    Check(!CoreAtomicCommit(&atomic, false), "a failed atomic save does not replace the destination");
    text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the old file survives a failed save");
    CoreFreeFile(text);
    Check(CoreReadFile("headless_sim_no_such_file") == NULL, "a missing file reads as NULL");
    remove(path);
    remove("headless_sim_file.txt.tmp");
}
static void GridChecks(void)
{
    IsoHex origin = {0, 0};
    Check(IsoHexDistance(origin, origin) == 0, "a hex is no steps from itself");
    for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
    {
        IsoHex neighbour = IsoHexNeighbour(origin, (IsoDir)dir);
        Check(IsoHexDistance(origin, neighbour) == 1, "every neighbour is one step away");
        Check(IsoHexDistance(neighbour, origin) == 1, "hex distance is symmetric");
    }
}
static void TransformChecks(void)
{
    Matrix m = TransformMatrix(TransformIdentity());
    Check(fabsf(m.m0 - 1) < 1e-6f && fabsf(m.m5 - 1) < 1e-6f && fabsf(m.m10 - 1) < 1e-6f &&
              fabsf(m.m15 - 1) < 1e-6f && fabsf(m.m12) < 1e-6f && fabsf(m.m13) < 1e-6f &&
              fabsf(m.m14) < 1e-6f,
          "an identity transform makes an identity matrix");
    Transform t = TransformIdentity();
    t.translation = (Vector3){1, 2, 3};
    m = TransformMatrix(t);
    Check(fabsf(m.m12 - 1) < 1e-6f && fabsf(m.m13 - 2) < 1e-6f && fabsf(m.m14 - 3) < 1e-6f,
          "translation lands in the matrix's last column");
}
static void NetClockChecks(void)
{
    CoreNetClock clock;
    Check(CoreNetClockInit(&clock, 60, 20), "a server clock starts at 60 ticks and 20 snapshots");
    Check(!CoreNetClockInit(&clock, 0, 20), "a zero tick rate is refused");
    Check(CoreNetClockInit(&clock, 60, 20), "the clock restarts after a refusal");
    Check(CoreNetClockAdvance(&clock, 1.0 / 60.0, 10) == 1, "one sixtieth of a second is one tick");
    Check(CoreNetClockAdvance(&clock, 0.5, 4) == 4, "a stall is capped at the ceiling");
    Check(CoreNetClockNow() >= 0, "monotonic time needs no window");

    /* Tick wrap: uint32 ticks roll over, and a signed difference must read that as forward. */
    CoreNetInterpolator interp;
    Check(CoreNetInterpolatorInit(&interp, 60, 20), "an interpolator starts");
    CoreNetInterpolatorSnapshot(&interp, UINT32_MAX - 1u);
    CoreNetInterpolatorSnapshot(&interp, 2u);
    Check(interp.latestTick == 2.0, "a tick that wraps past zero reads as forward progress");
    CoreNetInterpolatorSnapshot(&interp, UINT32_MAX - 5u);
    Check(interp.latestTick == 2.0, "a reordered pre-wrap packet does not drag the clock back");
}
static void TimerChecks(void)
{
    CoreTimer t = {.wait = 1.0f, .left = 1.0f, .running = true};
    Check(!CoreTimerUpdate(&t, 0.5f), "half a period does not fire");
    Check(CoreTimerUpdate(&t, 0.5f), "landing exactly on zero fires on that step, not one late");
    Check(t.running && t.left > 0.0f && t.left <= 1.0f, "a repeating timer reschedules before reporting");
    /* A stall longer than one period resyncs in a single step: one timeout, not a burst. */
    t.left = 1.0f;
    Check(CoreTimerUpdate(&t, 3.5f), "a stall past the period fires once");
    Check(fabsf(t.left - 0.5f) < 1e-6f, "the resync lands inside the next period");
    Check(!CoreTimerUpdate(&t, 0.25f), "no backlog burst fires on the following step");
    /* Poisoned dt is refused without touching the countdown. */
    float left = t.left;
    Check(!CoreTimerUpdate(&t, NAN) && t.left == left, "a NaN dt is refused");
    Check(!CoreTimerUpdate(&t, INFINITY) && t.left == left, "an infinite dt is refused");
    Check(!CoreTimerUpdate(&t, -1.0f) && t.left == left, "a negative dt is refused");
    CoreTimer one = {.wait = 0.5f, .left = 0.5f, .oneShot = true, .running = true};
    Check(CoreTimerUpdate(&one, 0.5f) && !one.running, "a one-shot stops after its timeout");
    Check(!CoreTimerUpdate(&one, 1.0f), "a stopped one-shot stays stopped");
    /* A non-positive or non-finite wait is a meaningless period: refused, not fired. */
    CoreTimer zero = {.wait = 0.0f, .left = 0.0f, .running = true};
    Check(!CoreTimerUpdate(&zero, 0.1f), "a zero-period timer is refused");
    CoreTimer bad = {.wait = NAN, .left = 1.0f, .running = true};
    Check(!CoreTimerUpdate(&bad, 0.1f), "a NaN wait is refused");
    bad.wait = INFINITY;
    Check(!CoreTimerUpdate(&bad, 0.1f), "an infinite wait is refused");
    bad.wait = -1.0f;
    Check(!CoreTimerUpdate(&bad, 0.1f), "a negative wait is refused");
    /* A poisoned countdown restarts from a full period instead of spreading NaN. */
    CoreTimer poisoned = {.wait = 1.0f, .left = NAN, .running = true};
    Check(!CoreTimerUpdate(&poisoned, 0.25f) && poisoned.left == 0.75f,
          "a NaN left restarts from a full period");
    /* O(1) resync: a dt/wait ratio of 1e18 must fold into one remainder, not loop ~forever. */
    CoreTimer tiny = {.wait = 1e-6f, .left = 1e-6f, .running = true};
    Check(CoreTimerUpdate(&tiny, 1e12f), "a huge dt over a tiny period fires once");
    Check(tiny.left > 0.0f && tiny.left <= tiny.wait,
          "the O(1) resync lands inside the next tiny period");
    Check(!CoreTimerUpdate(&tiny, 0.0f), "no backlog burst fires after the huge resync");
    CoreTimer once = {.wait = 1e-6f, .left = 1e-6f, .oneShot = true, .running = true};
    Check(CoreTimerUpdate(&once, 1e12f) && !once.running, "a one-shot huge stall fires once and stops");
}
static void Collision2DChecks(void)
{
    Collision2DWorld w;
    Check(Collision2DWorldInit(&w, 4, 8.0f), "a collision2d query world initializes");
    /* Box (0,0)-(10,4): horizontal penetration is measured against x=0/x=10, vertical against
       y=0/y=4. */
    Collision2DShape box = {COLLISION2D_AABB, {5, 2}, {5, 2}, 0};
    Collision2DHandle h = Collision2DWorldAdd(&w, box, (Collision2DFilter){1u, 1u}, NULL);
    Check(h.index != UINT32_MAX, "the box registers in the query world");
    Collision2DSweep s;
    /* A circle starting inside the box overlaps at fraction 0. The push-out normal must be the
       least-penetrated face, not an arbitrary fixed direction. */
    Check(Collision2DSweepCircle(&w, (Vector2){1, 2}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == -1.0f && s.normal.y == 0.0f,
          "an inside circle near the left face pushes out left");
    Check(Collision2DSweepCircle(&w, (Vector2){9, 2}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == 1.0f && s.normal.y == 0.0f,
          "an inside circle near the right face pushes out right");
    Check(Collision2DSweepCircle(&w, (Vector2){5, 0.5f}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == 0.0f && s.normal.y == -1.0f,
          "an inside circle near the top face pushes up");
    Check(Collision2DSweepCircle(&w, (Vector2){5, 3.5f}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == 0.0f && s.normal.y == 1.0f,
          "an inside circle near the bottom face pushes down");
    /* Dead centre: vertical penetration (2) beats horizontal (5); the top/bottom tie keeps the
       first candidate, so the answer is deterministic. */
    Check(Collision2DSweepCircle(&w, (Vector2){5, 2}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == 0.0f && s.normal.y == -1.0f,
          "a centred circle resolves ties to the first minimal face");
    /* Overlap with the centre outside the box still pushes away from the closest point. */
    Check(Collision2DSweepCircle(&w, (Vector2){-0.25f, 2}, 0.5f, (Vector2){0, 0}, 1u, &s) &&
              s.fraction == 0.0f && s.normal.x == -1.0f && s.normal.y == 0.0f,
          "an overlapping outside centre pushes away from the closest point");
    /* Regression: a genuine travel sweep still lands on the face at the right fraction. */
    Check(Collision2DSweepCircle(&w, (Vector2){-2, 2}, 0.5f, (Vector2){4, 0}, 1u, &s) &&
              fabsf(s.fraction - 0.375f) < 1e-6f && s.normal.x == -1.0f && s.normal.y == 0.0f,
          "a travel sweep hits the left face at the swept fraction");
    Collision2DWorldFree(&w);
}
static void RigChecks(void)
{
    /* A truncated .rig: the magic alone, then a header cut short. Both must be refused, leaving
       the rig zeroed, without touching anything a window would provide. */
    const char *path = "headless_sim_truncated.rig";
    FILE *file = fopen(path, "wb");
    Check(file != NULL, "the truncated rig fixture opens");
    if (file)
    {
        fwrite("RIGB", 1, 4, file);
        fclose(file);
    }
    CoreRigFile rig;
    Check(!CoreRigFileLoad(&rig, path), "a rig cut after its magic is refused");
    Check(!rig.bones && !rig.clips && rig.boneCount == 0, "a refused rig is left zeroed");
    CoreRigFileFree(&rig);
    file = fopen(path, "wb");
    if (file)
    {
        static const unsigned char partial[10] = {'R', 'I', 'G', 'B', 0, 0, 0, 0, 1, 0};
        fwrite(partial, 1, sizeof partial, file);
        fclose(file);
    }
    Check(!CoreRigFileLoad(&rig, path), "a rig with a truncated header is refused");
    CoreRigFileFree(&rig);
    Check(!CoreRigFileLoad(&rig, "headless_sim_no_such_rig"), "a missing rig is refused");
    remove(path);
}
/* ---- verified schema: the algebra proven in tools/trench-gen, exercised as C ------------------ */

static void HandleChecks(void)
{
    Check(TRENCH_HANDLE_NIL == 0u, "the nil handle is zero");
    Check(trench_handle_pack(0u, 0u) == TRENCH_HANDLE_NIL, "generation zero packs to nil");
    static const uint16_t gens[] = {1u, 2u, 0x07FFu, 0x0FFFu};
    static const uint32_t slots[] = {0u, 1u, 63u, 64u, 1023u, 0x000FFFFFu};
    for (size_t g = 0; g < sizeof gens / sizeof gens[0]; g++)
    {
        for (size_t s = 0; s < sizeof slots / sizeof slots[0]; s++)
        {
            uint32_t h = trench_handle_pack(gens[g], slots[s]);
            Check(trench_handle_slot(h) == slots[s], "a packed handle keeps its slot");
            Check(trench_handle_gen(h) == gens[g], "a packed handle keeps its generation");
            Check(h != TRENCH_HANDLE_NIL, "a live generation never packs to nil");
        }
    }
    /* Out-of-range inputs are masked, not trusted. */
    Check(trench_handle_pack(0x1234u, 0x001ABCDEu) == 0x234ABCDEu, "pack masks to 12 and 20 bits");
    Check(trench_handle_slot(0xFFFFFFFFu) == 0x000FFFFFu, "slot extraction masks to 20 bits");
    Check(trench_handle_gen(0xFFFFFFFFu) == 0x0FFFu, "generation extraction masks to 12 bits");
    /* Bump wraps 0xFFF -> 1 and never produces zero. */
    Check(trench_handle_bump_gen(0u) == 1u, "bumping zero starts at one");
    Check(trench_handle_bump_gen(1u) == 2u, "bumping advances the generation");
    Check(trench_handle_bump_gen(0x0FFEu) == 0x0FFFu, "bumping reaches the maximum");
    Check(trench_handle_bump_gen(0x0FFFu) == 1u, "the generation wraps 0xFFF to 1, never to 0");
    for (uint32_t g = 0u; g <= 0x0FFFu; g++)
    {
        uint16_t next = trench_handle_bump_gen((uint16_t)g);
        Check(next != 0u, "no generation bumps to zero");
        Check(next == (g == 0x0FFFu ? 1u : g + 1u), "bumping is successor modulo the wrap");
    }
}

static bool DrawKeySame(TrenchDrawKeyFields a, TrenchDrawKeyFields b)
{
    return a.pass == b.pass && a.layer == b.layer && a.translucent == b.translucent &&
           a.shader == b.shader && a.texture == b.texture && a.mesh == b.mesh && a.depth == b.depth;
}
static void DrawKeyRoundtrip(TrenchDrawKeyFields k, const char *what)
{
    Check(DrawKeySame(trench_draw_key_decode(trench_draw_key_encode(k)), k), what);
}
static void DrawKeyChecks(void)
{
    TrenchDrawKeyFields zero = {0, 0, false, 0, 0, 0, 0};
    DrawKeyRoundtrip(zero, "an all-zero opaque key roundtrips");
    zero.translucent = true;
    DrawKeyRoundtrip(zero, "an all-zero translucent key roundtrips");
    TrenchDrawKeyFields max_opaque = {15, 15, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    DrawKeyRoundtrip(max_opaque, "a maximal opaque key roundtrips");
    TrenchDrawKeyFields max_trans = {15, 15, true, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    DrawKeyRoundtrip(max_trans, "a maximal translucent key roundtrips");
    TrenchDrawKeyFields mixed = {3, 7, false, 123, 456, 789, 0x54321};
    DrawKeyRoundtrip(mixed, "a mixed opaque key roundtrips");
    mixed.translucent = true;
    DrawKeyRoundtrip(mixed, "a mixed translucent key roundtrips");
    /* Out-of-range fields are masked on encode; the masked key is the bijection's domain. */
    TrenchDrawKeyFields wild = {0xAB, 0xCD, false, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFFFFFFu};
    TrenchDrawKeyFields masked = {0x0B, 0x0D, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    Check(DrawKeySame(trench_draw_key_decode(trench_draw_key_encode(wild)), masked),
          "encode masks every field to its bit width");

    /* Ordering: pass, then layer, then opaque-before-translucent. */
    TrenchDrawKeyFields early_pass = {0, 15, true, 0x07FF, 0x0FFF, 0x0FFF, 0};
    TrenchDrawKeyFields late_pass = {1, 0, false, 0, 0, 0, 0x000FFFFF};
    Check(trench_draw_key_encode(early_pass) < trench_draw_key_encode(late_pass),
          "pass dominates every other field");
    TrenchDrawKeyFields layer0 = {2, 0, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields layer1 = {2, 1, false, 0, 0, 0, 0};
    Check(trench_draw_key_encode(layer0) < trench_draw_key_encode(layer1),
          "layer sorts after pass");
    TrenchDrawKeyFields opaque = {2, 3, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields trans = {2, 3, true, 0, 0, 0, 0};
    Check(trench_draw_key_encode(opaque) < trench_draw_key_encode(trans),
          "opaque draws sort before translucent draws in the same pass and layer");

    /* Opaque: state-first (shader, texture, mesh), depth front-to-back last. */
    TrenchDrawKeyFields shader1 = {2, 3, false, 1, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields shader2 = {2, 3, false, 2, 0, 0, 0};
    Check(trench_draw_key_encode(shader1) < trench_draw_key_encode(shader2),
          "opaque keys group by shader before depth");
    TrenchDrawKeyFields tex1 = {2, 3, false, 5, 1, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields tex2 = {2, 3, false, 5, 2, 0, 0};
    Check(trench_draw_key_encode(tex1) < trench_draw_key_encode(tex2),
          "opaque keys group by texture within a shader");
    TrenchDrawKeyFields mesh1 = {2, 3, false, 5, 7, 1, 0x000FFFFF};
    TrenchDrawKeyFields mesh2 = {2, 3, false, 5, 7, 2, 0};
    Check(trench_draw_key_encode(mesh1) < trench_draw_key_encode(mesh2),
          "opaque keys group by mesh within a texture");
    TrenchDrawKeyFields near = {2, 3, false, 5, 7, 9, 10};
    TrenchDrawKeyFields far = {2, 3, false, 5, 7, 9, 20};
    Check(trench_draw_key_encode(near) < trench_draw_key_encode(far),
          "opaque depth sorts front-to-back within a state group");

    /* Translucent: back-to-front depth first, then state grouping. */
    TrenchDrawKeyFields trans_far = {2, 3, true, 0, 0, 0, 100};
    TrenchDrawKeyFields trans_near = {2, 3, true, 0x07FF, 0x0FFF, 0x0FFF, 50};
    Check(trench_draw_key_encode(trans_far) < trench_draw_key_encode(trans_near),
          "translucent depth sorts back-to-front ahead of state");
    TrenchDrawKeyFields trans_shader1 = {2, 3, true, 1, 0x0FFF, 0x0FFF, 100};
    TrenchDrawKeyFields trans_shader2 = {2, 3, true, 2, 0, 0, 100};
    Check(trench_draw_key_encode(trans_shader1) < trench_draw_key_encode(trans_shader2),
          "translucent keys group by shader at equal depth");
    TrenchDrawKeyFields trans_tex1 = {2, 3, true, 5, 1, 0x0FFF, 100};
    TrenchDrawKeyFields trans_tex2 = {2, 3, true, 5, 2, 0, 100};
    Check(trench_draw_key_encode(trans_tex1) < trench_draw_key_encode(trans_tex2),
          "translucent keys group by texture at equal depth and shader");
}

static void Q10Checks(void)
{
    static const int32_t values[] = {-99999999, INT32_MIN, -8388609, -8388608, -1, 0, 1,
                                     8388606, 8388607, 99999999, INT32_MAX};
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++)
    {
        int32_t x = values[i];
        int32_t expect = x < -8388608 ? -8388608 : (x > 8388607 ? 8388607 : x);
        int32_t c = trench_q10_clamp24(x);
        Check(c == expect, "q10 clamps to the signed 24-bit range");
        Check(trench_q10_clamp24(c) == c, "q10 clamping is idempotent");
        uint32_t w = trench_q10_encode24(x);
        Check(w <= 0x00FFFFFFu, "the q10 wire word fits in 24 bits");
        Check(trench_q10_decode24(w) == c, "decode(encode(x)) equals clamp(x)");
        Check(trench_q10_encode24(trench_q10_decode24(w)) == w, "encode(decode(w)) equals w");
    }
    Check(trench_q10_encode24(-1) == 0x00FFFFFFu, "-1 encodes to all 24 bits set");
    Check(trench_q10_encode24(-8388608) == 0x00800000u, "the minimum encodes to the sign bit alone");
    Check(trench_q10_encode24(8388607) == 0x007FFFFFu, "the maximum encodes to 23 bits set");
    Check(trench_q10_decode24(0xFFFFFFFFu) == -1, "decode masks away bits above 24");
    Check(trench_q10_decode24(0xFF800000u) == -8388608, "decode sign-extends the 24-bit minimum");
    Check(trench_q10_decode24(0x007FFFFFu) == 8388607, "decode keeps the 24-bit maximum");
    Check(trench_q10_decode24(0xFF000001u) == 1, "decode ignores the high byte");
}

static void DeltaAlgebraChecks(void)
{
    static const uint64_t masks[] = {UINT64_C(0), UINT64_MAX, UINT64_C(0xAAAAAAAAAAAAAAAA),
                                     UINT64_C(0x5555555555555555), UINT64_C(1),
                                     UINT64_C(0x8000000000000000), UINT64_C(0x00000000FFFFFFFF)};
    const size_t n = sizeof masks / sizeof masks[0];
    for (size_t i = 0; i < n; i++)
    {
        for (size_t j = 0; j < n; j++)
        {
            for (size_t k = 0; k < n; k++)
            {
                uint64_t live1 = masks[i], live2 = masks[j], sg = masks[k];
                uint64_t destroyed = trench_delta_destroyed(live1, live2, sg);
                uint64_t spawned = trench_delta_spawned(live1, live2, sg);
                uint64_t updated = trench_delta_updated(live1, live2, sg, UINT64_MAX);
                uint64_t unchanged = trench_delta_unchanged(live1, live2, sg, UINT64_MAX);
                Check(trench_delta_reconstruct_live(live1, destroyed, spawned) == live2,
                      "the delta masks reconstruct the new occupancy exactly");
                Check((spawned & updated) == UINT64_C(0), "spawned and updated never overlap");
                Check((destroyed & updated) == UINT64_C(0), "destroyed and updated never overlap");
                Check((spawned | updated | unchanged) == live2,
                      "spawned, updated and unchanged partition the new live set");
            }
        }
    }
}

static void BitstreamChecks(void)
{
    uint8_t buf[32];
    TrenchBitWriter bw;
    trench_bw_init(&bw, buf, sizeof buf);
    trench_bw_put_bits(&bw, UINT64_C(1), 1u);
    trench_bw_put_bits(&bw, UINT64_C(0xABCDEF), 24u);
    trench_bw_put_bits(&bw, UINT64_C(0xDEADBEEF), 32u);
    trench_bw_put_bits(&bw, UINT64_C(0x0123456789ABCDEF), 64u);
    Check(!bw.overflow, "121 bits fit a 32-byte buffer");
    Check(trench_bw_bytes_written(&bw) == 16u, "121 bits occupy 16 bytes");
    TrenchBitReader br;
    trench_br_init(&br, buf, 121u);
    Check(trench_br_get_bits(&br, 1u) == UINT64_C(1), "the 1-bit field reads back");
    Check(trench_br_get_bits(&br, 24u) == UINT64_C(0xABCDEF), "the 24-bit field reads back");
    Check(trench_br_get_bits(&br, 32u) == UINT64_C(0xDEADBEEF), "the 32-bit field reads back");
    Check(trench_br_get_bits(&br, 64u) == UINT64_C(0x0123456789ABCDEF), "the 64-bit field reads back");
    Check(!br.overflow, "reading exactly the written bits does not overflow");
    Check(trench_br_get_bits(&br, 1u) == UINT64_C(0) && br.overflow, "reading past the end overflows");
    /* Overflow is sticky and guarded. */
    uint8_t tiny[1];
    trench_bw_init(&bw, tiny, sizeof tiny);
    trench_bw_put_bits(&bw, UINT64_C(0), 9u);
    Check(bw.overflow, "nine bits do not fit one byte");
    trench_bw_put_bits(&bw, UINT64_C(0), 1u);
    Check(bw.overflow, "writer overflow is sticky");
    trench_bw_init(&bw, tiny, sizeof tiny);
    trench_bw_put_bits(&bw, UINT64_C(0), 65u);
    Check(bw.overflow, "a write wider than 64 bits is refused");
    trench_bw_init(&bw, NULL, 0u);
    trench_bw_put_bits(&bw, UINT64_C(0), 1u);
    Check(bw.overflow, "a null writer buffer overflows instead of crashing");
    trench_bw_init(NULL, tiny, sizeof tiny);
    trench_bw_put_bits(NULL, UINT64_C(0), 1u);
    Check(trench_bw_bytes_written(NULL) == 0u, "null writer guards are safe");
    trench_br_init(NULL, buf, 8u);
    Check(trench_br_get_bits(NULL, 1u) == UINT64_C(0), "null reader guards are safe");
}

static void ValidatorChecks(void)
{
    /* Aligned slices: 16-byte alignment, offset and count*stride inside the file, no 32-bit wrap. */
    Check(trench_check_aligned_slice(1024u, 0u, 64u, 16u), "an aligned slice inside the file passes");
    Check(trench_check_aligned_slice(1024u, 16u, 63u, 16u), "a slice ending exactly at EOF passes");
    Check(trench_check_aligned_slice(1024u, 1024u, 0u, 16u), "an empty slice at EOF passes");
    Check(!trench_check_aligned_slice(1024u, 8u, 1u, 16u), "an unaligned offset is refused");
    Check(!trench_check_aligned_slice(1024u, 1040u, 0u, 16u), "an offset past EOF is refused");
    Check(!trench_check_aligned_slice(1024u, 16u, 64u, 16u), "a slice running past EOF is refused");
    Check(!trench_check_aligned_slice(0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 16u),
          "a count*stride product that wraps 32 bits is refused");
    Check(!trench_check_aligned_slice(0xFFFFFFFFu, 0u, 0x10000000u, 16u),
          "a slice of exactly 2^32 bytes is refused");
    Check(trench_check_aligned_slice(0xFFFFFFFFu, 0xFFFFFF00u, 15u, 16u),
          "a slice near the 4 GiB boundary passes");

    /* RGBA subrects: nonzero dimensions, pixels inside the buffer, edges inside the image. */
    Check(trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 64u, 64u),
          "a full-image rect passes");
    Check(trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 16u, 16u, 32u, 32u),
          "an interior subrect passes");
    Check(trench_check_image_subrect_rgba(4u, 1u, 1u, 0u, 0u, 1u, 1u), "a one-pixel image passes");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 65u, 64u),
          "a rect wider than the image is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 16u, 16u, 49u, 32u),
          "a rect running past the right edge is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 64u, 65u),
          "a rect taller than the image is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u - 1u, 64u, 64u, 0u, 0u, 64u, 64u),
          "a buffer one byte short is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 0u, 64u, 0u, 0u, 0u, 0u),
          "a zero width is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 0u, 0u, 0u, 0u, 0u),
          "a zero height is refused");
    Check(!trench_check_image_subrect_rgba(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 1u, 1u),
          "UINT32_MAX dimensions are refused");
    Check(!trench_check_image_subrect_rgba(0xFFFFFFFFu, 65536u, 65536u, 0u, 0u, 1u, 1u),
          "a pixel count that wraps 32 bits is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0xFFFFFFFFu, 0u, 2u, 1u),
          "an rx+rw sum that wraps 32 bits is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0xFFFFFFFFu, 1u, 2u),
          "an ry+rh sum that wraps 32 bits is refused");

    /* Bone parents: every parent is -1 or an earlier bone, which makes cycles impossible. */
    static const int16_t good[] = {-1, 0, 0, 1, 2};
    Check(trench_check_bone_parents_dag(good, 5u), "a parent-before-child bone list is a DAG");
    static const int16_t roots[] = {-1, -1, -1};
    Check(trench_check_bone_parents_dag(roots, 3u), "disconnected roots form a DAG");
    Check(trench_check_bone_parents_dag(NULL, 0u), "an empty bone list is a DAG");
    Check(!trench_check_bone_parents_dag(NULL, 1u), "a null parent array with bones is refused");
    static const int16_t self_loop[] = {-1, 1};
    Check(!trench_check_bone_parents_dag(self_loop, 2u), "a self-loop is refused");
    static const int16_t cycle[] = {1, 0};
    Check(!trench_check_bone_parents_dag(cycle, 2u), "a two-bone cycle is refused");
    static const int16_t forward[] = {-1, 2, 1};
    Check(!trench_check_bone_parents_dag(forward, 3u), "a forward parent reference is refused");
    static const int16_t out_of_range[] = {-1, 5};
    Check(!trench_check_bone_parents_dag(out_of_range, 2u), "an out-of-range parent is refused");
    static const int16_t bad_neg[] = {-2};
    Check(!trench_check_bone_parents_dag(bad_neg, 1u), "a parent below -1 is refused");
}

static void SchemaMetaChecks(void)
{
    Check(TRENCH_BODY_KIND_ID == 1u && TRENCH_BODY_CAPACITY == 1024u, "body is kind 1 with 1024 slots");
    Check(TRENCH_RENDERABLE_KIND_ID == 2u && TRENCH_RENDERABLE_CAPACITY == 1024u,
          "renderable is kind 2 with 1024 slots");
    Check(TRENCH_ISO_ACTOR_KIND_ID == 3u && TRENCH_ISO_ACTOR_CAPACITY == 512u,
          "iso_actor is kind 3 with 512 slots");
    Check(TRENCH_GAME_STATE_KIND_ID == 4u && TRENCH_GAME_STATE_CAPACITY == 64u,
          "game_state is kind 4 with 64 slots");
    Check(TRENCH_UNIT_KIND_ID == 5u && TRENCH_UNIT_CAPACITY == 64u, "unit is kind 5 with 64 slots");
    Check(TRENCH_PROJECTILE_KIND_ID == 6u && TRENCH_PROJECTILE_CAPACITY == 128u,
          "projectile is kind 6 with 128 slots");
    Check(TRENCH_BODY_FIELD_COUNT == 13u && TRENCH_RENDERABLE_FIELD_COUNT == 6u &&
              TRENCH_ISO_ACTOR_FIELD_COUNT == 7u && TRENCH_GAME_STATE_FIELD_COUNT == 5u &&
              TRENCH_UNIT_FIELD_COUNT == 9u && TRENCH_PROJECTILE_FIELD_COUNT == 4u,
          "every kind exports its field count");
    Check(strcmp(trench_body_fields[0].name, "parent") == 0 &&
              trench_body_fields[0].type == TRENCH_FIELD_HANDLE &&
              trench_body_fields[0].target_kind != NULL &&
              strcmp(trench_body_fields[0].target_kind, "body") == 0,
          "body parent handles target the body kind");
    Check(trench_iso_actor_fields[0].target_kind != NULL &&
              strcmp(trench_iso_actor_fields[0].target_kind, "body") == 0,
          "iso_actor parents target the body kind");
    Check(trench_unit_fields[0].target_kind != NULL &&
              strcmp(trench_unit_fields[0].target_kind, "body") == 0,
          "unit owner handles target the body kind");
    Check(trench_projectile_fields[0].target_kind != NULL &&
              strcmp(trench_projectile_fields[0].target_kind, "unit") == 0,
          "projectile shooter handles target the unit kind");
    Check(trench_body_fields[1].target_kind == NULL, "non-handle fields have no target kind");
    Check(trench_body_fields[1].type == TRENCH_FIELD_Q10_COORD &&
              trench_body_fields[1].offset == offsetof(TrenchBodyTable, col_pos_x) &&
              trench_body_fields[1].elem_size == sizeof(int32_t),
          "field meta locates the q10 position column");
    Check(trench_body_fields[10].type == TRENCH_FIELD_F32 &&
              trench_renderable_fields[4].type == TRENCH_FIELD_COLOR &&
              trench_renderable_fields[5].type == TRENCH_FIELD_BOOL &&
              trench_projectile_fields[3].type == TRENCH_FIELD_BOOL,
          "field meta carries the column types");
    for (uint32_t f = 0u; f < TRENCH_BODY_FIELD_COUNT; f++)
        Check(trench_body_fields[f].col_id == f, "field meta column ids are dense");
    Check(strcmp(trench_unit_fields[8].name, "walk_phase") == 0 &&
              !trench_unit_fields[8].networked,
          "walk_phase is the unit's local-only column");
    for (uint32_t f = 0u; f < 8u; f++)
        Check(trench_unit_fields[f].networked, "the unit's state columns are networked");

    /* VTable metadata checks for both core and game-schema extension tables. */
    Check(strcmp(trench_body_vtable.name, "body") == 0 && trench_body_vtable.kind_id == 1u &&
              trench_body_vtable.byte_size == sizeof(TrenchBodyTable),
          "body exports a valid TrenchTableVTable");
    Check(strcmp(trench_unit_vtable.name, "unit") == 0 && trench_unit_vtable.kind_id == 5u &&
              trench_unit_vtable.capacity == 64u &&
              trench_unit_vtable.byte_size == sizeof(TrenchUnitTable) &&
              trench_unit_vtable.fields == trench_unit_fields &&
              trench_unit_vtable.field_count == TRENCH_UNIT_FIELD_COUNT,
          "unit extension exports a valid TrenchTableVTable");
}

/* Every networked column of every live slot must reconstruct bit-exactly. */
static void CheckNetColumns(const void *cur, const void *target, const TrenchFieldMeta *fields,
                            uint32_t fieldCount, uint32_t capacity, const uint64_t *live, const char *what)
{
    for (uint32_t slot = 0u; slot < capacity; slot++)
    {
        if (((live[slot >> 6] >> (slot & 63u)) & UINT64_C(1)) == UINT64_C(0))
            continue;
        for (uint32_t f = 0u; f < fieldCount; f++)
        {
            const TrenchFieldMeta *m = &fields[f];
            if (!m->networked)
                continue;
            const uint8_t *a = (const uint8_t *)cur + m->offset + (size_t)slot * m->elem_size;
            const uint8_t *b = (const uint8_t *)target + m->offset + (size_t)slot * m->elem_size;
            Check(memcmp(a, b, m->elem_size) == 0, what);
        }
    }
}

static TrenchBodyTable body_base, body_cur, body_target, body_inplace, body_full;
static void BodyTableChecks(void)
{
    trench_body_init(&body_cur);
    Check(body_cur.count == 0u && body_cur.high_water == 0u && body_cur.free_count == 0u,
          "an initialised body table is empty");
    Check(body_cur.gen[0] == 1u && body_cur.gen[TRENCH_BODY_CAPACITY - 1u] == 1u,
          "generations start at one");
    Check(!trench_body_alive(&body_cur, TRENCH_HANDLE_NIL), "nil is never alive");
    uint32_t a = trench_body_spawn(&body_cur);
    Check(a == trench_handle_pack(1u, 0u), "the first spawn is slot 0 generation 1");
    Check(trench_body_alive(&body_cur, a), "a spawned body is alive");
    Check(body_cur.count == 1u, "spawn raises the count");
    Check(body_cur.col_pos_x[0] == 0 && body_cur.col_yaw[0] == 0.0f && body_cur.col_parent[0] == 0u,
          "spawned columns take their defaults");
    uint32_t b = trench_body_spawn(&body_cur);
    uint32_t c = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(b) == 1u && trench_handle_slot(c) == 2u, "spawns fill fresh slots in order");
    Check(trench_body_destroy(&body_cur, b), "destroying a live body succeeds");
    Check(!trench_body_alive(&body_cur, b), "a destroyed handle is dead");
    Check(!trench_body_destroy(&body_cur, b), "a second destroy is refused");
    Check(!trench_body_destroy(&body_cur, TRENCH_HANDLE_NIL), "destroying nil is refused");
    uint32_t b2 = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(b2) == trench_handle_slot(b), "a freed slot is reused");
    Check(trench_handle_gen(b2) == 2u, "the reused slot carries a new generation");
    Check(b2 != b && !trench_body_alive(&body_cur, b), "the stale handle stays dead");
    Check(trench_body_alive(&body_cur, b2), "the reused handle is alive");

    /* Networked q10 columns clamp on snap; local-only columns are untouched. */
    body_cur.col_pos_x[0] = 1234;
    body_cur.col_pos_y[0] = -5678;
    body_cur.col_pos_z[0] = 99999999;
    body_cur.col_prev_x[0] = 99999999;
    body_cur.col_vel_x[0] = -42;
    body_cur.col_yaw[0] = 1.5f;
    body_cur.col_flags[0] = 0xDEADBEEFu;
    body_cur.col_parent[0] = c;
    body_cur.col_next_think_tick[0] = 99u;
    trench_body_snap_networked(&body_cur);
    trench_body_snap_networked(NULL);
    Check(body_cur.col_pos_z[0] == 8388607, "snap clamps networked q10 coordinates");
    Check(body_cur.col_prev_x[0] == 99999999, "snap leaves local-only coordinates alone");

    /* Diverge from the baseline: update a and b2, destroy c, respawn its slot as d, spawn e. */
    memcpy(&body_base, &body_cur, sizeof body_base);
    body_cur.col_pos_x[0] += 1024;
    body_cur.col_yaw[1] = 3.25f;
    Check(trench_body_destroy(&body_cur, c), "the delta scenario destroys c");
    uint32_t d = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(d) == 2u && trench_handle_gen(d) == 2u,
          "the respawned slot reuses c's slot at generation 2");
    body_cur.col_pos_x[2] = -777;
    body_cur.col_vel_z[2] = 55;
    uint32_t e = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(e) == 3u, "a further spawn takes the next fresh slot");
    body_cur.col_pos_y[3] = 4096;
    trench_body_snap_networked(&body_cur);

    uint8_t delta_buf[8192];
    TrenchBitWriter bw;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_cur, &bw), "the body delta writes without overflow");
    Check(!bw.overflow, "the body delta fits the buffer");
    TrenchBitReader br;
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    trench_body_init(&body_target);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "the body delta reads back");
    Check(!br.overflow, "the body delta consumes exactly its bits");
    Check(body_target.count == body_cur.count && body_target.high_water == body_cur.high_water,
          "count and high water reconstruct");
    Check(memcmp(body_target.live, body_cur.live, sizeof body_cur.live) == 0,
          "occupancy reconstructs exactly");
    Check(memcmp(body_target.gen, body_cur.gen, sizeof body_cur.gen) == 0,
          "generations reconstruct exactly");
    Check(trench_body_alive(&body_target, a) && trench_body_alive(&body_target, b2) &&
              trench_body_alive(&body_target, d) && trench_body_alive(&body_target, e),
          "every live handle is alive on the client");
    Check(!trench_body_alive(&body_target, c) && !trench_body_alive(&body_target, b),
          "destroyed and stale handles are dead on the client");
    Check(body_target.col_pos_x[0] == 1234 + 1024, "the updated position reconstructs");
    Check(body_target.col_yaw[1] == 3.25f, "the updated float reconstructs bit-exactly");
    Check(body_target.col_pos_x[2] == -777 && body_target.col_vel_z[2] == 55,
          "the respawned slot's fields reconstruct");
    Check(body_target.col_pos_y[3] == 4096, "the newly spawned slot's fields reconstruct");
    Check(body_target.col_prev_x[0] == 99999999 && body_target.col_next_think_tick[0] == 99u,
          "local-only columns survive from the baseline");
    CheckNetColumns(&body_cur, &body_target, trench_body_fields, TRENCH_BODY_FIELD_COUNT,
                    TRENCH_BODY_CAPACITY, body_cur.live, "every networked body column reconstructs bit-exact");

    /* The same delta applies in place, with baseline and target the same table. */
    memcpy(&body_inplace, &body_base, sizeof body_inplace);
    TrenchBitReader br2;
    trench_br_init(&br2, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_inplace, &body_inplace, &br2), "a delta applies in place");
    Check(body_inplace.count == body_cur.count &&
              memcmp(body_inplace.live, body_cur.live, sizeof body_cur.live) == 0 &&
              memcmp(body_inplace.gen, body_cur.gen, sizeof body_cur.gen) == 0,
          "the in-place application matches the copied one");
    CheckNetColumns(&body_cur, &body_inplace, trench_body_fields, TRENCH_BODY_FIELD_COUNT,
                    TRENCH_BODY_CAPACITY, body_cur.live, "in-place networked columns reconstruct bit-exact");

    /* A truncated stream is refused, and a too-small writer reports overflow. */
    trench_br_init(&br, delta_buf, 1u);
    Check(!trench_body_read_delta(&body_base, &body_target, &br), "a truncated delta is refused");
    uint8_t tiny[1];
    trench_bw_init(&bw, tiny, sizeof tiny);
    Check(!trench_body_write_delta(&body_base, &body_cur, &bw), "a delta that cannot fit fails");
    Check(bw.overflow, "the failed write flags overflow");

    /* An unchanged world costs one bit per occupancy word and reconstructs identically. */
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_base, &bw), "an empty delta writes");
    Check(trench_bw_bytes_written(&bw) == TRENCH_BODY_WORDS / 8u,
          "an unchanged world costs one bit per word");
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "an empty delta reads");
    Check(body_target.count == body_base.count &&
              memcmp(body_target.live, body_base.live, sizeof body_base.live) == 0,
          "an empty delta changes nothing");

    /* Coordinates that differ raw but quantize identically produce no delta and no drift. */
    trench_body_init(&body_base);
    trench_body_init(&body_cur);
    Check(trench_body_spawn(&body_base) != TRENCH_HANDLE_NIL &&
              trench_body_spawn(&body_cur) != TRENCH_HANDLE_NIL,
          "the quantizer scenario spawns one body per side");
    body_base.col_pos_z[0] = 99999999;
    body_cur.col_pos_z[0] = 123456789;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_cur, &bw), "the quantizer delta writes");
    Check(trench_bw_bytes_written(&bw) == TRENCH_BODY_WORDS / 8u,
          "identically quantized coordinates produce no delta");
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "the quantizer delta reads");
    Check(body_target.col_pos_z[0] == 99999999, "the client keeps the baseline value without drift");

    /* Capacity: exactly 1024 slots, then refusal, then reuse of a freed slot. */
    trench_body_init(&body_full);
    uint32_t h;
    uint32_t spawned = 0u;
    while ((h = trench_body_spawn(&body_full)) != TRENCH_HANDLE_NIL)
        spawned++;
    Check(spawned == TRENCH_BODY_CAPACITY, "the body table fills exactly to capacity");
    Check(body_full.count == TRENCH_BODY_CAPACITY, "the count matches the capacity");
    Check(trench_body_spawn(&body_full) == TRENCH_HANDLE_NIL, "a full table refuses to spawn");
    Check(trench_body_destroy(&body_full, trench_handle_pack(1u, 500u)), "a slot frees at capacity");
    h = trench_body_spawn(&body_full);
    Check(h != TRENCH_HANDLE_NIL && trench_handle_slot(h) == 500u && trench_handle_gen(h) == 2u,
          "a freed slot spawns again at capacity with a new generation");

    /* Null guards. */
    Check(trench_body_spawn(NULL) == TRENCH_HANDLE_NIL, "a null table spawns nil");
    Check(!trench_body_destroy(NULL, a), "a null table refuses destroy");
    Check(!trench_body_alive(NULL, a), "a null table has no live handles");
    Check(!trench_body_write_delta(NULL, &body_cur, &bw), "a null baseline refuses the write");
    Check(!trench_body_read_delta(NULL, &body_target, &br), "a null baseline refuses the read");
    trench_body_init(NULL);
}

static TrenchUnitTable unit_base, unit_cur, unit_target;
static void GameExtTableChecks(void)
{
    trench_unit_vtable.init(&unit_cur);
    uint32_t u1 = trench_unit_vtable.spawn(&unit_cur);
    uint32_t u2 = trench_unit_vtable.spawn(&unit_cur);
    Check(u1 == trench_handle_pack(1u, 0u) && trench_handle_slot(u2) == 1u,
          "units spawn into fresh slots via vtable");
    Check(unit_cur.col_hp[0] == 100 && unit_cur.col_speed[0] == 1.5f && !unit_cur.col_dead[0],
          "unit columns take their schema defaults");
    unit_cur.col_pos_x[0] = 1024;
    unit_cur.col_pos_y[0] = -2048;
    unit_cur.col_score[0] = 42u;
    unit_cur.col_dead[0] = true;
    unit_cur.col_walk_phase[0] = 12.5f;
    unit_cur.col_pos_x[1] = 99999999;
    trench_unit_vtable.snap_networked(&unit_cur);
    Check(unit_cur.col_pos_x[1] == 8388607, "unit coordinates clamp on snap");
    Check(unit_cur.col_walk_phase[0] == 12.5f, "snap leaves the local-only walk phase alone");

    /* Diverge: move u1, change its local-only walk phase, kill u2 and respawn its slot. */
    memcpy(&unit_base, &unit_cur, sizeof unit_base);
    unit_cur.col_pos_x[0] += 512;
    unit_cur.col_walk_phase[0] = 99.0f;
    unit_cur.col_hp[0] = 55;
    Check(trench_unit_vtable.destroy(&unit_cur, u2), "the unit scenario destroys u2");
    uint32_t u3 = trench_unit_vtable.spawn(&unit_cur);
    Check(trench_handle_slot(u3) == 1u && trench_handle_gen(u3) == 2u && u3 != u2,
          "the unit slot is reused at a new generation");
    Check(!trench_unit_vtable.alive(&unit_cur, u2), "the stale unit handle stays dead");
    unit_cur.col_pos_z[1] = 777;
    unit_cur.col_speed[1] = 2.5f;
    trench_unit_vtable.snap_networked(&unit_cur);

    uint8_t delta_buf[4096];
    TrenchBitWriter bw;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_unit_vtable.write_delta(&unit_base, &unit_cur, &bw), "the unit delta writes");
    TrenchBitReader br;
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    trench_unit_vtable.init(&unit_target);
    Check(trench_unit_vtable.read_delta(&unit_base, &unit_target, &br), "the unit delta reads");
    Check(!br.overflow, "the unit delta consumes exactly its bits");
    Check(unit_target.count == unit_cur.count &&
              memcmp(unit_target.live, unit_cur.live, sizeof unit_cur.live) == 0 &&
              memcmp(unit_target.gen, unit_cur.gen, sizeof unit_cur.gen) == 0,
          "unit occupancy and generations reconstruct exactly");
    Check(trench_unit_vtable.alive(&unit_target, u1) && trench_unit_vtable.alive(&unit_target, u3) &&
              !trench_unit_vtable.alive(&unit_target, u2),
          "unit handles reconstruct with the right generations");
    Check(unit_target.col_pos_x[0] == 1536 && unit_target.col_hp[0] == 55 &&
              unit_target.col_dead[0] && unit_target.col_score[0] == 42u,
          "the updated unit state reconstructs");
    Check(unit_target.col_walk_phase[0] == 12.5f, "the local-only walk phase does not travel");
    Check(unit_target.col_pos_z[1] == 777 && unit_target.col_speed[1] == 2.5f,
          "the respawned unit's networked fields reconstruct");
    Check(unit_target.col_walk_phase[1] == 0.0f, "a respawned slot resets local-only columns");
    CheckNetColumns(&unit_cur, &unit_target, trench_unit_fields, TRENCH_UNIT_FIELD_COUNT,
                    TRENCH_UNIT_CAPACITY, unit_cur.live,
                    "every networked unit column reconstructs bit-exact");

    /* Capacity: exactly 64 units. */
    trench_unit_init(&unit_cur);
    uint32_t h;
    uint32_t spawned = 0u;
    while ((h = trench_unit_spawn(&unit_cur)) != TRENCH_HANDLE_NIL)
        spawned++;
    Check(spawned == TRENCH_UNIT_CAPACITY, "the unit table fills exactly to capacity");
    Check(trench_unit_spawn(&unit_cur) == TRENCH_HANDLE_NIL, "a full unit table refuses to spawn");
}

static void OtherKindChecks(void)
{
    /* Renderable: defaults and a spawn/destroy roundtrip. */
    TrenchRenderableTable render;
    trench_renderable_init(&render);
    uint32_t rh = trench_renderable_spawn(&render);
    Check(rh != TRENCH_HANDLE_NIL && trench_renderable_alive(&render, rh), "a renderable spawns");
    Check(render.col_tint[0].r == 255 && render.col_tint[0].g == 255 &&
              render.col_tint[0].b == 255 && render.col_tint[0].a == 255,
          "renderable tint defaults to opaque white");
    Check(render.col_visible[0], "renderables default to visible");
    Check(trench_renderable_destroy(&render, rh) && !trench_renderable_alive(&render, rh),
          "a renderable destroys");

    /* Iso actor: q10 elevation clamps on snap. */
    TrenchIsoActorTable actors;
    trench_iso_actor_init(&actors);
    uint32_t ah = trench_iso_actor_spawn(&actors);
    Check(ah != TRENCH_HANDLE_NIL, "an iso actor spawns");
    actors.col_hex_q[0] = -3;
    actors.col_hex_r[0] = 5;
    actors.col_elevation[0] = 99999999;
    trench_iso_actor_snap_networked(&actors);
    Check(actors.col_elevation[0] == 8388607, "iso actor elevation clamps on snap");
    Check(trench_iso_actor_destroy(&actors, ah), "an iso actor destroys");

    /* Custom game-schema kinds: projectile & game_state roundtrips, defaults, and color/f32 delta. */
    TrenchProjectileTable proj;
    trench_projectile_init(&proj);
    uint32_t ph = trench_projectile_spawn(&proj);
    Check(ph != TRENCH_HANDLE_NIL && !proj.col_active[0] && proj.col_shooter[0] == 0u,
          "a projectile spawns inactive and unowned");
    Check(trench_projectile_destroy(&proj, ph) && !trench_projectile_alive(&proj, ph),
          "a projectile destroys");

    TrenchGameStateTable game_base, game_cur, game_target;
    trench_game_state_init(&game_cur);
    uint32_t gh = trench_game_state_spawn(&game_cur);
    Check(gh != TRENCH_HANDLE_NIL && !game_cur.col_active[0] &&
              game_cur.col_tint[0].r == 255 && game_cur.col_tint[0].a == 255,
          "a game_state spawns with default bool and color");
    game_cur.col_seed[0] = 12345;
    game_cur.col_phase_t[0] = 1.25f;
    game_cur.col_active[0] = true;
    trench_game_state_snap_networked(&game_cur);
    memcpy(&game_base, &game_cur, sizeof game_base);
    game_cur.col_phase[0] = 2;
    game_cur.col_tint[0] = (TrenchColor){10, 20, 30, 255};
    uint8_t buf[512];
    TrenchBitWriter bw;
    trench_bw_init(&bw, buf, sizeof buf);
    Check(trench_game_state_write_delta(&game_base, &game_cur, &bw), "the game_state delta writes");
    TrenchBitReader br;
    trench_br_init(&br, buf, trench_bw_bytes_written(&bw) * 8u);
    trench_game_state_init(&game_target);
    Check(trench_game_state_read_delta(&game_base, &game_target, &br), "the game_state delta reads");
    Check(game_target.col_phase[0] == 2 && game_target.col_seed[0] == 12345 &&
              game_target.col_active[0] && game_target.col_tint[0].r == 10 &&
              game_target.col_tint[0].g == 20 && game_target.col_tint[0].b == 30,
          "the game_state integer, bool, and color fields reconstruct");
    Check(memcmp(&game_target.col_phase_t[0], &game_cur.col_phase_t[0], sizeof(float)) == 0,
          "the game_state float reconstructs bit-exactly");
}

/* ---- Mealy tick 3-stratum & ring buffer ------------------------------------------------------ */

typedef struct MealyTestLog
{
    uint32_t expected_timer_handle;
    uint32_t expected_send_target;
    uint32_t expected_spawn_parent;
    uint32_t expected_reparent_child;
    uint32_t expected_reparent_parent;
    uint32_t expected_destroy_target;
    uint32_t timer_fires;
    uint32_t inbox_wakes;
    uint32_t last_inbox_handle;
    bool ctx_verified;
    bool cmds_pushed;
} MealyTestLog;

static void MealyTestHandler(TrenchRowCtx *ctx, uint32_t self_handle, uint32_t slot)
{
    MealyTestLog *log = (MealyTestLog *)ctx->user;
    if (!log)
        return;

    if (ctx->timer_fired && self_handle == log->expected_timer_handle)
    {
        log->timer_fires++;
        log->ctx_verified = (ctx->self_handle == self_handle) && (ctx->slot == slot) &&
                            (ctx->tick == 2u) && (ctx->dt_q10 == 1024u) &&
                            (ctx->inputs != NULL) && (ctx->input_count == 1u) &&
                            (ctx->inputs[0].tick == 2u) && !ctx->has_inbox &&
                            trench_ctx_is_awake(ctx);

        *ctx->flags = 0xCAFEu;
        *ctx->yaw = 1.75f;
        trench_ctx_mark_teleported(ctx);

        bool ok = trench_ctx_emit_fx(ctx, (TrenchFxEvent){.fx_type = 42u,
                                                          .flags = 3u,
                                                          .source = self_handle,
                                                          .pos_x_q10 = *ctx->pos_x,
                                                          .pos_y_q10 = *ctx->pos_y,
                                                          .pos_z_q10 = *ctx->pos_z,
                                                          .param = 2.5f});
        ok = ok && trench_ctx_push_cmd(ctx, (TrenchCmd){.type = TRENCH_CMD_SEND,
                                                        .seq = 1u,
                                                        .sender = self_handle,
                                                        .target = log->expected_send_target});
        ok = ok && trench_ctx_push_cmd(ctx, (TrenchCmd){.type = TRENCH_CMD_SPAWN_BODY,
                                                        .seq = 2u,
                                                        .sender = self_handle,
                                                        .target = log->expected_spawn_parent,
                                                        .arg0 = 0x55u,
                                                        .arg1 = 10,
                                                        .arg2 = 20,
                                                        .arg3 = 30});
        ok = ok && trench_ctx_push_cmd(ctx, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY,
                                                        .seq = 3u,
                                                        .sender = self_handle,
                                                        .target = log->expected_reparent_child,
                                                        .arg0 = log->expected_reparent_parent});
        ok = ok && trench_ctx_push_cmd(ctx, (TrenchCmd){.type = TRENCH_CMD_DESTROY_BODY,
                                                        .seq = 4u,
                                                        .sender = self_handle,
                                                        .target = log->expected_destroy_target});
        log->cmds_pushed = ok;
    }
    if (ctx->has_inbox)
    {
        log->inbox_wakes++;
        log->last_inbox_handle = self_handle;
    }
}

static TrenchWorld mt_w1, mt_w2, mt_srv, mt_cli;
static TrenchWorldRing mt_ring;

static void MealyStratum1And2Checks(void)
{
    trench_world_init(&mt_w1);
    uint32_t a = trench_body_spawn(&mt_w1.bodies);
    uint32_t b = trench_body_spawn(&mt_w1.bodies);
    uint32_t c = trench_body_spawn(&mt_w1.bodies);
    uint32_t d = trench_body_spawn(&mt_w1.bodies);
    Check(a != TRENCH_HANDLE_NIL && b != TRENCH_HANDLE_NIL && c != TRENCH_HANDLE_NIL &&
              d != TRENCH_HANDLE_NIL,
          "mealy test bodies spawn");

    uint32_t sa = trench_handle_slot(a);
    uint32_t sb = trench_handle_slot(b);
    mt_w1.bodies.awake[sa >> 6] |= (UINT64_C(1) << (sa & 63u));
    mt_w1.bodies.col_vel_x[sa] = 1024;
    mt_w1.bodies.col_vel_y[sa] = -2048;
    mt_w1.bodies.col_vel_z[sa] = 512;
    mt_w1.bodies.col_next_think_tick[sa] = 3u;

    /* b is asleep: clear its awake bit so Stratum 1 must not integrate its velocity. */
    mt_w1.bodies.awake[sb >> 6] &= ~(UINT64_C(1) << (sb & 63u));
    mt_w1.bodies.col_pos_x[sb] = 100;
    mt_w1.bodies.col_vel_x[sb] = 1024;

    MealyTestLog log = {0};
    log.expected_timer_handle = a;
    log.expected_send_target = b;
    log.expected_spawn_parent = a;
    log.expected_reparent_child = c;
    log.expected_reparent_parent = b;
    log.expected_destroy_target = d;
    mt_w1.body_handler = MealyTestHandler;
    mt_w1.handler_user = &log;

    TrenchInputCmd in = {.tick = 0u, .player_id = 1u};
    trench_world_step(&mt_w1, &in, 1u, 1024u);
    Check(mt_w1.tick == 1u, "tick advances to 1");
    Check(mt_w1.bodies.col_pos_x[sa] == 1024 && mt_w1.bodies.col_pos_y[sa] == -2048 &&
              mt_w1.bodies.col_pos_z[sa] == 512 && mt_w1.bodies.col_prev_x[sa] == 0,
          "stratum 1 integrates awake velocity and saves prev");
    Check(mt_w1.bodies.col_pos_x[sb] == 100, "stratum 1 skips integration when awake bit is clear");
    Check(mt_w1.bodies.col_next_think_tick[sa] == 3u && log.timer_fires == 0u,
          "timer does not fire before next_think_tick");

    in.tick = 1u;
    trench_world_step(&mt_w1, &in, 1u, 1024u);
    Check(mt_w1.bodies.col_pos_x[sa] == 2048 && mt_w1.bodies.col_prev_x[sa] == 1024 &&
              log.timer_fires == 0u,
          "stratum 1 integrates tick 2 without premature timer trigger");

    in.tick = 2u;
    trench_world_step(&mt_w1, &in, 1u, 1024u);
    Check(log.timer_fires == 1u && log.ctx_verified && log.cmds_pushed,
          "stratum 1 timer fires at next_think_tick and triggers stratum 2 handler");
    Check(mt_w1.bodies.col_next_think_tick[sa] == 0u, "timer clears next_think_tick upon firing");
    Check(mt_w1.bodies.col_flags[sa] == 0xCAFEu && mt_w1.bodies.col_yaw[sa] == 1.75f &&
              ((mt_w1.bodies.teleported[sa >> 6] >> (sa & 63u)) & UINT64_C(1)) == UINT64_C(1),
          "stratum 2 handler mutates own row columns and teleported bit");
    Check(mt_w1.fx_count == 1u && mt_w1.fx_queue[0].fx_type == 42u &&
              mt_w1.fx_queue[0].source == a && mt_w1.fx_queue[0].pos_x_q10 == 3072 &&
              mt_w1.fx_queue[0].param == 2.5f,
          "stratum 2 emits TrenchFxEvent with row coordinates");
    Check(!trench_body_alive(&mt_w1.bodies, d), "stratum 3 executes TRENCH_CMD_DESTROY_BODY");

    uint32_t spawned = trench_handle_pack(1u, 4u);
    Check(trench_body_alive(&mt_w1.bodies, spawned) &&
              mt_w1.bodies.col_parent[4] == a &&
              mt_w1.bodies.col_flags[4] == 0x55u &&
              mt_w1.world_x[4] == 3072 + 10 &&
              mt_w1.world_y[4] == -6144 + 20 &&
              mt_w1.world_z[4] == 1536 + 30,
          "stratum 3 executes TRENCH_CMD_SPAWN_BODY parented with propagated world coords");
    Check(mt_w1.bodies.col_parent[trench_handle_slot(c)] == b,
          "stratum 3 executes TRENCH_CMD_REPARENT_BODY");
    Check(((mt_w1.inbox_mask[sb >> 6] >> (sb & 63u)) & UINT64_C(1)) == UINT64_C(1),
          "stratum 3 TRENCH_CMD_SEND sets recipient inbox_mask bit");

    in.tick = 3u;
    trench_world_step(&mt_w1, &in, 1u, 1024u);
    Check(log.inbox_wakes == 1u && log.last_inbox_handle == b,
          "TRENCH_CMD_SEND wakes recipient in stratum 2 on the following tick");
}

static void MealyDeterminismChecks(void)
{
    trench_world_init(&mt_w1);
    trench_world_init(&mt_w2);

    uint32_t h1[4], h2[4];
    for (int i = 0; i < 4; i++)
    {
        h1[i] = trench_body_spawn(&mt_w1.bodies);
        h2[i] = trench_body_spawn(&mt_w2.bodies);
        Check(h1[i] == h2[i] && h1[i] != TRENCH_HANDLE_NIL, "deterministic initial handles match");
        uint32_t s = trench_handle_slot(h1[i]);
        mt_w1.bodies.col_pos_x[s] = mt_w2.bodies.col_pos_x[s] = (i + 1) * 100;
        mt_w1.bodies.col_pos_y[s] = mt_w2.bodies.col_pos_y[s] = (i + 1) * -50;
        mt_w1.bodies.col_pos_z[s] = mt_w2.bodies.col_pos_z[s] = (i + 1) * 25;
        mt_w1.bodies.col_vel_x[s] = mt_w2.bodies.col_vel_x[s] = 64;
        mt_w1.bodies.awake[s >> 6] |= (UINT64_C(1) << (s & 63u));
        mt_w2.bodies.awake[s >> 6] |= (UINT64_C(1) << (s & 63u));
    }

    trench_world_step(&mt_w1, NULL, 0u, 1024u);
    trench_world_step(&mt_w2, NULL, 0u, 1024u);

    TrenchCmd cmds[8] = {
        {.type = TRENCH_CMD_SPAWN_BODY, .seq = 1u, .sender = h1[0], .target = TRENCH_HANDLE_NIL, .arg0 = 1u, .arg1 = 11, .arg2 = 22, .arg3 = 33},
        {.type = TRENCH_CMD_SPAWN_BODY, .seq = 2u, .sender = h1[0], .target = h1[0], .arg0 = 2u, .arg1 = 44, .arg2 = 55, .arg3 = 66},
        {.type = TRENCH_CMD_SEND, .seq = 3u, .sender = h1[0], .target = h1[1]},
        {.type = TRENCH_CMD_REPARENT_BODY, .seq = 4u, .sender = h1[0], .target = h1[2], .arg0 = h1[0]},
        {.type = TRENCH_CMD_REPARENT_BODY, .seq = 5u, .sender = h1[1], .target = h1[1], .arg0 = h1[2]},
        {.type = TRENCH_CMD_DESTROY_BODY, .seq = 6u, .sender = h1[0], .target = h1[3]},
        {.type = TRENCH_CMD_SEND, .seq = 7u, .sender = h1[1], .target = h1[0]},
        {.type = TRENCH_CMD_SPAWN_BODY, .seq = 8u, .sender = h1[1], .target = h1[1], .arg0 = 3u, .arg1 = -7, .arg2 = 8, .arg3 = -9},
    };

    for (int i = 0; i < 8; i++)
        Check(trench_world_push_cmd(&mt_w1, cmds[i]), "forward command push succeeds");
    for (int i = 7; i >= 0; i--)
        Check(trench_world_push_cmd(&mt_w2, cmds[i]), "reverse command push succeeds");

    trench_world_step(&mt_w1, NULL, 0u, 1024u);
    trench_world_step(&mt_w2, NULL, 0u, 1024u);

    Check(mt_w1.tick == mt_w2.tick &&
              memcmp(&mt_w1.bodies, &mt_w2.bodies, sizeof mt_w1.bodies) == 0 &&
              memcmp(&mt_w1.renderables, &mt_w2.renderables, sizeof mt_w1.renderables) == 0 &&
              memcmp(&mt_w1.iso_actors, &mt_w2.iso_actors, sizeof mt_w1.iso_actors) == 0 &&
              memcmp(mt_w1.world_x, mt_w2.world_x, sizeof mt_w1.world_x) == 0 &&
              memcmp(mt_w1.world_y, mt_w2.world_y, sizeof mt_w1.world_y) == 0 &&
              memcmp(mt_w1.world_z, mt_w2.world_z, sizeof mt_w1.world_z) == 0 &&
              memcmp(mt_w1.depth, mt_w2.depth, sizeof mt_w1.depth) == 0 &&
              memcmp(mt_w1.inbox_mask, mt_w2.inbox_mask, sizeof mt_w1.inbox_mask) == 0,
          "stratum 3 canonical sort makes opposite-order command pushes bit-identical");
}

static void MealyHierarchyChecks(void)
{
    trench_world_init(&mt_w1);
    uint32_t a = trench_body_spawn(&mt_w1.bodies);
    uint32_t b = trench_body_spawn(&mt_w1.bodies);
    uint32_t d[10];
    for (int i = 0; i < 10; i++)
    {
        d[i] = trench_body_spawn(&mt_w1.bodies);
        uint32_t s = trench_handle_slot(d[i]);
        mt_w1.bodies.col_pos_x[s] = 100;
        mt_w1.bodies.col_pos_y[s] = 200;
        mt_w1.bodies.col_pos_z[s] = -50;
    }

    /* Self-parenting a -> a is refused. */
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = a, .arg0 = a});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(mt_w1.bodies.col_parent[trench_handle_slot(a)] == TRENCH_HANDLE_NIL,
          "self-parenting is refused");

    /* 2-cycle a -> b -> a is refused. */
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = b, .arg0 = a});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(mt_w1.bodies.col_parent[trench_handle_slot(b)] == a, "b parents under a");
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = a, .arg0 = b});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(mt_w1.bodies.col_parent[trench_handle_slot(a)] == TRENCH_HANDLE_NIL &&
              mt_w1.bodies.col_parent[trench_handle_slot(b)] == a,
          "2-cycle reparenting is refused");

    /* Depth-8 chain d0 -> d1 -> ... -> d8 succeeds and propagates world_{x,y,z}. */
    for (int i = 1; i <= 8; i++)
    {
        trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = d[i], .arg0 = d[i - 1]});
        trench_world_step(&mt_w1, NULL, 0u, 0u);
        Check(mt_w1.bodies.col_parent[trench_handle_slot(d[i])] == d[i - 1],
              "chain link up to depth 8 succeeds");
    }
    for (int i = 0; i <= 8; i++)
    {
        uint32_t s = trench_handle_slot(d[i]);
        Check(mt_w1.depth[s] == (uint8_t)i &&
                  mt_w1.world_x[s] == (i + 1) * 100 &&
                  mt_w1.world_y[s] == (i + 1) * 200 &&
                  mt_w1.world_z[s] == (i + 1) * -50,
              "depth-8 hierarchy propagates world_{x,y,z} accurately");
    }

    /* Depth-9 chain d9 -> d8 is refused, and attaching d0 under a (making d8 depth 9) is refused. */
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = d[9], .arg0 = d[8]});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(mt_w1.bodies.col_parent[trench_handle_slot(d[9])] == TRENCH_HANDLE_NIL &&
              mt_w1.depth[trench_handle_slot(d[9])] == 0u,
          "depth-9 reparenting is refused");
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .target = d[0], .arg0 = a});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(mt_w1.bodies.col_parent[trench_handle_slot(d[0])] == TRENCH_HANDLE_NIL,
          "reparenting root whose subtree would exceed depth 8 is refused");

    /* Destroying intermediate node d4 detaches d5 cleanly and updates d5..d8 world coords. */
    trench_world_push_cmd(&mt_w1, (TrenchCmd){.type = TRENCH_CMD_DESTROY_BODY, .target = d[4]});
    trench_world_step(&mt_w1, NULL, 0u, 0u);
    Check(!trench_body_alive(&mt_w1.bodies, d[4]), "intermediate node d4 is destroyed");
    Check(mt_w1.bodies.col_parent[trench_handle_slot(d[5])] == TRENCH_HANDLE_NIL,
          "destroying intermediate node detaches its child");
    for (int i = 5; i <= 8; i++)
    {
        uint32_t s = trench_handle_slot(d[i]);
        Check(mt_w1.depth[s] == (uint8_t)(i - 5) &&
                  mt_w1.world_x[s] == (i - 4) * 100 &&
                  mt_w1.world_y[s] == (i - 4) * 200 &&
                  mt_w1.world_z[s] == (i - 4) * -50,
              "detached subtree recomputes depths and world coords from new root");
    }
}

static void MealyRingChecks(void)
{
    trench_world_init(&mt_srv);
    trench_world_init(&mt_cli);
    trench_world_ring_init(&mt_ring);

    uint32_t b0 = trench_body_spawn(&mt_srv.bodies);
    uint32_t b1 = trench_body_spawn(&mt_srv.bodies);
    uint32_t r0 = trench_renderable_spawn(&mt_srv.renderables);
    uint32_t ia0 = trench_iso_actor_spawn(&mt_srv.iso_actors);
    Check(b0 != TRENCH_HANDLE_NIL && b1 != TRENCH_HANDLE_NIL && r0 != TRENCH_HANDLE_NIL &&
              ia0 != TRENCH_HANDLE_NIL,
          "ring test baseline entities spawn");

    uint8_t delta_buf[16384];
    size_t delta_bytes = 0u;

    /* Fill all 32 ring slots (ticks 0..31), verify tick 0 stays valid at tick 31. */
    for (uint32_t t = 0u; t < TRENCH_SNAPSHOT_RING_SIZE; t++)
    {
        trench_world_ring_push(&mt_ring, &mt_srv);
        if (t + 1u < TRENCH_SNAPSHOT_RING_SIZE)
            trench_world_step(&mt_srv, NULL, 0u, 1024u);
    }
    Check(mt_srv.tick == 31u, "server reaches tick 31");
    Check(trench_world_ring_write_delta(&mt_ring, 0u, &mt_srv, delta_buf, sizeof delta_buf, &delta_bytes),
          "tick 0 remains valid across 32-slot ring");

    /* Advancing to tick 32 and pushing evicts tick 0. */
    trench_world_step(&mt_srv, NULL, 0u, 1024u);
    trench_world_ring_push(&mt_ring, &mt_srv);
    Check(mt_srv.tick == 32u, "server reaches tick 32");
    Check(!trench_world_ring_write_delta(&mt_ring, 0u, &mt_srv, delta_buf, sizeof delta_buf, &delta_bytes),
          "pushing tick 32 evicts tick 0 from 32-slot ring");

    /* Baseline at tick 32 -> diverge across spawns, updates, destroys, and Q10 clamping. */
    memcpy(&mt_cli, &mt_srv, sizeof mt_cli);
    uint32_t s0 = trench_handle_slot(b0);
    mt_srv.bodies.col_pos_x[s0] = 99999999;
    mt_srv.bodies.col_pos_y[s0] = -99999999;
    mt_srv.bodies.col_yaw[s0] = 2.25f;
    mt_srv.bodies.col_flags[s0] = 0x1234u;
    mt_srv.iso_actors.col_elevation[trench_handle_slot(ia0)] = 99999999;

    Check(trench_renderable_destroy(&mt_srv.renderables, r0), "ring delta destroys r0");
    uint32_t r1 = trench_renderable_spawn(&mt_srv.renderables);
    mt_srv.renderables.col_tint[trench_handle_slot(r1)] = (TrenchColor){10, 20, 30, 255};
    uint32_t ia1 = trench_iso_actor_spawn(&mt_srv.iso_actors);
    mt_srv.iso_actors.col_hex_q[trench_handle_slot(ia1)] = -4;

    trench_world_push_cmd(&mt_srv, (TrenchCmd){.type = TRENCH_CMD_DESTROY_BODY, .seq = 1u, .target = b1});
    trench_world_step(&mt_srv, NULL, 0u, 1024u);
    trench_world_push_cmd(&mt_srv, (TrenchCmd){.type = TRENCH_CMD_SPAWN_BODY,
                                               .seq = 2u,
                                               .sender = b0,
                                               .target = b0,
                                               .arg0 = 0x77u,
                                               .arg1 = 500,
                                               .arg2 = -600,
                                               .arg3 = 700});
    trench_world_step(&mt_srv, NULL, 0u, 1024u);

    /* Newly spawned b2 reused b1's slot (slot 1, gen 2). Test wire Q10 clamping on an unclamped value too. */
    uint32_t b2 = trench_handle_pack(2u, trench_handle_slot(b1));
    uint32_t s2 = trench_handle_slot(b2);
    mt_srv.bodies.col_pos_z[s2] = 12345678;

    Check(trench_world_ring_write_delta(&mt_ring, 32u, &mt_srv, delta_buf, sizeof delta_buf, &delta_bytes) &&
              delta_bytes > 0u,
          "ring delta writes across spawns, updates, destroys, and Q10 clamping");
    Check(trench_world_ring_read_delta(&mt_ring, 32u, &mt_cli, delta_buf, delta_bytes),
          "ring delta reads back onto client world");
    Check(mt_cli.tick == 34u, "client world adopts server tick");
    Check(trench_body_alive(&mt_cli.bodies, b0) && !trench_body_alive(&mt_cli.bodies, b1) &&
              trench_body_alive(&mt_cli.bodies, b2),
          "ring delta reconstructs spawned, destroyed, and reused handles");
    Check(mt_cli.bodies.col_pos_x[s0] == 8388607 && mt_cli.bodies.col_pos_y[s0] == -8388608 &&
              mt_cli.bodies.col_yaw[s0] == 2.25f && mt_cli.bodies.col_flags[s0] == 0x1234u,
          "ring delta reconstructs clamped Q10 and updated body fields");
    Check(mt_cli.bodies.col_pos_z[s2] == 8388607, "ring delta clamps unclamped Q10 values on the wire");
    Check(mt_cli.world_x[s2] == 8388607 + 500 && mt_cli.world_y[s2] == -8388608 - 600,
          "ring delta propagates parented world coordinates after reconstruction");
    Check(!trench_renderable_alive(&mt_cli.renderables, r0) &&
              trench_renderable_alive(&mt_cli.renderables, r1) &&
              mt_cli.renderables.col_tint[trench_handle_slot(r1)].r == 10 &&
              trench_iso_actor_alive(&mt_cli.iso_actors, ia1) &&
              mt_cli.iso_actors.col_hex_q[trench_handle_slot(ia1)] == -4 &&
              mt_cli.iso_actors.col_elevation[trench_handle_slot(ia0)] == 8388607,
          "ring delta reconstructs renderable and iso_actor tables with Q10 clamp");
}

static void ExtTableRingChecks(void)
{
    trench_world_init(&mt_srv);
    trench_world_init(&mt_cli);
    trench_world_ring_init(&mt_ring);

    size_t unit_ring_sz = trench_ext_ring_bytes(&trench_unit_vtable);
    Check(unit_ring_sz == (TRENCH_SNAPSHOT_RING_SIZE + 2u) * sizeof(TrenchUnitTable),
          "trench_ext_ring_bytes accounts for 32 ring + baseline + scratch slots");

    TrenchUnitTable *srv_units = calloc(1, sizeof *srv_units);
    TrenchUnitTable *cli_units = calloc(1, sizeof *cli_units);
    uint8_t *srv_ring_buf = calloc(1, unit_ring_sz);
    uint8_t *cli_ring_buf = calloc(1, unit_ring_sz);
    Check(srv_units && cli_units && srv_ring_buf && cli_ring_buf, "ext ring test allocs");
    if (!srv_units || !cli_units || !srv_ring_buf || !cli_ring_buf)
    {
        free(srv_units); free(cli_units); free(srv_ring_buf); free(cli_ring_buf);
        return;
    }

    /* Registration validation: reject invalid kind_id (< 4 or > 255), unaligned buffers, and duplicate kind_id. */
    Check(sizeof(TrenchBodyTable) % 16u == 0u && sizeof(TrenchUnitTable) % 16u == 0u &&
              sizeof(TrenchGameStateTable) % 16u == 0u,
          "TRENCH_ALIGN16 ensures all generated table byte_sizes are multiples of 16 in C99");
    Check(!trench_world_register_table(&mt_srv, &trench_body_vtable, &mt_srv.bodies, NULL),
          "register_table rejects built-in kind_id < 4");
    TrenchTableVTable bad_id_vt = trench_unit_vtable;
    bad_id_vt.kind_id = 256u;
    Check(!trench_world_register_table(&mt_srv, &bad_id_vt, srv_units, srv_ring_buf),
          "register_table rejects kind_id > 255");
    Check(!trench_world_register_table(&mt_srv, &trench_unit_vtable, srv_units, srv_ring_buf + 1),
          "register_table rejects unaligned ring_and_scratch_buf");
    Check(!trench_world_register_table(&mt_srv, &trench_unit_vtable, (uint8_t *)srv_units + 8, NULL),
          "register_table rejects unaligned table_storage");
    TrenchTableVTable bad_sz_vt = trench_unit_vtable;
    bad_sz_vt.byte_size = SIZE_MAX / 2u;
    Check(trench_ext_ring_bytes(&bad_sz_vt) == 0u,
          "trench_ext_ring_bytes refuses size_t multiplication overflow");
    Check(trench_world_register_table(&mt_srv, &trench_unit_vtable, srv_units, srv_ring_buf),
          "register_table accepts custom unit table on server");
    Check(!trench_world_register_table(&mt_srv, &trench_unit_vtable, srv_units, srv_ring_buf),
          "register_table rejects duplicate kind_id");
    Check(trench_world_register_table(&mt_cli, &trench_unit_vtable, cli_units, cli_ring_buf),
          "register_table accepts custom unit table on client");

    uint32_t u0 = trench_unit_spawn(srv_units);
    uint32_t u1 = trench_unit_spawn(srv_units);
    srv_units->col_pos_x[trench_handle_slot(u0)] = 99999999; /* snapped in world_step */
    srv_units->col_hp[trench_handle_slot(u0)] = 85;
    srv_units->col_walk_phase[trench_handle_slot(u0)] = 7.25f;
    trench_world_step(&mt_srv, NULL, 0u, 1024u);
    Check(srv_units->col_pos_x[trench_handle_slot(u0)] == 8388607,
          "trench_world_step runs snap_networked on registered extension tables");

    trench_world_ring_push(&mt_ring, &mt_srv);
    uint32_t base_tick = mt_srv.tick;

    /* Diverge on server: mutate u0, destroy u1, spawn u2. */
    srv_units->col_hp[trench_handle_slot(u0)] = 40;
    srv_units->col_walk_phase[trench_handle_slot(u0)] = 99.0f;
    Check(trench_unit_destroy(srv_units, u1), "ext ring destroys u1");
    uint32_t u2 = trench_unit_spawn(srv_units);
    srv_units->col_score[trench_handle_slot(u2)] = 777u;
    trench_world_step(&mt_srv, NULL, 0u, 1024u);

    uint8_t delta_buf[16384];
    size_t delta_bytes = 0u;
    Check(trench_world_ring_write_delta(&mt_ring, base_tick, &mt_srv, delta_buf, sizeof delta_buf, &delta_bytes),
          "world ring write_delta encodes registered extension tables");
    Check(trench_world_ring_read_delta(&mt_ring, base_tick, &mt_cli, delta_buf, delta_bytes),
          "world ring read_delta decodes registered extension tables");
    Check(trench_unit_alive(cli_units, u0) && !trench_unit_alive(cli_units, u1) &&
              trench_unit_alive(cli_units, u2),
          "ext ring delta reconstructs spawned/destroyed/reused handles");
    Check(cli_units->col_hp[trench_handle_slot(u0)] == 40 &&
              cli_units->col_pos_x[trench_handle_slot(u0)] == 8388607 &&
              cli_units->col_score[trench_handle_slot(u2)] == 777u &&
              cli_units->col_walk_phase[trench_handle_slot(u0)] == 7.25f,
          "ext ring delta replicates networked fields and leaves local-only fields isolated");

    free(srv_units);
    free(cli_units);
    free(srv_ring_buf);
    free(cli_ring_buf);
}

static void MealyTickChecks(void)
{
    MealyStratum1And2Checks();
    MealyDeterminismChecks();
    MealyHierarchyChecks();
    MealyRingChecks();
    ExtTableRingChecks();
}

/* ---- Verified Binary Assets (.rig_c, .spr_c, .map_c, .font_c) -------------------------------- */

static void BinAssetsChecks(void)
{
    /* 1. .rig_c roundtrip */
    TrenchRigCBone bones[2] = {0};
    strcpy(bones[0].name, "root");
    bones[0].parent = -1;
    bones[0].rest[0] = 1.0f;
    bones[0].rest[5] = 1.0f;
    bones[0].rest[10] = 1.0f;
    strcpy(bones[1].name, "child");
    bones[1].parent = 0;
    bones[1].rest[0] = 1.0f;
    bones[1].rest[5] = 1.0f;
    bones[1].rest[10] = 1.0f;
    bones[1].rest[3] = 2.0f;

    TrenchRigCVertex verts[2] = {
        {.bone = {0, 1, 0, 0}, .weight = {0.5f, 0.5f, 0.0f, 0.0f}},
        {.bone = {1, 0, 0, 0}, .weight = {1.0f, 0.0f, 0.0f, 0.0f}},
    };
    TrenchRigCClip clips[2] = {
        {.name = "idle", .firstFrame = 0u, .frameCount = 2u},
        {.name = "walk", .firstFrame = 2u, .frameCount = 1u},
    };
    float poses[3 * 2 * 12];
    for (size_t i = 0; i < sizeof poses / sizeof poses[0]; i++)
        poses[i] = (float)(i + 1) * 0.25f;

    TrenchRigCData rig_in = {.fps = 30.0f,
                             .boneCount = 2u,
                             .vertexCount = 2u,
                             .clipCount = 2u,
                             .frameCount = 3u,
                             .bones = bones,
                             .vertices = verts,
                             .clips = clips,
                             .poses = poses};
    unsigned char *rig_bytes = NULL;
    uint32_t rig_size = 0u;
    Check(TrenchRigCWrite(&rig_in, &rig_bytes, &rig_size) && rig_bytes != NULL && (rig_size % 16u) == 0u,
          ".rig_c writes cleanly");
    TrenchBinView rig_view;
    TrenchRigCData rig_out;
    Check(TrenchBinViewOpen(&rig_view, rig_bytes, rig_size, TRENCH_MAGIC_RIGC) &&
              TrenchRigCRead(&rig_view, &rig_out) &&
              rig_out.fps == 30.0f && rig_out.boneCount == 2u && rig_out.vertexCount == 2u &&
              rig_out.clipCount == 2u && rig_out.frameCount == 3u &&
              memcmp(rig_out.bones, bones, sizeof bones) == 0 &&
              memcmp(rig_out.vertices, verts, sizeof verts) == 0 &&
              memcmp(rig_out.clips, clips, sizeof clips) == 0 &&
              memcmp(rig_out.poses, poses, sizeof poses) == 0,
          ".rig_c roundtrips through TrenchBinViewOpen and TrenchRigCRead");

    /* 2. .spr_c roundtrip */
    unsigned char spr_pixels[16u * 16u * 4u];
    memset(spr_pixels, 0xAB, sizeof spr_pixels);
    TrenchSprCFrame spr_frames[2] = {
        {.x = 0u, .y = 0u, .w = 8u, .h = 8u, .ox = 1u, .oy = 1u, .ow = 6u, .oh = 6u},
        {.x = 8u, .y = 0u, .w = 8u, .h = 8u, .ox = 8u, .oy = 2u, .ow = 4u, .oh = 4u},
    };
    TrenchSprCData spr_in = {.meta = {.width = 16u, .height = 16u, .frameCount = 2u, .flags = 3u},
                             .frames = spr_frames,
                             .pixels = spr_pixels};
    unsigned char *spr_bytes = NULL;
    uint32_t spr_size = 0u;
    Check(TrenchSprCWrite(&spr_in, &spr_bytes, &spr_size) && spr_bytes != NULL, ".spr_c writes cleanly");
    TrenchBinView spr_view;
    TrenchSprCData spr_out;
    Check(TrenchBinViewOpen(&spr_view, spr_bytes, spr_size, TRENCH_MAGIC_SPRC) &&
              TrenchSprCRead(&spr_view, &spr_out) &&
              memcmp(&spr_out.meta, &spr_in.meta, sizeof spr_in.meta) == 0 &&
              memcmp(spr_out.frames, spr_frames, sizeof spr_frames) == 0 &&
              memcmp(spr_out.pixels, spr_pixels, sizeof spr_pixels) == 0,
          ".spr_c roundtrips through TrenchBinViewOpen and TrenchSprCRead");

    /* 3. .map_c roundtrip */
    uint8_t map_terr[24], map_wall[24];
    uint32_t map_prop[24];
    for (uint32_t i = 0; i < 24u; i++)
    {
        map_terr[i] = (uint8_t)(i + 1u);
        map_wall[i] = (uint8_t)(i ^ 0x5Au);
        map_prop[i] = i * 100u + 7u;
    }
    TrenchMapCData map_in = {.header = {.width = 4u, .height = 3u, .levels = 2u, .flags = 9u},
                             .terrain = map_terr,
                             .walls = map_wall,
                             .props = map_prop};
    unsigned char *map_bytes = NULL;
    uint32_t map_size = 0u;
    Check(TrenchMapCWrite(&map_in, &map_bytes, &map_size) && map_bytes != NULL, ".map_c writes cleanly");
    TrenchBinView map_view;
    TrenchMapCData map_out;
    Check(TrenchBinViewOpen(&map_view, map_bytes, map_size, TRENCH_MAGIC_MAPC) &&
              TrenchMapCRead(&map_view, &map_out) &&
              memcmp(&map_out.header, &map_in.header, sizeof map_in.header) == 0 &&
              memcmp(map_out.terrain, map_terr, sizeof map_terr) == 0 &&
              memcmp(map_out.walls, map_wall, sizeof map_wall) == 0 &&
              memcmp(map_out.props, map_prop, sizeof map_prop) == 0,
          ".map_c roundtrips through TrenchBinViewOpen and TrenchMapCRead");

    /* 4. .font_c roundtrip */
    unsigned char font_pixels[16u * 16u * 4u];
    memset(font_pixels, 0xFF, sizeof font_pixels);
    TrenchFontCGlyph glyphs[2] = {
        {.codepoint = 'A', .x = 0u, .y = 0u, .w = 8u, .h = 16u, .xoff = 0, .yoff = 0, .xadvance = 8},
        {.codepoint = 'B', .x = 8u, .y = 0u, .w = 8u, .h = 16u, .xoff = 0, .yoff = 0, .xadvance = 8},
    };
    TrenchFontCData font_in = {
        .header = {.atlas_width = 16u,
                   .atlas_height = 16u,
                   .line_height = 16u,
                   .base_size = 16u,
                   .white_x = 15u,
                   .white_y = 15u},
        .glyphCount = 2u,
        .glyphs = glyphs,
        .pixels = font_pixels};
    unsigned char *font_bytes = NULL;
    uint32_t font_size = 0u;
    Check(TrenchFontCWrite(&font_in, &font_bytes, &font_size) && font_bytes != NULL, ".font_c writes cleanly");
    TrenchBinView font_view;
    TrenchFontCData font_out;
    Check(TrenchBinViewOpen(&font_view, font_bytes, font_size, TRENCH_MAGIC_FNTC) &&
              TrenchFontCRead(&font_view, &font_out) &&
              memcmp(&font_out.header, &font_in.header, sizeof font_in.header) == 0 &&
              font_out.glyphCount == 2u &&
              memcmp(font_out.glyphs, glyphs, sizeof glyphs) == 0 &&
              memcmp(font_out.pixels, font_pixels, sizeof font_pixels) == 0,
          ".font_c roundtrips through TrenchBinViewOpen and TrenchFontCRead");

    /* 5. Adversarial corruption: unaligned section offset */
    unsigned char *corrupt = malloc(map_size);
    Check(corrupt != NULL, "corruption scratch allocates");
    if (corrupt)
    {
        memcpy(corrupt, map_bytes, map_size);
        TrenchBinSection sec;
        memcpy(&sec, corrupt + sizeof(TrenchBinHeader), sizeof sec);
        sec.offset += 1u;
        memcpy(corrupt + sizeof(TrenchBinHeader), &sec, sizeof sec);
        Check(!TrenchBinViewOpen(&map_view, corrupt, map_size, TRENCH_MAGIC_MAPC),
              "unaligned section offset is rejected");

        /* Truncated buffer */
        Check(!TrenchBinViewOpen(&map_view, map_bytes, map_size - 1u, TRENCH_MAGIC_MAPC),
              "truncated buffer (size - 1) is rejected");
        Check(!TrenchBinViewOpen(&map_view, map_bytes, 12u, TRENCH_MAGIC_MAPC),
              "truncated buffer below header size is rejected");

        /* UINT32_MAX count*stride overflow in section table and builder */
        memcpy(corrupt, map_bytes, map_size);
        memcpy(&sec, corrupt + sizeof(TrenchBinHeader), sizeof sec);
        sec.count = UINT32_MAX;
        sec.stride = 16u;
        memcpy(corrupt + sizeof(TrenchBinHeader), &sec, sizeof sec);
        Check(!TrenchBinViewOpen(&map_view, corrupt, map_size, TRENCH_MAGIC_MAPC),
              "UINT32_MAX count*stride overflow in section table is rejected");
        free(corrupt);
    }

    TrenchBinBuilder overflow_builder;
    TrenchBinBuilderInit(&overflow_builder, TRENCH_MAGIC_MAPC);
    Check(!TrenchBinBuilderAddSection(&overflow_builder, TRENCH_TAG_PROP, map_prop, UINT32_MAX, 4u),
          "TrenchBinBuilderAddSection rejects UINT32_MAX count*stride overflow");
    TrenchBinBuilderFree(&overflow_builder);

    /* Map header dimensions that overflow 32-bit cell count */
    {
        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_MAPC);
        TrenchMapCHeader bad_map_hdr = {.width = 65536u, .height = 65536u, .levels = 1u, .flags = 0u};
        unsigned char *bad_bytes = NULL;
        uint32_t bad_size = 0u;
        uint8_t dummy1 = 0u;
        uint32_t dummy4 = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_HEAD, &bad_map_hdr, 1u, sizeof bad_map_hdr) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_TERR, &dummy1, 1u, 1u) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_WALL, &dummy1, 1u, 1u) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_PROP, &dummy4, 1u, 4u) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchMapCData mo;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_MAPC) &&
                      !TrenchMapCValidate(&v) && !TrenchMapCRead(&v, &mo),
                  "64-bit overflowing map dimensions are rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial map container builds");
        }
    }

    /* Cyclic bone parent in .rig_c (both Write refusal and crafted container Validate/Read refusal) */
    {
        TrenchRigCBone cyclic_bones[2] = {bones[0], bones[1]};
        cyclic_bones[0].parent = 1;
        cyclic_bones[1].parent = 0;
        TrenchRigCData bad_rig = rig_in;
        bad_rig.bones = cyclic_bones;
        unsigned char *tmp = NULL;
        uint32_t tmp_sz = 0u;
        Check(!TrenchRigCWrite(&bad_rig, &tmp, &tmp_sz), "TrenchRigCWrite refuses cyclic bone parent");

        TrenchRigCMeta meta = {rig_in.fps, rig_in.boneCount, rig_in.vertexCount, rig_in.clipCount, rig_in.frameCount};
        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_RIGC);
        unsigned char *bad_bytes = NULL;
        uint32_t bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &meta, 1u, sizeof meta) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_BONE, cyclic_bones, 2u, sizeof(TrenchRigCBone)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_VERT, verts, 2u, sizeof(TrenchRigCVertex)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_CLIP, clips, 2u, sizeof(TrenchRigCClip)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_POSE, poses, 3u, 2u * 12u * sizeof(float)) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchRigCData ro;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_RIGC) &&
                      !TrenchRigCValidate(&v) && !TrenchRigCRead(&v, &ro),
                  "cyclic bone parent in .rig_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial cyclic rig container builds");
        }
    }

    /* Out-of-range vertex bone index in .rig_c */
    {
        TrenchRigCVertex bad_verts[2] = {verts[0], verts[1]};
        bad_verts[1].bone[2] = 2u; /* >= boneCount (2) */
        TrenchRigCData bad_rig = rig_in;
        bad_rig.vertices = bad_verts;
        unsigned char *tmp = NULL;
        uint32_t tmp_sz = 0u;
        Check(!TrenchRigCWrite(&bad_rig, &tmp, &tmp_sz),
              "TrenchRigCWrite refuses out-of-range vertex bone index");

        TrenchRigCMeta meta = {rig_in.fps, rig_in.boneCount, rig_in.vertexCount, rig_in.clipCount, rig_in.frameCount};
        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_RIGC);
        unsigned char *bad_bytes = NULL;
        uint32_t bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &meta, 1u, sizeof meta) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_BONE, bones, 2u, sizeof(TrenchRigCBone)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_VERT, bad_verts, 2u, sizeof(TrenchRigCVertex)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_CLIP, clips, 2u, sizeof(TrenchRigCClip)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_POSE, poses, 3u, 2u * 12u * sizeof(float)) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchRigCData ro;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_RIGC) &&
                      !TrenchRigCValidate(&v) && !TrenchRigCRead(&v, &ro),
                  "out-of-range vertex bone index in .rig_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial oob bone rig container builds");
        }
    }

    /* Clip table hardening: unsorted overlaps, zero-length and wrapping ranges, and the 4096 cap. */
    {
        TrenchRigCBone one_bone[1] = {bones[0]};
        float six_poses[6 * 1 * 12];
        memset(six_poses, 0, sizeof six_poses);
        /* [2,4), [0,2), [3,5) sum to the 6-frame pose section, but the first and third clips both
           claim frame 3. No adjacent pair in array order overlaps, so only a sort+sweep catches
           it. */
        TrenchRigCClip unsorted[3] = {
            {.name = "mid", .firstFrame = 2u, .frameCount = 2u},
            {.name = "low", .firstFrame = 0u, .frameCount = 2u},
            {.name = "high", .firstFrame = 3u, .frameCount = 2u},
        };
        TrenchRigCData overlap_rig = {.fps = 30.0f,
                                      .boneCount = 1u,
                                      .vertexCount = 0u,
                                      .clipCount = 3u,
                                      .frameCount = 6u,
                                      .bones = one_bone,
                                      .vertices = NULL,
                                      .clips = unsorted,
                                      .poses = six_poses};
        unsigned char *tmp = NULL;
        uint32_t tmp_sz = 0u;
        Check(!TrenchRigCWrite(&overlap_rig, &tmp, &tmp_sz),
              "TrenchRigCWrite refuses unsorted overlapping clips");

        TrenchRigCClip zero_len[2] = {
            {.name = "real", .firstFrame = 0u, .frameCount = 2u},
            {.name = "empty", .firstFrame = 2u, .frameCount = 0u},
        };
        TrenchRigCData zero_rig = overlap_rig;
        zero_rig.clipCount = 2u;
        zero_rig.frameCount = 2u;
        zero_rig.clips = zero_len;
        Check(!TrenchRigCWrite(&zero_rig, &tmp, &tmp_sz),
              "TrenchRigCWrite refuses a zero-length clip");

        TrenchRigCClip wrap[1] = {{.name = "wrap", .firstFrame = UINT32_MAX, .frameCount = 2u}};
        TrenchRigCData wrap_rig = overlap_rig;
        wrap_rig.clipCount = 1u;
        wrap_rig.frameCount = 2u;
        wrap_rig.clips = wrap;
        Check(!TrenchRigCWrite(&wrap_rig, &tmp, &tmp_sz),
              "TrenchRigCWrite refuses a wrapping clip range");

        /* 4096 well-formed clips write cleanly (the overlap sweep's heap path); one more is
           refused up front by the explicit cap. */
        const uint32_t cap = 4096u;
        TrenchRigCClip *many = malloc((size_t)(cap + 1u) * sizeof *many);
        float *many_poses = malloc((size_t)(cap + 1u) * 12u * sizeof *many_poses);
        Check(many != NULL && many_poses != NULL, "clip-cap test allocs");
        if (many && many_poses)
        {
            for (uint32_t i = 0; i <= cap; i++)
            {
                many[i] = (TrenchRigCClip){.firstFrame = i, .frameCount = 1u};
                many[i].name[0] = 'c';
            }
            memset(many_poses, 0, (size_t)(cap + 1u) * 12u * sizeof *many_poses);
            TrenchRigCData big = {.fps = 30.0f,
                                  .boneCount = 1u,
                                  .vertexCount = 0u,
                                  .clipCount = cap,
                                  .frameCount = cap,
                                  .bones = one_bone,
                                  .vertices = NULL,
                                  .clips = many,
                                  .poses = many_poses};
            Check(TrenchRigCWrite(&big, &tmp, &tmp_sz) && tmp != NULL,
                  "4096 clips at the cap write cleanly");
            free(tmp);
            tmp = NULL;
            tmp_sz = 0u;
            big.clipCount = cap + 1u;
            big.frameCount = cap + 1u;
            Check(!TrenchRigCWrite(&big, &tmp, &tmp_sz),
                  "TrenchRigCWrite refuses more than 4096 clips");
        }
        free(many);
        free(many_poses);
    }

    /* Out-of-bounds white-pixel and glyph rect in .font_c */
    {
        TrenchFontCHeader bad_white = font_in.header;
        bad_white.white_x = 16u;
        TrenchFontCData bad_font = font_in;
        bad_font.header = bad_white;
        unsigned char *tmp = NULL;
        uint32_t tmp_sz = 0u;
        Check(!TrenchFontCWrite(&bad_font, &tmp, &tmp_sz),
              "TrenchFontCWrite refuses out-of-bounds white pixel");

        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_FNTC);
        unsigned char *bad_bytes = NULL;
        uint32_t bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_HEAD, &bad_white, 1u, sizeof bad_white) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_GLYP, glyphs, 2u, sizeof(TrenchFontCGlyph)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, font_pixels, 16u * 16u, 4u) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchFontCData fo;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_FNTC) &&
                      !TrenchFontCValidate(&v) && !TrenchFontCRead(&v, &fo),
                  "out-of-bounds white pixel in .font_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial white-pixel font container builds");
        }

        TrenchFontCGlyph bad_glyphs[2] = {glyphs[0], glyphs[1]};
        bad_glyphs[1].x = 12u;
        bad_glyphs[1].w = 8u; /* 12 + 8 = 20 > 16 */
        bad_font = font_in;
        bad_font.glyphs = bad_glyphs;
        Check(!TrenchFontCWrite(&bad_font, &tmp, &tmp_sz),
              "TrenchFontCWrite refuses out-of-bounds glyph rect");

        TrenchBinBuilderInit(&b, TRENCH_MAGIC_FNTC);
        bad_bytes = NULL;
        bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_HEAD, &font_in.header, 1u, sizeof font_in.header) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_GLYP, bad_glyphs, 2u, sizeof(TrenchFontCGlyph)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, font_pixels, 16u * 16u, 4u) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchFontCData fo;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_FNTC) &&
                      !TrenchFontCValidate(&v) && !TrenchFontCRead(&v, &fo),
                  "out-of-bounds glyph rect in .font_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial glyph font container builds");
        }
    }

    /* Out-of-bounds frame and opaque rect in .spr_c */
    {
        TrenchSprCFrame bad_frames[2] = {spr_frames[0], spr_frames[1]};
        bad_frames[0].w = 20u; /* 0 + 20 > 16 */
        TrenchSprCData bad_spr = spr_in;
        bad_spr.frames = bad_frames;
        unsigned char *tmp = NULL;
        uint32_t tmp_sz = 0u;
        Check(!TrenchSprCWrite(&bad_spr, &tmp, &tmp_sz),
              "TrenchSprCWrite refuses out-of-bounds frame rect");

        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_SPRC);
        unsigned char *bad_bytes = NULL;
        uint32_t bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &spr_in.meta, 1u, sizeof spr_in.meta) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_FRAM, bad_frames, 2u, sizeof(TrenchSprCFrame)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, spr_pixels, 16u * 16u, 4u) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchSprCData so;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_SPRC) &&
                      !TrenchSprCValidate(&v) && !TrenchSprCRead(&v, &so),
                  "out-of-bounds frame rect in .spr_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial frame spr container builds");
        }

        /* Opaque subrect inside atlas (x=10, w=4 <= 16) yet outside its own frame (x=0, w=8) */
        bad_frames[0] = spr_frames[0];
        bad_frames[0].ox = 10u;
        bad_frames[0].ow = 4u;
        Check(!TrenchSprCWrite(&bad_spr, &tmp, &tmp_sz),
              "TrenchSprCWrite refuses opaque rect outside frame rect");

        TrenchBinBuilderInit(&b, TRENCH_MAGIC_SPRC);
        bad_bytes = NULL;
        bad_size = 0u;
        if (TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &spr_in.meta, 1u, sizeof spr_in.meta) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_FRAM, bad_frames, 2u, sizeof(TrenchSprCFrame)) &&
            TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, spr_pixels, 16u * 16u, 4u) &&
            TrenchBinBuilderFinish(&b, &bad_bytes, &bad_size))
        {
            TrenchBinView v;
            TrenchSprCData so;
            Check(TrenchBinViewOpen(&v, bad_bytes, bad_size, TRENCH_MAGIC_SPRC) &&
                      !TrenchSprCValidate(&v) && !TrenchSprCRead(&v, &so),
                  "opaque rect outside frame rect in .spr_c is rejected");
            free(bad_bytes);
        }
        else
        {
            TrenchBinBuilderFree(&b);
            Check(false, "adversarial opaque-rect spr container builds");
        }
    }

    free(rig_bytes);
    free(spr_bytes);
    free(map_bytes);
    free(font_bytes);
}

/* ---- Pass-2 hardening: saturation, wrap, tags, spawn commands, delta monotonicity ------------ */
typedef struct HardeningLog
{
    uint32_t timer_fires;
    uint32_t inbox_tags[4];
    uint32_t inbox_seen;
    int32_t dt_seen;
} HardeningLog;

static void HardeningHandler(TrenchRowCtx *ctx, uint32_t self_handle, uint32_t slot)
{
    (void)self_handle;
    HardeningLog *log = (HardeningLog *)ctx->user;
    if (!log)
        return;
    if (ctx->timer_fired)
        log->timer_fires++;
    if (ctx->has_inbox && log->inbox_seen < 4u)
        log->inbox_tags[log->inbox_seen++] = ctx->inbox_tag;
    log->dt_seen = ctx->dt_q10;
    if (slot == 0u && ctx->tick == 0u)
        trench_ctx_push_cmd(ctx, (TrenchCmd){.type = TRENCH_CMD_SEND, .seq = 0u, .target = trench_handle_pack(1u, 1u), .arg0 = 0xABCDu});
}

static void MealyHardeningChecks(void)
{
    TrenchWorld *w = calloc(1, sizeof *w);
    Check(w != NULL, "hardening world alloc");
    if (!w)
        return;
    trench_world_init(w);
    HardeningLog log = {0};
    w->body_handler = HardeningHandler;
    w->handler_user = &log;

    /* INT32_MAX velocity at the Q10 ceiling: the delta clamps and the add saturates, no UB. */
    uint32_t h0 = trench_body_spawn(&w->bodies);
    uint32_t h1 = trench_body_spawn(&w->bodies);
    uint32_t s0 = trench_handle_slot(h0);
    w->bodies.col_pos_x[s0] = 8388607;
    w->bodies.col_pos_y[s0] = -8388608;
    w->bodies.col_vel_x[s0] = INT32_MAX;
    w->bodies.col_vel_y[s0] = INT32_MIN;
    w->bodies.col_next_think_tick[s0] = 1u; /* wake slot 0 at tick 0 so it can SEND */
    trench_world_step(w, NULL, 0u, 1024u);
    Check(w->bodies.col_pos_x[s0] == 8388607 && w->bodies.col_pos_y[s0] == -8388608,
          "INT32_MAX velocity saturates at the Q10 ceiling instead of overflowing");
    Check(log.dt_seen == 1024, "ctx dt_q10 reaches the handler");

    /* SEND tag delivery: slot 1 wakes with the tag, and the tag is one-shot. */
    trench_world_step(w, NULL, 0u, 1024u); /* slot 1 wakes with the tag committed at tick 0 */
    Check(log.inbox_seen >= 1u && log.inbox_tags[0] == 0xABCDu, "SEND arg0 arrives as ctx inbox_tag");
    trench_world_push_cmd(w, (TrenchCmd){.type = TRENCH_CMD_SEND, .seq = 0u, .target = h1, .arg0 = 0u});
    trench_world_step(w, NULL, 0u, 1024u); /* stratum 3 commits the SEND and sets the (zero) tag */
    trench_world_step(w, NULL, 0u, 1024u); /* slot 1 wakes and reads the cleared tag */
    Check(log.inbox_seen >= 2u && log.inbox_tags[1] == 0u, "inbox_tag clears between SENDs");

    /* Timer wrap: an overdue timer fires across the uint32 tick wrap. */
    log.timer_fires = 0u;
    w->tick = UINT32_MAX;
    w->bodies.col_next_think_tick[s0] = UINT32_MAX - 5u;
    trench_world_step(w, NULL, 0u, 1024u); /* target_tick wraps to 0 */
    Check(log.timer_fires >= 1u, "overdue timer fires across the tick wrap");
    Check(w->tick == 0u, "tick wraps to zero");

    /* Parent + child world add runs in int64; the step-end Q10 snap bounds the inputs first. */
    w->bodies.col_pos_x[s0] = INT32_MAX;
    uint32_t h2 = trench_body_spawn(&w->bodies);
    uint32_t s2 = trench_handle_slot(h2);
    w->bodies.col_pos_x[s2] = INT32_MAX;
    trench_world_push_cmd(w, (TrenchCmd){.type = TRENCH_CMD_REPARENT_BODY, .seq = 0u, .target = h2, .arg0 = h0});
    trench_world_step(w, NULL, 0u, 0u);
    Check(w->bodies.col_pos_x[s0] == 8388607 && w->bodies.col_pos_x[s2] == 8388607 &&
              w->world_x[s2] == 8388607 + 8388607,
          "world propagation adds snapped Q10 coords without overflow");

    /* Stratum-3 spawn commands for the other kinds, with dead-handle validation. */
    uint32_t rc0 = w->renderables.count, ac0 = w->iso_actors.count;
    trench_world_push_cmd(w, (TrenchCmd){.type = TRENCH_CMD_SPAWN_RENDERABLE, .seq = 0u,
                                         .arg0 = h0, .arg1 = 5, .arg2 = 6, .arg3 = 7});
    trench_world_push_cmd(w, (TrenchCmd){.type = TRENCH_CMD_SPAWN_ISO_ACTOR, .seq = 1u,
                                         .arg0 = h0, .arg1 = -3, .arg2 = 4, .arg3 = 900});
    trench_world_push_cmd(w, (TrenchCmd){.type = TRENCH_CMD_SPAWN_RENDERABLE, .seq = 2u,
                                         .arg0 = 0xDEAD0001u, .arg1 = 1, .arg2 = 1, .arg3 = 1});
    trench_world_step(w, NULL, 0u, 0u);
    Check(w->renderables.count == rc0 + 1u && w->iso_actors.count == ac0 + 1u,
          "SPAWN_RENDERABLE/SPAWN_ISO_ACTOR commit in stratum 3");
    bool found_r = false, found_a = false;
    for (uint32_t s = 0; s < TRENCH_RENDERABLE_CAPACITY; s++)
        if ((w->renderables.live[s >> 6] & (UINT64_C(1) << (s & 63u))) != 0u &&
            w->renderables.col_mesh_id[s] == 5u && w->renderables.col_texture_id[s] == 6u &&
            w->renderables.col_shader_id[s] == 7u && w->renderables.col_body[s] == h0)
            found_r = true;
    for (uint32_t s = 0; s < TRENCH_ISO_ACTOR_CAPACITY; s++)
        if ((w->iso_actors.live[s >> 6] & (UINT64_C(1) << (s & 63u))) != 0u &&
            w->iso_actors.col_hex_q[s] == -3 && w->iso_actors.col_hex_r[s] == 4 &&
            w->iso_actors.col_elevation[s] == 900 && w->iso_actors.col_parent[s] == h0)
            found_a = true;
    Check(found_r && found_a, "spawn commands populate columns from arg0..arg3");
    Check(w->renderables.count == rc0 + 1u, "a dead body handle refuses the renderable spawn");

    /* Delta monotonicity: a blob whose tick does not advance past the base is rejected. */
    TrenchWorldRing ring;
    trench_world_ring_init(&ring);
    trench_world_ring_push(&ring, w);
    uint32_t base_tick = w->tick;
    trench_world_step(w, NULL, 0u, 1024u);
    uint8_t buf[16384];
    size_t n = 0u;
    Check(trench_world_ring_write_delta(&ring, base_tick, w, buf, sizeof buf, &n), "hardening delta writes");
    uint8_t tampered[16384];
    memcpy(tampered, buf, n);
    uint32_t same = base_tick; /* new_tick == base_tick: not strictly forward */
    /* The bit codec packs the 32-bit tick LSB-first, so byte 0 holds the low octet. */
    tampered[0] = (uint8_t)same; tampered[1] = (uint8_t)(same >> 8);
    tampered[2] = (uint8_t)(same >> 16); tampered[3] = (uint8_t)(same >> 24);
    TrenchWorld *cli = calloc(1, sizeof *cli);
    trench_world_init(cli);
    Check(!trench_world_ring_read_delta(&ring, base_tick, cli, tampered, n),
          "read_delta rejects a non-advancing tick");
    Check(trench_world_ring_read_delta(&ring, base_tick, cli, buf, n), "the honest delta still reads");
    free(cli);
    free(w);
}

/* ---- mealy_net: real localhost UDP replication ----------------------------------------------- */
typedef struct NetTestState
{
    uint32_t steps;
    uint32_t last_input_count;
    TrenchInputCmd last_inputs[8];
} NetTestState;

static void NetTestStep(void *user, TrenchWorld *w, const TrenchInputCmd *inputs, uint32_t count, uint32_t dt_q10)
{
    NetTestState *st = (NetTestState *)user;
    st->steps++;
    if (count > 0u) /* keep the most recent non-empty input batch across idle ticks */
    {
        st->last_input_count = count;
        for (uint32_t i = 0u; i < count && i < 8u; i++)
            st->last_inputs[i] = inputs[i];
    }
    trench_world_step(w, inputs, count, dt_q10);
}

static bool RefuseSpawnCmd(void *user, uint16_t player_id, const TrenchCmd *cmd)
{
    (void)user;
    (void)player_id;
    return cmd->type != TRENCH_CMD_SPAWN_BODY;
}

/* Advance both endpoints in lockstep; dt is sim time, ENet delivers on localhost within a poll. */
static void Pump(MealyNet *s, MealyNet *c, int iters)
{
    for (int i = 0; i < iters; i++)
    {
        MealyNetStep(s, 1.0 / 60.0);
        MealyNetStep(c, 1.0 / 60.0);
    }
}

/* Sends go out at 20 Hz against a 60 Hz sim, so the client trails by at most a few ticks. */
static bool NearCurrent(const MealyNet *c, const TrenchWorld *sw)
{
    return c->tick <= sw->tick && sw->tick - c->tick <= 3u;
}

static void MealyNetChecks(void)
{
    MealyNet *srv = calloc(1, sizeof *srv);
    MealyNet *cli = calloc(1, sizeof *cli);
    TrenchWorld *sw = calloc(1, sizeof *sw);
    TrenchWorld *cw = calloc(1, sizeof *cw);
    Check(srv && cli && sw && cw, "mealy_net allocs");
    if (!srv || !cli || !sw || !cw)
        goto done;
    trench_world_init(sw);
    trench_world_init(cw);
    uint32_t b0 = trench_body_spawn(&sw->bodies);
    sw->bodies.col_pos_x[trench_handle_slot(b0)] = 4096;
    sw->bodies.col_yaw[trench_handle_slot(b0)] = 1.5f;
    uint32_t r0 = trench_renderable_spawn(&sw->renderables);
    sw->renderables.col_mesh_id[trench_handle_slot(r0)] = 42u;

    NetTestState st = {0};
    MealyConfig cfg = {0};
    cfg.game_version = 7u;
    cfg.world_seed = 1234u;
    cfg.user = &st;
    cfg.step = NetTestStep;
    Check(MealyNetHost(srv, sw, &cfg, 0), "mealy_net host opens on an OS-assigned port");
    uint16_t port = MealyNetPort(srv);
    Check(port != 0u, "the host port is queryable");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", port), "mealy_net join connects to localhost");
    Check(cw->body_handler == NULL, "the client world is render-only");

    Pump(srv, cli, 240);
    Check(cli->state == MEALY_CLIENT_ACTIVE, "handshake reaches ACTIVE (HELLO/WELCOME/FULL/ACK)");
    Check(cli->player_id == 0u, "the first client is player 0");
    Check(cli->seed == 1234u, "the client stores the server's world seed from WELCOME");
    Check(NearCurrent(cli, sw) && cli->tick > 0u, "the client replicates the server tick");
    Check(trench_body_alive(&cw->bodies, b0) &&
              cw->bodies.col_pos_x[trench_handle_slot(b0)] == 4096 &&
              cw->bodies.col_yaw[trench_handle_slot(b0)] == 1.5f &&
              trench_renderable_alive(&cw->renderables, r0) &&
              cw->renderables.col_mesh_id[trench_handle_slot(r0)] == 42u,
          "FULL snapshot replicates bodies and renderables");
    Check(MealyNetRenderTick(cli) > 0.0, "the render interpolator advances after snapshots");

    /* Input replication: clamped moves, sanitized non-finite angles, player id gate. */
    TrenchInputCmd in = {0};
    in.tick = cli->tick + 1u;
    in.player_id = cli->player_id;
    in.buttons = 3u;
    in.move_x_q10 = INT32_MAX; /* clamps to the Q10 ceiling server-side */
    in.move_y_q10 = -500;
    in.yaw = NAN;
    in.pitch = 0.25f;
    Check(MealyNetSendInput(cli, &in), "client sends an input");
    Pump(srv, cli, 12);
    Check(st.last_input_count >= 1u && st.last_inputs[0].move_x_q10 == 8388607 &&
              st.last_inputs[0].move_y_q10 == -500 && st.last_inputs[0].yaw == 0.0f &&
              st.last_inputs[0].buttons == 3u,
          "server clamps moves and sanitizes NaN yaw on replicated input");
    TrenchInputCmd bad = in;
    bad.tick = sw->tick + 100u; /* outside the [-32, +8] window */
    bad.player_id = 99u;        /* and the wrong player */
    MealyNetSendInput(cli, &bad);
    st.last_input_count = 0u;
    Pump(srv, cli, 12);
    Check(st.last_input_count == 0u, "out-of-window / wrong-player input is dropped");

    /* Command replication: spawn, dedup, and the authority policy callback. */
    uint32_t bodies_before = sw->bodies.count;
    TrenchCmd spawn = {0};
    spawn.type = TRENCH_CMD_SPAWN_BODY;
    spawn.arg0 = 0x55u;
    spawn.arg1 = 700;
    spawn.arg2 = -800;
    spawn.arg3 = 900;
    Check(MealyNetSendCmd(cli, &spawn), "client sends a reliable command");
    Pump(srv, cli, 12);
    Check(sw->bodies.count == bodies_before + 1u, "CLIENT_CMD spawns a body on the server");
    cli->cmd_seq = 0u; /* replay the same sequence number */
    MealyNetSendCmd(cli, &spawn);
    Pump(srv, cli, 12);
    Check(sw->bodies.count == bodies_before + 1u, "a replayed command sequence is deduped");
    srv->cfg.allow_cmd = RefuseSpawnCmd;
    MealyNetSendCmd(cli, &spawn);
    Pump(srv, cli, 12);
    Check(sw->bodies.count == bodies_before + 1u, "the allow_cmd policy refuses a command");
    srv->cfg.allow_cmd = NULL;
    Pump(srv, cli, 20);
    Check(NearCurrent(cli, sw), "deltas keep the client current after commands");

    /* Torn chunk: a 2-chunk delta with only chunk 0 delivered must never be applied. Chunk 0 is
       full-size -- a short non-final chunk is refused outright (checked below). */
    uint32_t held = cli->tick;
    unsigned char torn[8 + MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
    memset(torn, 0, sizeof torn);
    CoreNetWriter tw = CoreNetWriterBegin(torn, sizeof torn);
    CoreNetWriteU32(&tw, MEALY_MAGIC);
    CoreNetWriteU8(&tw, (uint8_t)MEALY_PROTOCOL);
    CoreNetWriteU8(&tw, MEALY_MSG_WORLD_DELTA_CHUNK);
    CoreNetWriteU16(&tw, 0u);
    CoreNetWriteU32(&tw, sw->tick + 5u);
    CoreNetWriteU32(&tw, held);
    CoreNetWriteU16(&tw, 0u); /* chunk_index */
    CoreNetWriteU16(&tw, 2u); /* chunk_count: the second chunk never arrives */
    CoreNetWriteU16(&tw, (uint16_t)MEALY_CHUNK_PAYLOAD);
    CoreNetSend(&srv->ep, srv->actors[0].peer, 0, torn, sizeof torn, true);
    Pump(srv, cli, 4);
    Check(cli->tick == held, "a partial chunk assembly never touches the client world");
    Pump(srv, cli, 60);
    Check(NearCurrent(cli, sw) && cli->state == MEALY_CLIENT_ACTIVE,
          "a later complete delta supersedes the torn one");

    /* Short non-final chunk: chunk 0 of a declared 2-chunk delta carrying only 4 bytes must be
       refused outright -- accepting it would leave a zero hole in the assembled blob. */
    unsigned char shortChunk[8 + MEALY_CHUNK_HEADER + 4];
    CoreNetWriter scw = CoreNetWriterBegin(shortChunk, sizeof shortChunk);
    CoreNetWriteU32(&scw, MEALY_MAGIC);
    CoreNetWriteU8(&scw, (uint8_t)MEALY_PROTOCOL);
    CoreNetWriteU8(&scw, MEALY_MSG_WORLD_DELTA_CHUNK);
    CoreNetWriteU16(&scw, 0u);
    CoreNetWriteU32(&scw, sw->tick + 5u);
    CoreNetWriteU32(&scw, cli->tick);
    CoreNetWriteU16(&scw, 0u); /* chunk_index */
    CoreNetWriteU16(&scw, 2u); /* chunk_count */
    CoreNetWriteU16(&scw, 4u); /* short while not final */
    CoreNetWriteU32(&scw, 0u);
    CoreNetSend(&srv->ep, srv->actors[0].peer, 0, shortChunk, sizeof shortChunk, true);
    Pump(srv, cli, 2);
    Check(cli->asm_.count == 0u, "a short non-final chunk never starts an assembly");
    Pump(srv, cli, 60);
    Check(NearCurrent(cli, sw) && cli->state == MEALY_CLIENT_ACTIVE,
          "the client stays current after the short chunk");

    /* Mismatched chunk_count mid-assembly: chunk 0 declares 2 chunks, chunk 1 declares 3. The
       assembly must restart with the new count, not complete the old one with a foreign chunk. */
    uint32_t heldMismatch = cli->tick;
    unsigned char mismatch0[8 + MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
    memset(mismatch0, 0, sizeof mismatch0);
    CoreNetWriter m0 = CoreNetWriterBegin(mismatch0, sizeof mismatch0);
    CoreNetWriteU32(&m0, MEALY_MAGIC);
    CoreNetWriteU8(&m0, (uint8_t)MEALY_PROTOCOL);
    CoreNetWriteU8(&m0, MEALY_MSG_WORLD_DELTA_CHUNK);
    CoreNetWriteU16(&m0, 0u);
    CoreNetWriteU32(&m0, sw->tick + 5u);
    CoreNetWriteU32(&m0, heldMismatch);
    CoreNetWriteU16(&m0, 0u); /* chunk_index */
    CoreNetWriteU16(&m0, 2u); /* chunk_count */
    CoreNetWriteU16(&m0, (uint16_t)MEALY_CHUNK_PAYLOAD);
    unsigned char mismatch1[8 + MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
    memset(mismatch1, 0, sizeof mismatch1);
    CoreNetWriter m1 = CoreNetWriterBegin(mismatch1, sizeof mismatch1);
    CoreNetWriteU32(&m1, MEALY_MAGIC);
    CoreNetWriteU8(&m1, (uint8_t)MEALY_PROTOCOL);
    CoreNetWriteU8(&m1, MEALY_MSG_WORLD_DELTA_CHUNK);
    CoreNetWriteU16(&m1, 0u);
    CoreNetWriteU32(&m1, sw->tick + 5u);
    CoreNetWriteU32(&m1, heldMismatch);
    CoreNetWriteU16(&m1, 1u); /* chunk_index */
    CoreNetWriteU16(&m1, 3u); /* chunk_count disagrees with chunk 0 */
    CoreNetWriteU16(&m1, (uint16_t)MEALY_CHUNK_PAYLOAD);
    CoreNetSend(&srv->ep, srv->actors[0].peer, 0, mismatch0, sizeof mismatch0, true);
    CoreNetSend(&srv->ep, srv->actors[0].peer, 0, mismatch1, sizeof mismatch1, true);
    Pump(srv, cli, 2);
    Check(cli->asm_.count == 3u, "a chunk whose count disagrees restarts the assembly");
    Check(cli->tick == heldMismatch, "the mismatched assembly never applies");
    Pump(srv, cli, 60);
    Check(NearCurrent(cli, sw) && cli->state == MEALY_CLIENT_ACTIVE,
          "a later complete delta supersedes the mismatched one");

    /* A duplicate WELCOME on a live client must not reset its state back to BUILDING, and must
       never re-key player_id or seed: this one carries hostile values for both. */
    unsigned char welcome[8 + 15];
    CoreNetWriter ww = CoreNetWriterBegin(welcome, sizeof welcome);
    CoreNetWriteU32(&ww, MEALY_MAGIC);
    CoreNetWriteU8(&ww, (uint8_t)MEALY_PROTOCOL);
    CoreNetWriteU8(&ww, MEALY_MSG_WELCOME);
    CoreNetWriteU16(&ww, 0u);
    CoreNetWriteU8(&ww, MEALY_REFUSE_NONE);
    CoreNetWriteU16(&ww, 7u); /* hostile player id */
    CoreNetWriteU32(&ww, sw->tick);
    CoreNetWriteU32(&ww, 4321u); /* hostile seed, differs from the negotiated 1234 */
    CoreNetWriteU32(&ww, cli->schema_hash);
    CoreNetSend(&srv->ep, srv->actors[0].peer, 0, welcome, sizeof welcome, true);
    Pump(srv, cli, 4);
    Check(cli->state == MEALY_CLIENT_ACTIVE, "a duplicate WELCOME does not reset a live client");
    Check(cli->player_id == 0u && cli->seed == 1234u,
          "a duplicate WELCOME cannot re-key player_id or seed");
    Pump(srv, cli, 60);
    Check(cli->state == MEALY_CLIENT_ACTIVE && NearCurrent(cli, sw),
          "the client keeps replicating after the duplicate WELCOME");

    /* Eviction: the server runs >32 ticks ahead with no client ACKs; the acked base evicts and
       the fallback is a reliable zero-base FULL that re-syncs the client. */
    for (int i = 0; i < 70; i++)
        MealyNetStep(srv, 1.0 / 60.0);
    Check(sw->tick - cli->tick > 32u, "the client falls outside the 32-slot ring");
    Pump(srv, cli, 240);
    Check(cli->state == MEALY_CLIENT_ACTIVE && NearCurrent(cli, sw),
          "evicted-base fallback delivers a FULL that re-syncs the client");
    Check(trench_body_alive(&cw->bodies, b0), "the re-synced world still holds the original body");

    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Version gate: a mismatched game_version is refused and the client fails. */
    trench_world_init(sw);
    trench_world_init(cw);
    Check(MealyNetHost(srv, sw, &cfg, 0), "version-gate host opens");
    MealyConfig badcfg = cfg;
    badcfg.game_version = 8u;
    Check(MealyNetJoin(cli, cw, &badcfg, "127.0.0.1", MealyNetPort(srv)), "version-gate join connects");
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_FAILED, "a mismatched game_version refuses the join");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Schema gate: a client whose schema hash differs is refused at WELCOME. */
    Check(MealyNetHost(srv, sw, &cfg, 0), "schema-gate host opens");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", MealyNetPort(srv)), "schema-gate join connects");
    cli->schema_hash ^= 1u;
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_FAILED, "a mismatched schema_hash refuses the join");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Seed gate: a client that declares a different world_seed is refused at WELCOME. */
    Check(MealyNetHost(srv, sw, &cfg, 0), "seed-gate host opens");
    MealyConfig seedcfg = cfg;
    seedcfg.world_seed = 9999u;
    Check(MealyNetJoin(cli, cw, &seedcfg, "127.0.0.1", MealyNetPort(srv)), "seed-gate join connects");
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_FAILED, "a mismatched world_seed refuses the join");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

done:
    free(srv);
    free(cli);
    free(sw);
    free(cw);
}

static void MealyNetExtChecks(void)
{
    MealyNet *srv = calloc(1, sizeof *srv);
    MealyNet *cli = calloc(1, sizeof *cli);
    TrenchWorld *sw = calloc(1, sizeof *sw);
    TrenchWorld *cw = calloc(1, sizeof *cw);
    TrenchGameStateTable *sg = calloc(1, sizeof *sg);
    TrenchUnitTable *su = calloc(1, sizeof *su);
    TrenchGameStateTable *cg = calloc(1, sizeof *cg);
    TrenchUnitTable *cu = calloc(1, sizeof *cu);
    uint8_t *sg_ring = calloc(1, trench_ext_ring_bytes(&trench_game_state_vtable));
    uint8_t *su_ring = calloc(1, trench_ext_ring_bytes(&trench_unit_vtable));
    uint8_t *cg_ring = calloc(1, trench_ext_ring_bytes(&trench_game_state_vtable));
    uint8_t *cu_ring = calloc(1, trench_ext_ring_bytes(&trench_unit_vtable));
    Check(srv && cli && sw && cw && sg && su && cg && cu &&
              sg_ring && su_ring && cg_ring && cu_ring,
          "mealy_net ext allocs");
    if (!srv || !cli || !sw || !cw || !sg || !su || !cg || !cu ||
        !sg_ring || !su_ring || !cg_ring || !cu_ring)
        goto cleanup;

    trench_world_init(sw);
    trench_world_init(cw);
    Check(trench_world_register_table(sw, &trench_game_state_vtable, sg, sg_ring) &&
              trench_world_register_table(sw, &trench_unit_vtable, su, su_ring) &&
              trench_world_register_table(cw, &trench_game_state_vtable, cg, cg_ring) &&
              trench_world_register_table(cw, &trench_unit_vtable, cu, cu_ring),
          "custom extension tables register on both server and client");

    uint32_t b0 = trench_body_spawn(&sw->bodies);
    uint32_t g0 = trench_game_state_spawn(sg);
    sg->col_seed[trench_handle_slot(g0)] = 9001;
    sg->col_phase[trench_handle_slot(g0)] = 1;
    sg->col_active[trench_handle_slot(g0)] = true;
    sg->col_tint[trench_handle_slot(g0)] = (TrenchColor){12, 34, 56, 255};
    uint32_t u0 = trench_unit_spawn(su);
    su->col_owner[trench_handle_slot(u0)] = b0;
    su->col_pos_x[trench_handle_slot(u0)] = 2048;
    su->col_hp[trench_handle_slot(u0)] = 88;
    su->col_walk_phase[trench_handle_slot(u0)] = 3.5f;

    NetTestState st = {0};
    MealyConfig cfg = {.game_version = 7u, .world_seed = 42u, .user = &st, .step = NetTestStep};
    Check(MealyNetHost(srv, sw, &cfg, 0), "ext mealy_net host opens");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", MealyNetPort(srv)), "ext mealy_net join connects");
    Pump(srv, cli, 240);

    Check(cli->state == MEALY_CLIENT_ACTIVE, "ext handshake reaches ACTIVE");
    Check(cw->ext_count == 2u && cw->ext_tables[0].table == cg && cw->ext_tables[1].table == cu,
          "ClientApply preserves ext_tables pointers and ext_count");
    Check(trench_game_state_alive(cg, g0) && cg->col_seed[trench_handle_slot(g0)] == 9001 &&
              cg->col_active[trench_handle_slot(g0)] && cg->col_tint[trench_handle_slot(g0)].r == 12 &&
              trench_unit_alive(cu, u0) && cu->col_owner[trench_handle_slot(u0)] == b0 &&
              cu->col_pos_x[trench_handle_slot(u0)] == 2048 && cu->col_hp[trench_handle_slot(u0)] == 88 &&
              cu->col_walk_phase[trench_handle_slot(u0)] == 0.0f,
          "FULL snapshot replicates custom extension tables");

    /* DELTA replication of custom extension table mutations and spawns. */
    sg->col_phase[trench_handle_slot(g0)] = 3;
    su->col_hp[trench_handle_slot(u0)] = 55;
    uint32_t u1 = trench_unit_spawn(su);
    su->col_score[trench_handle_slot(u1)] = 321u;
    Pump(srv, cli, 20);
    Check(NearCurrent(cli, sw) &&
              cg->col_phase[trench_handle_slot(g0)] == 3 &&
              cu->col_hp[trench_handle_slot(u0)] == 55 &&
              trench_unit_alive(cu, u1) && cu->col_score[trench_handle_slot(u1)] == 321u,
          "DELTA snapshot replicates custom extension table mutations and spawns");

    /* Transactional rollback: ext #0 (game_state) decodes cleanly, ext #1 (unit) fails read_delta;
       neither live cg nor cw->tick may be mutated by the failed delta. */
    uint32_t held_tick = cli->tick;
    int32_t held_phase = cg->col_phase[trench_handle_slot(g0)];
    TrenchWorld *bad_w = calloc(1, sizeof *bad_w);
    TrenchGameStateTable *bad_g = calloc(1, sizeof *bad_g);
    TrenchUnitTable *bad_u = calloc(1, sizeof *bad_u);
    uint8_t *bad_g_ring = calloc(1, trench_ext_ring_bytes(&trench_game_state_vtable));
    uint8_t *bad_u_ring = calloc(1, trench_ext_ring_bytes(&trench_unit_vtable));
    if (bad_w && bad_g && bad_u && bad_g_ring && bad_u_ring)
    {
        trench_world_init(bad_w);
        trench_world_register_table(bad_w, &trench_game_state_vtable, bad_g, bad_g_ring);
        trench_world_register_table(bad_w, &trench_unit_vtable, bad_u, bad_u_ring);
        /* Build a delta from cli->ring at held_tick: mutate game_state (#0) and unit (#1),
           then truncate inside unit (#1) so game_state decodes cleanly and unit fails. */
        memcpy(&bad_w->bodies, &cw->bodies, sizeof cw->bodies);
        memcpy(&bad_w->renderables, &cw->renderables, sizeof cw->renderables);
        memcpy(&bad_w->iso_actors, &cw->iso_actors, sizeof cw->iso_actors);
        memcpy(bad_g, cg, sizeof *bad_g);
        memcpy(bad_u, cu, sizeof *bad_u);
        bad_w->tick = held_tick + 1u;
        bad_g->col_phase[trench_handle_slot(g0)] = 999;
        uint8_t full_blob[16384];
        size_t full_bytes = 0u;
        bool wrote_g_only = false;
        /* Measure byte offset after ext #0 by first writing with unchanged unit, then mutating unit. */
        TrenchBitWriter bw_hdr;
        trench_bw_init(&bw_hdr, full_blob, sizeof full_blob);
        trench_bw_put_bits(&bw_hdr, bad_w->tick, 32u);
        const TrenchWorldSnapshot *base_snap = &cli->ring.slots[held_tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u)];
        const void *base_g = cg_ring + (size_t)(held_tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u)) * trench_game_state_vtable.byte_size;
        wrote_g_only = trench_body_write_delta(&base_snap->bodies, &bad_w->bodies, &bw_hdr) &&
                       trench_renderable_write_delta(&base_snap->renderables, &bad_w->renderables, &bw_hdr) &&
                       trench_iso_actor_write_delta(&base_snap->iso_actors, &bad_w->iso_actors, &bw_hdr) &&
                       trench_game_state_write_delta(base_g, bad_g, &bw_hdr);
        if (wrote_g_only)
            trench_bw_put_bits(&bw_hdr, UINT64_C(1), 1u); /* start unit block_changed=1, omit its masks so unit read_delta fails */
        size_t trunc_bytes = trench_bw_bytes_written(&bw_hdr);
        if (wrote_g_only && !bw_hdr.overflow && trunc_bytes > 0u && trunc_bytes <= MEALY_CHUNK_PAYLOAD)
        {
            unsigned char pkt[8 + MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
            CoreNetWriter pw = CoreNetWriterBegin(pkt, sizeof pkt);
            CoreNetWriteU32(&pw, MEALY_MAGIC);
            CoreNetWriteU8(&pw, (uint8_t)MEALY_PROTOCOL);
            CoreNetWriteU8(&pw, MEALY_MSG_WORLD_DELTA_CHUNK);
            CoreNetWriteU16(&pw, 0u);
            CoreNetWriteU32(&pw, bad_w->tick);
            CoreNetWriteU32(&pw, held_tick);
            CoreNetWriteU16(&pw, 0u);
            CoreNetWriteU16(&pw, 1u);
            CoreNetWriteU16(&pw, (uint16_t)trunc_bytes);
            memcpy(pkt + 8 + MEALY_CHUNK_HEADER, full_blob, trunc_bytes);
            CoreNetSend(&srv->ep, srv->actors[0].peer, 0, pkt, 8 + MEALY_CHUNK_HEADER + trunc_bytes, true);
            CoreNetFlush(&srv->ep);
            for (int k = 0; k < 4; ++k)
                MealyNetStep(cli, 1.0 / 60.0);
            Check(cli->tick == held_tick && cg->col_phase[trench_handle_slot(g0)] == held_phase,
                  "ClientApply rolls back ext #0 when ext #1 read_delta fails");
        }
        (void)full_bytes;
    }
    free(bad_w); free(bad_g); free(bad_u); free(bad_g_ring); free(bad_u_ring);
    Pump(srv, cli, 30);
    Check(cli->state == MEALY_CLIENT_ACTIVE && NearCurrent(cli, sw),
          "client recovers cleanly after partial ext delta rollback");

    /* Eviction fallback (> 32 ticks without ACK) -> FULL re-sync of custom extension tables. */
    for (int i = 0; i < 70; i++)
        MealyNetStep(srv, 1.0 / 60.0);
    su->col_hp[trench_handle_slot(u1)] = 11;
    Check(trench_unit_destroy(su, u0), "server destroys u0 while client lags");
    Pump(srv, cli, 240);
    Check(cli->state == MEALY_CLIENT_ACTIVE && NearCurrent(cli, sw) &&
              cw->ext_count == 2u && !trench_unit_alive(cu, u0) &&
              trench_unit_alive(cu, u1) && cu->col_hp[trench_handle_slot(u1)] == 11,
          "eviction FULL fallback re-syncs custom extension tables");

    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Schema hash mismatch: client missing an extension table registered on server is refused. */
    trench_world_init(cw);
    Check(MealyNetHost(srv, sw, &cfg, 0), "ext schema mismatch host opens");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", MealyNetPort(srv)), "ext schema mismatch join connects");
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_FAILED,
          "client missing server's registered extension table is refused by schema_hash");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Schema hash mismatch when server has ring_and_scratch_buf != NULL and client passes NULL. */
    trench_world_init(cw);
    Check(trench_world_register_table(cw, &trench_game_state_vtable, cg, NULL) &&
              trench_world_register_table(cw, &trench_unit_vtable, cu, NULL),
          "client registers ext tables with NULL ring_and_scratch_buf");
    Check(MealyNetHost(srv, sw, &cfg, 0), "ring-flag mismatch host opens");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", MealyNetPort(srv)), "ring-flag mismatch join connects");
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_FAILED,
          "client with NULL ext ring_buf is refused by schema_hash when server replicates ext");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

    /* Both sides pass ring_and_scratch_buf == NULL: SendFull/ClientApply guard NULL safely. */
    trench_world_init(sw);
    trench_world_init(cw);
    uint32_t b_null = trench_body_spawn(&sw->bodies);
    sw->bodies.col_pos_x[trench_handle_slot(b_null)] = 1024;
    Check(trench_world_register_table(sw, &trench_unit_vtable, su, NULL) &&
              trench_world_register_table(cw, &trench_unit_vtable, cu, NULL),
          "both sides register ext table with NULL ring_and_scratch_buf");
    Check(MealyNetHost(srv, sw, &cfg, 0), "NULL-ring host opens");
    Check(MealyNetJoin(cli, cw, &cfg, "127.0.0.1", MealyNetPort(srv)), "NULL-ring join connects");
    Pump(srv, cli, 120);
    Check(cli->state == MEALY_CLIENT_ACTIVE && NearCurrent(cli, sw) &&
              trench_body_alive(&cw->bodies, b_null),
          "SendFull and ClientApply guard NULL ext ring_and_scratch_buf without crashing");
    MealyNetLeave(cli);
    MealyNetLeave(srv);

cleanup:
    free(srv);
    free(cli);
    free(sw);
    free(cw);
    free(sg);
    free(su);
    free(cg);
    free(cu);
    free(sg_ring);
    free(su_ring);
    free(cg_ring);
    free(cu_ring);
}

static void TrenchGenSchemaHazardChecks(void)
{
    const char *gen_bin = "tools/trench-gen/.lake/build/bin/trench_gen";
    if (access(gen_bin, X_OK) != 0)
        return;

    const char *hazard_scm = "/tmp/trench_w7a_hazard.schema.scm";
    const char *bad_id_scm = "/tmp/trench_w7a_bad_id.schema.scm";
    const char *bad_cap_scm = "/tmp/trench_w7a_bad_cap.schema.scm";
    const char *out_h = "/tmp/trench_w7a_hazard_out.h";
    const char *out_c = "/tmp/trench_w7a_hazard_out.c";

    FILE *f = fopen(hazard_scm, "w");
    if (f)
    {
        fputs("(kind \"k\" 4 64 (\"x\" i32 #t))\n"
              "(stratum \"bad\"\n"
              "  (kernel \"k1\" (reads (\"k\" \"x\")) (writes (\"k\" \"x\")))\n"
              "  (kernel \"k2\" (reads (\"k\" \"x\")) (writes)))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, hazard_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects stratum read/write hazard");
        remove(hazard_scm);
    }

    f = fopen(bad_id_scm, "w");
    if (f)
    {
        fputs("(kind \"bad_id\" 3 64 (\"x\" i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, bad_id_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects kindId < 4");
        remove(bad_id_scm);
    }

    f = fopen(bad_cap_scm, "w");
    if (f)
    {
        fputs("(kind \"bad_cap\" 4 65 (\"x\" i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, bad_cap_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects non-multiple-of-64 capacity");
        remove(bad_cap_scm);
    }
    const char *good_scm = "/tmp/trench_w8_edge_good.schema.scm";
    const char *dup_field_scm = "/tmp/trench_w8_dup_field.schema.scm";
    const char *dup_kind_scm = "/tmp/trench_w8_dup_kind.schema.scm";
    const char *high_id_scm = "/tmp/trench_w8_high_id.schema.scm";
    const char *bad_ident_scm = "/tmp/trench_w8_bad_ident.schema.scm";

    /* Edge-case valid schema: comments, negative default "-1", all field types, bool #f, field named "field". */
    f = fopen(good_scm, "w");
    if (f)
    {
        fputs("; leading comment\n"
              "(kind \"edge_case\" 4 64\n"
              "  (\"neg\"   i32  #t \"-1\")\n"
              "  (\"flag\"  bool #t #f)\n"
              "  (\"v2\"    vec2 #t)\n"
              "  (\"v3\"    vec3 #t)\n"
              "  (\"q\"     quat #t)\n"
              "  (\"col\"   color #t)\n"
              "  (\"qpos\"  q10  #t \"-256\")\n"
              "  (\"ref\"   (handle \"body\") #t)\n"
              "  (field   i32  #f \"7\")\n"
              "  (field   i32  i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, good_scm, out_h, out_c);
        Check(system(cmd) == 0,
              "trench-gen --schema accepts comments, negative defaults, all types, bool #f, and literal field name");
        remove(good_scm);
    }

    f = fopen(dup_field_scm, "w");
    if (f)
    {
        fputs("(kind \"k\" 4 64 (\"x\" i32 #t) (\"x\" f32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, dup_field_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects duplicate field names within a kind");
        remove(dup_field_scm);
    }

    f = fopen(dup_kind_scm, "w");
    if (f)
    {
        fputs("(kind \"k\" 4 64 (\"x\" i32 #t))\n(kind \"k\" 5 64 (\"y\" i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, dup_kind_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects duplicate kind names");
        remove(dup_kind_scm);
    }

    f = fopen(high_id_scm, "w");
    if (f)
    {
        fputs("(kind \"high_id\" 256 64 (\"x\" i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, high_id_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects kindId > 255");
        remove(high_id_scm);
    }

    f = fopen(bad_ident_scm, "w");
    if (f)
    {
        fputs("(kind \"1bad\" 4 64 (\"x\" i32 #t))\n", f);
        fclose(f);
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s --schema %s --header-out %s --source-out %s >/dev/null 2>&1",
                 gen_bin, bad_ident_scm, out_h, out_c);
        Check(system(cmd) != 0, "trench-gen --schema rejects invalid C identifier name");
        remove(bad_ident_scm);
    }

    remove(out_h);
    remove(out_c);
}

static void DummySaveHandler(TrenchRowCtx *ctx, uint32_t self_handle, uint32_t slot)
{
    (void)ctx;
    (void)self_handle;
    (void)slot;
}

static void WorldSaveLoadChecks(void)
{
    TrenchWorld *sw = calloc(1, sizeof *sw);
    TrenchWorld *lw = calloc(1, sizeof *lw);
    TrenchGameStateTable *sg = calloc(1, sizeof *sg);
    TrenchGameStateTable *lg = calloc(1, sizeof *lg);
    TrenchUnitTable *su = calloc(1, sizeof *su);
    TrenchUnitTable *lu = calloc(1, sizeof *lu);
    Check(sw && lw && sg && lg && su && lu, "save/load test allocs");
    if (!sw || !lw || !sg || !lg || !su || !lu)
        goto cleanup;

    trench_world_init(sw);
    trench_world_init(lw);
    /* Register ext tables with ring_and_scratch_buf == NULL (offline single-player mode). */
    Check(trench_world_register_table(sw, &trench_game_state_vtable, sg, NULL) &&
              trench_world_register_table(sw, &trench_unit_vtable, su, NULL) &&
              trench_world_register_table(lw, &trench_game_state_vtable, lg, NULL) &&
              trench_world_register_table(lw, &trench_unit_vtable, lu, NULL),
          "save/load registers ext tables with NULL ring_and_scratch_buf");

    sw->tick = 42u;
    uint32_t p = trench_body_spawn(&sw->bodies);
    uint32_t pslot = trench_handle_slot(p);
    sw->bodies.col_prev_x[pslot] = 123;
    sw->bodies.col_prev_y[pslot] = 456;
    sw->bodies.col_prev_z[pslot] = -789;
    sw->bodies.col_pos_x[pslot] = 1024;
    sw->bodies.col_pos_y[pslot] = 2048;
    sw->bodies.col_pos_z[pslot] = -512;
    sw->bodies.col_vel_x[pslot] = 64;
    sw->bodies.col_vel_y[pslot] = -32;
    sw->bodies.col_vel_z[pslot] = 16;
    sw->bodies.col_yaw[pslot] = 1.25f;
    sw->bodies.col_flags[pslot] = 7u;

    uint32_t c = trench_body_spawn(&sw->bodies);
    uint32_t cslot = trench_handle_slot(c);
    sw->bodies.col_parent[cslot] = p;
    sw->bodies.col_pos_x[cslot] = 256;
    sw->bodies.col_pos_y[cslot] = 512;
    sw->bodies.col_pos_z[cslot] = 128;
    sw->bodies.col_flags[cslot] = 9u;

    uint32_t r = trench_renderable_spawn(&sw->renderables);
    uint32_t rslot = trench_handle_slot(r);
    sw->renderables.col_body[rslot] = c;
    sw->renderables.col_mesh_id[rslot] = 3u;
    sw->renderables.col_texture_id[rslot] = 4u;
    sw->renderables.col_shader_id[rslot] = 2u;
    sw->renderables.col_tint[rslot] = (TrenchColor){10u, 20u, 30u, 200u};
    sw->renderables.col_visible[rslot] = true;

    uint32_t a = trench_iso_actor_spawn(&sw->iso_actors);
    uint32_t aslot = trench_handle_slot(a);
    sw->iso_actors.col_parent[aslot] = p;
    sw->iso_actors.col_hex_q[aslot] = -3;
    sw->iso_actors.col_hex_r[aslot] = 5;
    sw->iso_actors.col_elevation[aslot] = 1024;
    sw->iso_actors.col_facing[aslot] = 2;
    sw->iso_actors.col_anim_clip[aslot] = 4u;
    sw->iso_actors.col_anim_frame[aslot] = 11u;

    uint32_t g0 = trench_game_state_spawn(sg);
    uint32_t gslot = trench_handle_slot(g0);
    sg->col_seed[gslot] = 777;
    sg->col_phase[gslot] = 2;
    sg->col_phase_t[gslot] = 0.75f;
    sg->col_active[gslot] = true;
    sg->col_tint[gslot] = (TrenchColor){9u, 8u, 7u, 255u};

    uint32_t u0 = trench_unit_spawn(su);
    uint32_t uslot = trench_handle_slot(u0);
    su->col_owner[uslot] = c;
    su->col_pos_x[uslot] = 1280;
    su->col_hp[uslot] = 85;
    su->col_score[uslot] = 450u;
    su->col_speed[uslot] = 3.5f;
    su->col_dead[uslot] = false;

    const char *save_path = "/tmp/trench_w9_save.twld";
    Check(trench_world_save_file(sw, save_path), "trench_world_save_file writes TWLD snapshot");

    /* Seed dirty state and handler pointers on lw before loading. */
    int sentinel = 0x1234;
    lw->body_handler = DummySaveHandler;
    lw->handler_user = &sentinel;
    lw->tick = 999u;
    lw->cmd_count = 3u;
    lw->fx_count = 2u;
    lw->inbox_mask[0] = UINT64_C(1);
    lw->fired_mask[0] = UINT64_C(1);
    (void)trench_body_spawn(&lw->bodies);
    uint32_t dirty_u = trench_unit_spawn(lu);
    lu->col_hp[trench_handle_slot(dirty_u)] = 123;

    Check(trench_world_load_file(lw, save_path), "trench_world_load_file restores TWLD snapshot");
    Check(lw->tick == 42u && lw->body_handler == DummySaveHandler && lw->handler_user == &sentinel &&
              lw->ext_count == 2u && lw->ext_tables[0].table == lg && lw->ext_tables[1].table == lu,
          "load preserves handler/user/ext bindings and restores tick");
    Check(lw->cmd_count == 0u && lw->fx_count == 0u &&
              lw->inbox_mask[0] == UINT64_C(0) && lw->fired_mask[0] == UINT64_C(0),
          "load clears transient command/fx queues and wake masks");
    Check(trench_body_alive(&lw->bodies, p) && trench_body_alive(&lw->bodies, c) &&
              lw->bodies.col_parent[cslot] == p &&
              lw->bodies.col_pos_x[pslot] == 1024 && lw->bodies.col_pos_y[pslot] == 2048 &&
              lw->bodies.col_pos_z[pslot] == -512 &&
              lw->bodies.col_prev_x[pslot] == 1024 && lw->bodies.col_prev_y[pslot] == 2048 &&
              lw->bodies.col_prev_z[pslot] == -512 &&
              lw->bodies.col_vel_x[pslot] == 64 &&
              lw->bodies.col_vel_y[pslot] == -32 && lw->bodies.col_vel_z[pslot] == 16 &&
              lw->bodies.col_yaw[pslot] == 1.25f && lw->bodies.col_flags[pslot] == 7u &&
              lw->bodies.col_flags[cslot] == 9u &&
              lw->depth[cslot] == 1u &&
              lw->world_x[cslot] == 1280 && lw->world_y[cslot] == 2560 && lw->world_z[cslot] == -384,
          "load restores parent-child hierarchy, velocities/yaw/flags, and propagates world_{x,y,z}");
    Check(trench_renderable_alive(&lw->renderables, r) &&
              lw->renderables.col_body[rslot] == c && lw->renderables.col_mesh_id[rslot] == 3u &&
              lw->renderables.col_texture_id[rslot] == 4u && lw->renderables.col_shader_id[rslot] == 2u &&
              lw->renderables.col_tint[rslot].r == 10u && lw->renderables.col_visible[rslot],
          "load restores renderables");
    Check(trench_iso_actor_alive(&lw->iso_actors, a) &&
              lw->iso_actors.col_parent[aslot] == p && lw->iso_actors.col_hex_q[aslot] == -3 &&
              lw->iso_actors.col_hex_r[aslot] == 5 && lw->iso_actors.col_elevation[aslot] == 1024 &&
              lw->iso_actors.col_facing[aslot] == 2 && lw->iso_actors.col_anim_clip[aslot] == 4u &&
              lw->iso_actors.col_anim_frame[aslot] == 11u,
          "load restores iso_actors");
    Check(trench_game_state_alive(lg, g0) && lg->col_seed[gslot] == 777 &&
              lg->col_phase[gslot] == 2 && lg->col_phase_t[gslot] == 0.75f &&
              lg->col_active[gslot] && lg->col_tint[gslot].r == 9u &&
              trench_unit_alive(lu, u0) && lu->col_owner[uslot] == c &&
              lu->col_pos_x[uslot] == 1280 && lu->col_hp[uslot] == 85 &&
              lu->col_score[uslot] == 450u && lu->col_speed[uslot] == 3.5f && !lu->col_dead[uslot],
          "load restores custom extension tables registered without ring buffers");

    /* Transactional rejection checks: truncated file, bad magic, schema_hash mismatch. */
    size_t raw_len = 0u;
    unsigned char *raw = CoreReadData(save_path, &raw_len);
    Check(raw != NULL && raw_len > 16u, "read raw save bytes for tamper tests");
    if (raw != NULL && raw_len > 16u)
    {
        lw->tick = 55u;
        lu->col_hp[uslot] = 77;

        const char *trunc_path = "/tmp/trench_w9_trunc.twld";
        FILE *tf = fopen(trunc_path, "wb");
        if (tf)
        {
            fwrite(raw, 1u, raw_len / 2u, tf);
            fclose(tf);
            Check(!trench_world_load_file(lw, trunc_path) && lw->tick == 55u && lu->col_hp[uslot] == 77,
                  "load rejects truncated file and leaves live world unmodified");
            remove(trunc_path);
        }

        uint8_t *bad_magic = malloc(raw_len);
        uint8_t *bad_hash = malloc(raw_len);
        if (bad_magic && bad_hash)
        {
            memcpy(bad_magic, raw, raw_len);
            bad_magic[0] = (uint8_t)'X';
            Check(!trench_world_read_save(lw, bad_magic, raw_len) && lw->tick == 55u && lu->col_hp[uslot] == 77,
                  "read_save rejects wrong magic and leaves live world unmodified");

            memcpy(bad_hash, raw, raw_len);
            bad_hash[8] ^= 0xFFu;
            Check(!trench_world_read_save(lw, bad_hash, raw_len) && lw->tick == 55u && lu->col_hp[uslot] == 77,
                  "read_save rejects schema_hash mismatch and leaves live world unmodified");
        }
        free(bad_magic);
        free(bad_hash);

        TrenchWorld *empty_ext_w = calloc(1, sizeof *empty_ext_w);
        if (empty_ext_w)
        {
            trench_world_init(empty_ext_w);
            empty_ext_w->tick = 17u;
            Check(!trench_world_read_save(empty_ext_w, raw, raw_len) && empty_ext_w->tick == 17u,
                  "read_save rejects ext_count/schema mismatch on world without registered tables");
            free(empty_ext_w);
        }
        CoreFreeData(raw);
    }

    remove(save_path);

    /* Relative-path save/load compatibility between CoreAtomicBegin and CoreReadData. */
    const char *rel_path = "trench_w9_rel_test.twld";
    remove(rel_path);
    Check(trench_world_save_file(sw, rel_path), "trench_world_save_file supports relative paths");
    lw->tick = 0u;
    Check(trench_world_load_file(lw, rel_path) && lw->tick == 42u,
          "trench_world_load_file loads relative paths written by save_file");
    remove(rel_path);

cleanup:
    free(sw);
    free(lw);
    free(sg);
    free(lg);
    free(su);
    free(lu);
}

int main(void)
{
    CanvasHeadlessChecks();
    FileChecks();
    GridChecks();
    TransformChecks();
    NetClockChecks();
    TimerChecks();
    Collision2DChecks();
    RigChecks();
    HandleChecks();
    DrawKeyChecks();
    Q10Checks();
    DeltaAlgebraChecks();
    BitstreamChecks();
    ValidatorChecks();
    SchemaMetaChecks();
    BodyTableChecks();
    GameExtTableChecks();
    OtherKindChecks();
    MealyTickChecks();
    MealyHardeningChecks();
    MealyNetChecks();
    MealyNetExtChecks();
    TrenchGenSchemaHazardChecks();
    WorldSaveLoadChecks();
    BinAssetsChecks();
    if (failures)
    {
        printf("headless sim: %d FAILURES\n", failures);
        return 1;
    }
    printf("headless sim: PASS\n");
    return 0;
}