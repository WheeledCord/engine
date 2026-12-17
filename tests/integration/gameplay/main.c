/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "core/canvas.h"
#include "core/transform.h"
#include "core/camera2d.h"
#include "core/collision2d.h"
#include "core/input.h"
#include "gameplay/script/script_mealy.h"
#include "tests/headless_sim/game_ext_gen.h"
#include "tests/headless_sim/game_ext_gen.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Test
{
    int failures;
} Test;

static void Check(Test *test, bool condition, const char *message)
{
    printf("%s: %s\n", message, condition ? "PASS" : "FAIL");
    if (!condition)
        test->failures++;
}

static void InputChecks(Test *test)
{
    EngineInput frame = {0}, pending = {0};
    frame.down[KEY_W] = frame.pressed[KEY_W] = true;
    frame.mouseDelta = (Vector2){2, 3};
    EngineInputRoute(&pending, &frame, (EngineInputCapture){0});
    frame.pressed[KEY_W] = false;
    EngineInputRoute(&pending, &frame, (EngineInputCapture){0});
    Check(test, pending.pressed[KEY_W] && pending.mouseDelta.x == 4, "input survives frames with no update");
    EngineInputDrain(&pending);
    Check(test, pending.down[KEY_W] && !pending.pressed[KEY_W] && pending.mouseDelta.x == 0,
          "first update drains edges and deltas, keeps held input");
    frame.pressed[KEY_W] = true;
    EngineInputRoute(&pending, &frame, (EngineInputCapture){true, true});
    Check(test, !pending.down[KEY_W] && !pending.pressed[KEY_W] && pending.mouseDelta.x == 0,
          "UI capture filters current and accumulated gameplay input");
    const InputBinding bindings[] = {{INPUT_KEY, KEY_W}, {INPUT_KEY, KEY_UP}};
    InputAction action = {bindings, 2};
    frame = (EngineInput){0}; frame.down[KEY_W] = true;
    frame.down[KEY_UP] = frame.pressed[KEY_UP] = true;
    Check(test, InputActionRead(&frame, action).down && !InputActionRead(&frame, action).pressed,
          "alternate binding does not retrigger an already-held action");
    frame = (EngineInput){0}; frame.pressed[KEY_W] = frame.released[KEY_W] = true;
    InputActionState tap = InputActionRead(&frame, action);
    Check(test, tap.pressed && tap.released && !tap.down, "short action tap survives between updates");
}

static void TransformChecks(Test *test)
{
    Transform t = TransformIdentity();
    t.scale = (Vector3){2, 3, -4};
    TransformRotateWorld(&t, (Vector3){0, 1, 0}, PI / 2);
    TransformMoveLocal(&t, (Vector3){0, 0, 5}); // forward is +Z
    Check(test, Vector3Distance(t.translation, (Vector3){5, 0, 0}) < 1e-5f,
          "local forward follows rotation without scaling movement speed");
    TransformMoveWorld(&t, (Vector3){0, 0, 2});
    Vector3 point = {1, 2, 3}, world = TransformPoint(t, point), local = {0};
    Check(test, TransformInversePoint(t, world, &local) && Vector3Distance(local, point) < 1e-5f &&
                Vector3Distance(world, Vector3Transform(point, TransformMatrix(t))) < 1e-5f,
          "3D point conversion and draw matrix agree with nonuniform mirrored scale");
    t.scale.x = 0; local = point;
    Check(test, !TransformInversePoint(t, world, &local) && Vector3Equals(local, point),
          "singular transform rejects inverse without writing output");
    Check(test, TransformLookAt(&t, Vector3Add(t.translation, (Vector3){2, 1, -3}), (Vector3){0, 1, 0}) &&
                Vector3Distance(TransformForward(t), Vector3Normalize((Vector3){2, 1, -3})) < 1e-5f,
          "look-at points the forward axis at the target");
    Quaternion previous = t.rotation;
    Check(test, !TransformLookAt(&t, t.translation, (Vector3){0, 1, 0}) && QuaternionEquals(previous, t.rotation),
          "coincident look target preserves orientation");
    Transform a = TransformIdentity(), b = TransformIdentity();
    TransformRotateWorld(&a, (Vector3){0, 1, 0}, PI / 2); b = a;
    TransformRotateLocal(&a, (Vector3){1, 0, 0}, PI / 2);
    TransformRotateWorld(&b, (Vector3){1, 0, 0}, PI / 2);
    Check(test, Vector3Distance(TransformForward(a), (Vector3){0, -1, 0}) < 1e-5f &&
                Vector3Distance(TransformForward(b), (Vector3){1, 0, 0}) < 1e-5f,
          "local and world rotation use their declared axes");
    Transform2D t2 = Transform2DIdentity();
    t2.scale = (Vector2){-2, 3};
    Transform2DRotate(&t2, PI / 2);
    Transform2DMoveLocal(&t2, (Vector2){5, 0});
    Vector2 p2 = {2, 3}, w2 = Transform2DPoint(t2, p2), back = {0};
    Check(test, Vector2Distance(t2.translation, (Vector2){0, 5}) < 1e-5f &&
                Transform2DInversePoint(t2, w2, &back) && Vector2Distance(back, p2) < 1e-5f &&
                Vector2Distance(w2, Vector2Transform(p2, Transform2DMatrix(t2))) < 1e-5f,
          "2D clockwise local motion, inverse and matrix agree");
    Check(test, Transform2DLookAt(&t2, Vector2Add(t2.translation, (Vector2){0, -2})) &&
                Vector2Distance(Transform2DDirection(t2, (Vector2){1, 0}), (Vector2){0, -1}) < 1e-5f,
          "2D look-at turns local positive X toward target");
    float angle = AngleMoveTowards(179 * DEG2RAD, -179 * DEG2RAD, DEG2RAD);
    Quaternion turn = QuaternionRotateTowards(QuaternionIdentity(), QuaternionFromAxisAngle((Vector3){0, 1, 0}, PI / 2), PI / 4);
    Check(test, fabsf(AngleDelta(angle, PI)) < 1e-5f && MoveTowards(0, 1, 2) == 1 &&
                fabsf(Vector3Angle((Vector3){0, 0, -1}, Vector3RotateByQuaternion((Vector3){0, 0, -1}, turn)) - PI / 4) < 1e-5f,
          "bounded movement and turning take shortest paths without overshoot");
}

static void QueryAndCameraChecks(Test *test)
{
    Collision2DWorld queries = {0};
    Collision2DShape circle = {COLLISION2D_CIRCLE, {4, 0}, {0, 0}, 1};
    Collision2DShape box = {COLLISION2D_AABB, {10, 0}, {2, 2}, 0};
    Collision2DFilter player = {1u, 2u};
    Collision2DFilter enemy = {2u, 1u};
    Collision2DHit hits[4] = {0};
    bool ready = Collision2DWorldInit(&queries, 4, 2) &&
                 Collision2DShouldCollide(player, enemy) &&
                 Collision2DOverlaps(circle, (Collision2DShape){COLLISION2D_AABB, {4, 0}, {1, 1}, 0});
    Collision2DHandle first = ready ? Collision2DWorldAdd(&queries, circle, enemy, (void *)"circle") : COLLISION2D_NULL;
    Collision2DHandle second = ready ? Collision2DWorldAdd(&queries, box, enemy, (void *)"box") : COLLISION2D_NULL;
    Collision2DHandle corner = ready ? Collision2DWorldAdd(&queries,
        (Collision2DShape){COLLISION2D_AABB, {10, 10}, {1, 1}, 0}, enemy, (void *)"corner") : COLLISION2D_NULL;
    Check(test, ready && first.index != UINT32_MAX && second.index != UINT32_MAX && corner.index != UINT32_MAX,
          "collision world accepts optional circle and AABB proxies");
    Check(test, Collision2DQueryCircle(&queries, (Vector2){4, 0}, 1, 2u, hits, 4) == 1 &&
                hits[0].handle.index == first.index && !Collision2DShouldCollide(player, (Collision2DFilter){2u, 0}),
          "collision queries use exact overlap and explicit layers and masks");
    Collision2DSweep sweep = {0};
    Check(test, Collision2DSweepCircle(&queries, (Vector2){0, 0}, .5f, (Vector2){12, 0}, 2u, &sweep) &&
                sweep.hit.handle.index == first.index && fabsf(sweep.fraction - .2083333f) < .001f && sweep.normal.x < -.9f,
          "circle sweep returns the nearest standard query hit");
    Check(test, Collision2DSweepCircle(&queries, (Vector2){6, 6}, .5f, (Vector2){6, 6}, 2u, &sweep) &&
                sweep.hit.handle.index == corner.index && fabsf(sweep.fraction - .4410744f) < .001f,
          "circle sweep handles rounded AABB corners without an early box hit");
    Check(test, Collision2DWorldSetShape(&queries, first, (Collision2DShape){COLLISION2D_CIRCLE, {30, 0}, {0, 0}, 1}) &&
                Collision2DQueryCircle(&queries, (Vector2){4, 0}, 1, 2u, hits, 4) == 0,
          "moving a proxy updates the lazily rebuilt spatial hash");
    Check(test, Collision2DWorldRemove(&queries, first) &&
                Collision2DQueryAabb(&queries, Collision2DAabbMake((Vector2){4, 0}, (Vector2){2, 2}), 2u, hits, 4) == 0,
          "collision removal rebuilds the spatial hash and invalidates handles");
    Collision2DWorldFree(&queries);

    CoreCamera2D camera = CoreCamera2DDefault();
    camera.zoom = 2;
    camera.bounds = (Rectangle){0, 0, 100, 100};
    camera.clampBounds = true;
    CoreCamera2DSetViewport(&camera, (Vector2){40, 20});
    CoreCamera2DFollow(&camera, (Vector2){-10, 120}, 1);
    Vector2 screen = CoreCamera2DWorldToScreen(&camera, 1, camera.position);
    Check(test, Vector2Distance(camera.position, (Vector2){10, 95}) < 1e-5f &&
                Vector2Distance(screen, (Vector2){20, 10}) < 1e-5f &&
                Vector2Distance(CoreCamera2DScreenToWorld(&camera, 1, screen), camera.position) < 1e-5f,
          "camera convention clamps bounds and round-trips world and screen space");
    camera.followRate = 3;
    CoreCamera2DFollow(&camera, (Vector2){50, 50}, 1.0f / 3.0f);
    Check(test, camera.position.x > camera.previous.x && camera.position.x < 50 &&
                CoreCamera2DInterpolated(&camera, .5f).x > camera.previous.x,
          "camera follow smoothing keeps interpolation opt-in and deterministic");
}

// ---- canvas scripting: auto-layout and pointer state from s7 over a bound TrenchCanvas ---------
static bool MealyCanvasIs(TrenchScriptMealy *sm, const char *expression, const char *expected)
{
    char *answer = NULL;
    bool ok = TrenchScriptMealyEval(sm, expression, &answer);
    bool same = ok && answer && !strcmp(answer, expected);
    if (!same)
        printf("  %s => %s (wanted %s)\n", expression, answer ? answer : "(error)", expected);
    free(answer);
    return same;
}

/* One full canvas frame: begin with the pointer at (120, 40), a padded column panel and an
   interactive button inside it, then the matching ends. */
static bool MealyCanvasFrame(TrenchScriptMealy *sm, bool down, bool pressed, bool released)
{
    char code[600];
    snprintf(code, sizeof code,
             "(canvas-begin! 640 480 120 40 %s %s %s)\n"
             "(canvas-box-begin! (canvas-id 'panel) 'axis 'column 'width 300 'height 200 'pad 10 'gap 8)\n"
             "(canvas-box-begin! (canvas-id 'hud-btn) 'width 200 'height 40 'z 5 'interactive #t)\n"
             "(canvas-box-end!)\n"
             "(canvas-box-end!)\n"
             "(canvas-end!)\n",
             down ? "#t" : "#f", pressed ? "#t" : "#f", released ? "#t" : "#f");
    return TrenchScriptMealyEval(sm, code, NULL);
}

static void MealyCanvasScriptChecks(Test *test)
{
    TrenchWorld *mw = calloc(1, sizeof *mw);
    Check(test, mw != NULL, "canvas script world alloc");
    if (!mw)
        return;
    trench_world_init(mw);
    TrenchScriptMealy *sm = TrenchScriptMealyOpen(mw);
    TrenchCanvas *canvas = CanvasCreate(64 * 1024);
    Check(test, sm != NULL && canvas != NULL, "canvas script open and canvas alloc");
    if (!sm || !canvas)
    {
        if (sm)
            TrenchScriptMealyClose(sm);
        if (canvas)
            CanvasDestroy(canvas);
        free(mw);
        return;
    }
    TrenchScriptMealyBindCanvas(sm, canvas);

    /* Press frame: the pointer at (120, 40) lands inside the button the script laid out. */
    Check(test, MealyCanvasFrame(sm, true, true, false), "canvas script press frame builds");
    CanvasRect panel = CanvasGetRect(canvas, CanvasHashStr("panel"));
    CanvasRect btn = CanvasGetRect(canvas, CanvasHashStr("hud-btn"));
    Check(test, panel.x == 0 && panel.y == 0 && panel.width == 300 && panel.height == 200 &&
                fabsf(btn.x - 10) < 0.01f && fabsf(btn.y - 10) < 0.01f &&
                fabsf(btn.width - 200) < 0.01f && fabsf(btn.height - 40) < 0.01f,
          "canvas script lays the button inside the padded panel");
    char *answer = NULL;
    bool ok = TrenchScriptMealyEval(sm, "(canvas-rect (canvas-id 'hud-btn))", &answer);
    Check(test, ok && answer && answer[0] != '\0', "canvas-rect answers for the button id");
    free(answer);
    Check(test, MealyCanvasIs(sm, "(canvas-hovered? (canvas-id 'hud-btn))", "#t"),
          "the script pointer hovers the button");
    Check(test, MealyCanvasIs(sm, "(canvas-active? (canvas-id 'hud-btn))", "#t"),
          "the script press activates the button");
    Check(test, MealyCanvasIs(sm, "(canvas-clicked? (canvas-id 'hud-btn))", "#f"),
          "no click before the release");

    /* Release frame at the same spot: clicked for exactly this frame. */
    Check(test, MealyCanvasFrame(sm, false, false, true), "canvas script release frame builds");
    Check(test, MealyCanvasIs(sm, "(canvas-clicked? (canvas-id 'hud-btn))", "#t"),
          "release inside clicks the button");
    Check(test, MealyCanvasIs(sm, "(canvas-active? (canvas-id 'hud-btn))", "#f"),
          "the release clears the active state");

    TrenchScriptMealyClose(sm);
    CanvasDestroy(canvas);
    free(mw);
}

/* Pass-2 script_mealy hardening: F1-F6, F8, F9 against a fresh world. */
static void ScriptMealyHardeningChecks(Test *test)
{
    TrenchWorld *mw = calloc(1, sizeof *mw);
    Check(test, mw != NULL, "mealy hardening world alloc");
    if (!mw)
        return;
    trench_world_init(mw);
    TrenchScriptMealy *sm = TrenchScriptMealyOpen(mw);
    Check(test, sm != NULL, "mealy hardening open");
    if (!sm)
    {
        free(mw);
        return;
    }
    bool ok = TrenchScriptMealyEval(
        sm,
        "(varlet (rootlet) 'a (body-spawn! 1024 0 0 1))\n"
        "(varlet (rootlet) 'b (body-spawn! 2048 0 0 2))\n"
        "(varlet (rootlet) 'tag-seen #f)\n"
        "(varlet (rootlet) 'dt-seen #f)\n"
        "(varlet (rootlet) 'input-seen #f)\n"
        "(varlet (rootlet) 'rot-seen #f)\n"
        "(varlet (rootlet) 'scale-seen #f)\n",
        NULL);
    Check(test, ok, "hardening setup eval");

    /* F1: NaN and Inf never reach a column. */
    ok = TrenchScriptMealyEval(sm, "(set! (a 'flags) (/ 0.0 0.0))", NULL);
    Check(test, !ok, "F1: NaN refused for a u32 field");
    ok = TrenchScriptMealyEval(sm, "(set! (a 'vel_x) (/ 0.0 0.0))", NULL);
    Check(test, !ok, "F1: NaN refused for an i32 field");
    ok = TrenchScriptMealyEval(sm, "(set! (a 'rot) (list 0.0 0.0 (/ 1.0 0.0) 1.0))", NULL);
    Check(test, !ok, "F1: infinity refused for a quat field");
    ok = TrenchScriptMealyEval(sm, "(set! (a 'scale) (list 1.0 (/ 0.0 0.0) 1.0))", NULL);
    Check(test, !ok, "F1: NaN refused for a vec3 field");

    /* 3D rot and scale on body outside Stratum 2. */
    ok = TrenchScriptMealyEval(
        sm,
        "(set! (a 'rot) '(0.0 0.0 0.7071068 0.7071068))\n"
        "(set! (a 'scale) '(2.0 3.0 4.0))\n",
        NULL);
    Check(test, ok &&
              fabsf(mw->bodies.col_rot[0].x - 0.0f) < 1e-6f &&
              fabsf(mw->bodies.col_rot[0].y - 0.0f) < 1e-6f &&
              fabsf(mw->bodies.col_rot[0].z - 0.7071068f) < 1e-6f &&
              fabsf(mw->bodies.col_rot[0].w - 0.7071068f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[0].x - 2.0f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[0].y - 3.0f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[0].z - 4.0f) < 1e-6f,
          "3D body 'rot and 'scale write outside Stratum 2");
    char *rot_scale_ans = NULL;
    ok = TrenchScriptMealyEval(
        sm,
        "(and (= (length (a 'rot)) 4) (= (length (a 'scale)) 3)\n"
        "     (< (abs (- (list-ref (a 'rot) 2) 0.7071068)) 1e-5)\n"
        "     (< (abs (- (list-ref (a 'rot) 3) 0.7071068)) 1e-5)\n"
        "     (= (list-ref (a 'scale) 0) 2.0)\n"
        "     (= (list-ref (a 'scale) 1) 3.0)\n"
        "     (= (list-ref (a 'scale) 2) 4.0))",
        &rot_scale_ans);
    Check(test, ok && rot_scale_ans && strcmp(rot_scale_ans, "#t") == 0,
          "3D body 'rot and 'scale read back outside Stratum 2");
    free(rot_scale_ans);

    /* F2: Q10 coordinates clamp at write time, not at step end. */
    ok = TrenchScriptMealyEval(sm, "(set! (a 'pos_x) 2147483647)", NULL);
    Check(test, ok && mw->bodies.col_pos_x[0] == 8388607,
          "F2: Q10 write clamps at the coordinate ceiling");

    /* F3: the instance pointer is an immutable constant. */
    ok = TrenchScriptMealyEval(sm, "(set! *trench-mealy-instance* #f)", NULL);
    Check(test, !ok, "F3: the instance binding is immutable");
    ok = TrenchScriptMealyEval(sm, "(world-tick)", NULL);
    Check(test, ok, "F3: the instance survives the rebinding attempt");

    /* F5: string field names resolve against the schema; unknowns are refused, not interned. */
    ok = TrenchScriptMealyEval(sm, "(set! (a \"pos_y\") 2048)", NULL);
    Check(test, ok && mw->bodies.col_pos_y[0] == 2048, "F5: a string field name writes the column");
    ok = TrenchScriptMealyEval(sm, "(a \"no_such_field_xyz\")", NULL);
    Check(test, !ok, "F5: an unknown string field is refused");

    /* F6: fx_type must fit the wire's 16 bits. */
    ok = TrenchScriptMealyEval(sm, "(emit-fx! 70000 0 0 0 1.0)", NULL);
    Check(test, !ok && mw->fx_count == 0, "F6: an out-of-range fx_type is refused");

    /* F8/F9: context accessors, self 'rot/'scale, and spawn commands inside stratum 2. */
    ok = TrenchScriptMealyEval(
        sm,
        "(define (on-body-tick self inbox fired)\n"
        "  (varlet (rootlet) 'dt-seen (ctx-dt-q10))\n"
        "  (varlet (rootlet) 'tag-seen (ctx-inbox-tag))\n"
        "  (varlet (rootlet) 'input-seen (if (> (ctx-input-count) 0) (ctx-input 0) #f))\n"
        "  (when inbox\n"
        "    (set! (self 'rot) '(0.0 0.0 0.7071068 0.7071068))\n"
        "    (set! (self 'scale) '(2.0 3.0 4.0))\n"
        "    (varlet (rootlet) 'rot-seen (self 'rot))\n"
        "    (varlet (rootlet) 'scale-seen (self 'scale))\n"
        "    (renderable-spawn! self 5 6 7)))\n",
        NULL);
    Check(test, ok, "F8/F9 handler defined");
    ok = TrenchScriptMealyEval(sm, "(send! b 777)", NULL);
    Check(test, ok, "send with tag queued");
    trench_world_step(mw, NULL, 0, 1024); /* commits the SEND */
    TrenchInputCmd in = {
        .tick = 2u,
        .player_id = 1u,
        .kind = 7u,
        .buttons = 5u,
        .axes = {100, -100, 42, -99}
    };
    trench_world_step(mw, &in, 1, 1024); /* b wakes with tag 777 and one input */
    char *answer = NULL;
    ok = TrenchScriptMealyEval(
        sm,
        "(and (= dt-seen 1024) (= tag-seen 777)\n"
        "     (list? input-seen) (= (length input-seen) 8)\n"
        "     (= (list-ref input-seen 0) 2)\n"
        "     (= (list-ref input-seen 1) 1)\n"
        "     (= (list-ref input-seen 2) 7)\n"
        "     (= (list-ref input-seen 3) 5)\n"
        "     (= (list-ref input-seen 4) 100)\n"
        "     (= (list-ref input-seen 5) -100)\n"
        "     (= (list-ref input-seen 6) 42)\n"
        "     (= (list-ref input-seen 7) -99))\n",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "F8: ctx-dt-q10, ctx-inbox-tag and 8-element ctx-input reach the handler");
    free(answer);
    answer = NULL;
    ok = TrenchScriptMealyEval(
        sm,
        "(and (list? rot-seen) (= (length rot-seen) 4)\n"
        "     (< (abs (- (list-ref rot-seen 2) 0.7071068)) 1e-5)\n"
        "     (< (abs (- (list-ref rot-seen 3) 0.7071068)) 1e-5)\n"
        "     (list? scale-seen) (= (length scale-seen) 3)\n"
        "     (= (list-ref scale-seen 0) 2.0)\n"
        "     (= (list-ref scale-seen 1) 3.0)\n"
        "     (= (list-ref scale-seen 2) 4.0))\n",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0 &&
              fabsf(mw->bodies.col_rot[1].z - 0.7071068f) < 1e-6f &&
              fabsf(mw->bodies.col_rot[1].w - 0.7071068f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[1].x - 2.0f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[1].y - 3.0f) < 1e-6f &&
              fabsf(mw->bodies.col_scale[1].z - 4.0f) < 1e-6f,
          "3D body (self 'rot) and (self 'scale) roundtrip inside Stratum 2");
    free(answer);
    answer = NULL;
    Check(test, mw->renderables.count == 1,
          "F9: stratum-2 renderable spawn command commits");
    Check(test, mw->renderables.col_mesh_id[0] == 5u && mw->renderables.col_texture_id[0] == 6u &&
              mw->renderables.col_shader_id[0] == 7u &&
              mw->renderables.col_body[0] == trench_handle_pack(1u, 1u),
          "F9: spawned renderable carries the command arguments");
    ok = TrenchScriptMealyEval(sm, "(eq? (length (world-bodies)) 2)", &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0, "F9: world-bodies enumerates live bodies");
    free(answer);
    answer = NULL;
    ok = TrenchScriptMealyEval(
        sm, "(and (not (ctx-dt-q10)) (not (ctx-inbox-tag)) (not (ctx-input-count)))", &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "F8: ctx accessors answer #f outside stratum 2");
    free(answer);
    answer = NULL;

    /* F4: a GC inside the handler call must not collect the protected arguments. */
    ok = TrenchScriptMealyEval(
        sm,
        "(define (on-body-tick self inbox fired)\n"
        "  (gc)\n"
        "  (set! (self 'flags) 42))\n"
        "(set! (a 'next_think_tick) (+ (world-tick) 1))\n",
        NULL);
    trench_world_step(mw, NULL, 0, 1024);
    Check(test, ok && mw->bodies.col_flags[0] == 42u,
          "F4: the handler survives a GC during the call");

    TrenchScriptMealyClose(sm);
    free(mw);
}

static void ExtTableScriptChecks(Test *test)
{
    TrenchWorld *mw = calloc(1, sizeof *mw);
    TrenchGameStateTable *gs = calloc(1, sizeof *gs);
    TrenchUnitTable *units = calloc(1, sizeof *units);
    TrenchProjectileTable *projs = calloc(1, sizeof *projs);
    Check(test, mw && gs && units && projs, "ext script test allocs");
    if (!mw || !gs || !units || !projs)
    {
        free(mw); free(gs); free(units); free(projs);
        return;
    }

    trench_world_init(mw);
    /* Register game_state & unit BEFORE Open (auto-synced), and projectile AFTER Open + SyncTables. */
    Check(test, trench_world_register_table(mw, &trench_game_state_vtable, gs, NULL) &&
                trench_world_register_table(mw, &trench_unit_vtable, units, NULL),
          "ext tables register before TrenchScriptMealyOpen");
    TrenchScriptMealy *sm = TrenchScriptMealyOpen(mw);
    Check(test, sm != NULL, "ext script mealy open");
    if (!sm)
    {
        free(mw); free(gs); free(units); free(projs);
        return;
    }
    Check(test, trench_world_register_table(mw, &trench_projectile_vtable, projs, NULL) &&
                TrenchScriptMealySyncTables(sm),
          "TrenchScriptMealySyncTables syncs tables registered after Open");

    bool ok = TrenchScriptMealyEval(
        sm,
        "(varlet (rootlet) 'b (body-spawn! 512 0 0 1))\n"
        "(varlet (rootlet) 'gs (ext-spawn! TRENCH_GAME_STATE_KIND_ID))\n"
        "(varlet (rootlet) 'u1 (ext-spawn! TRENCH_UNIT_KIND_ID))\n"
        "(varlet (rootlet) 'u2 (ext-spawn! TRENCH_UNIT_KIND_ID))\n"
        "(varlet (rootlet) 'p1 (ext-spawn! TRENCH_PROJECTILE_KIND_ID))\n"
        "(set! (gs 'seed) 1337)\n"
        "(set! (gs 'active) #t)\n"
        "(set! (gs 'tint) '(10 20 30 255))\n"
        "(set! (u1 'owner) b)\n"
        "(set! (u1 'pos_x) 2147483647)\n"
        "(set! (u1 'hp) 75)\n"
        "(set! (u1 'speed) 4.25)\n"
        "(set! (p1 'shooter) u1)\n"
        "(set! (p1 'active) #t)\n",
        NULL);
    Check(test, ok, "ext-spawn! and field writes succeed outside stratum 2");
    Check(test, gs->col_seed[0] == 1337 && gs->col_active[0] && gs->col_tint[0].r == 10 &&
                units->col_pos_x[0] == 8388607 && units->col_hp[0] == 75 &&
                projs->col_active[0] && projs->col_shooter[0] == trench_handle_pack(1u, 0u),
          "ext field writes land in C columns with Q10 clamp and cross-kind handles");

    char *answer = NULL;
    ok = TrenchScriptMealyEval(
        sm,
        "(and (ext-alive? u1) (handle-alive? u1)\n"
        "     (eq? (handle-kind gs) 'game_state)\n"
        "     (eq? (handle-kind u1) 'unit)\n"
        "     (eq? (handle-kind p1) 'projectile)\n"
        "     (= (gs 'seed) 1337)\n"
        "     (equal? (gs 'tint) '(10 20 30 255))\n"
        "     (= (u1 'hp) 75)\n"
        "     (equal? (p1 'shooter) u1)\n"
        "     (equal? (u1 'owner) b)\n"
        "     (= (length (world-ext-handles TRENCH_UNIT_KIND_ID)) 2)\n"
        "     (equal? (car (world-ext-handles TRENCH_UNIT_KIND_ID)) u1))",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "ext-alive?, handle-kind, field reads, and world-ext-handles work");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(sm, "(ext-destroy! u2)", NULL);
    Check(test, ok && units->count == 1u, "ext-destroy! destroys u2 outside stratum 2");
    ok = TrenchScriptMealyEval(sm, "(and (not (ext-alive? u2)) (= (length (world-ext-handles TRENCH_UNIT_KIND_ID)) 1))", &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "destroyed ext handle reports #f and drops from world-ext-handles");
    free(answer);
    answer = NULL;

    /* Stratum 2 isolation: reads on ext handles succeed, writes/spawns/destroys are refused. */
    ok = TrenchScriptMealyEval(
        sm,
        "(varlet (rootlet) 'read-hp-seen #f)\n"
        "(varlet (rootlet) 'read-alive-seen #f)\n"
        "(varlet (rootlet) 'read-list-len #f)\n"
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (varlet (rootlet) 'read-hp-seen (u1 'hp))\n"
        "  (varlet (rootlet) 'read-alive-seen (ext-alive? u1))\n"
        "  (varlet (rootlet) 'read-list-len (length (world-ext-handles TRENCH_UNIT_KIND_ID))))\n",
        NULL);
    Check(test, ok, "ext stratum 2 read handler defined");
    trench_world_step(mw, NULL, 0u, 1024u);
    ok = TrenchScriptMealyEval(
        sm, "(and (eq? read-hp-seen 75) (eq? read-alive-seen #t) (eq? read-list-len 1))", &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "ext reads (field, ext-alive?, world-ext-handles) are allowed in stratum 2");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(
        sm,
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (set! (u1 'hp) 999))\n",
        NULL);
    trench_world_step(mw, NULL, 0u, 1024u);
    Check(test, ok && units->col_hp[0] == 75,
          "stratum 2 refuses extension field mutation");

    ok = TrenchScriptMealyEval(
        sm,
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (ext-spawn! TRENCH_UNIT_KIND_ID))\n",
        NULL);
    trench_world_step(mw, NULL, 0u, 1024u);
    Check(test, ok && units->count == 1u,
          "stratum 2 refuses ext-spawn!");

    ok = TrenchScriptMealyEval(
        sm,
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (ext-destroy! u1))\n",
        NULL);
    trench_world_step(mw, NULL, 0u, 1024u);
    Check(test, ok && units->count == 1u,
          "stratum 2 refuses ext-destroy!");

    /* Scheme (world-save! path) and (world-load! path) round-trip + Stratum-2 isolation. */
#ifdef _WIN32
#define TEST_SAVE_PATH "trench_w9_scheme.twld"
#define TEST_STRATUM2_SAVE_PATH "trench_w9_scheme_s2.twld"
#define TEST_RELOAD_PATH "trench_w8_ext_reload.scm"
#else
#define TEST_SAVE_PATH "/tmp/trench_w9_scheme.twld"
#define TEST_STRATUM2_SAVE_PATH "/tmp/trench_w9_scheme_s2.twld"
#define TEST_RELOAD_PATH "/tmp/trench_w8_ext_reload.scm"
#endif
    const char *save_path = TEST_SAVE_PATH;
    const char *stratum2_save_path = TEST_STRATUM2_SAVE_PATH;
    remove(save_path);
    remove(stratum2_save_path);
    ok = TrenchScriptMealyEval(
        sm,
        "(world-save! \"" TEST_SAVE_PATH "\")",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "(world-save! path) succeeds outside stratum 2");
    free(answer);
    answer = NULL;

    uint32_t saved_tick = mw->tick;
    ok = TrenchScriptMealyEval(
        sm,
        "(begin\n"
        "  (set! (b 'pos_x) 9999)\n"
        "  (set! (u1 'hp) 1)\n"
        "  (ext-spawn! TRENCH_UNIT_KIND_ID)\n"
        "  (and (= (u1 'hp) 1) (= (length (world-ext-handles TRENCH_UNIT_KIND_ID)) 2)))",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "world mutated before (world-load! path)");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(
        sm,
        "(world-load! \"" TEST_SAVE_PATH "\")",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0,
          "(world-load! path) succeeds outside stratum 2");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(
        sm,
        "(and (= (b 'pos_x) 512)\n"
        "     (= (gs 'seed) 1337)\n"
        "     (= (u1 'hp) 75)\n"
        "     (equal? (p1 'shooter) u1)\n"
        "     (= (length (world-ext-handles TRENCH_UNIT_KIND_ID)) 1))",
        &answer);
    Check(test, ok && answer && strcmp(answer, "#t") == 0 && mw->tick == saved_tick,
          "(world-load! path) restores both body and ext rows and tick");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(
        sm,
        "(varlet (rootlet) 's2-load-ran #f)\n"
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (world-load! \"" TEST_SAVE_PATH "\")\n"
        "  (varlet (rootlet) 's2-load-ran #t))\n",
        NULL);
    trench_world_step(mw, NULL, 0u, 1024u);
    ok = TrenchScriptMealyEval(sm, "s2-load-ran", &answer);
    Check(test, ok && answer && strcmp(answer, "#f") == 0 && units->col_hp[0] == 75 && mw->tick == saved_tick + 1u,
          "stratum 2 refuses (world-load! path) with isolation error without corrupting tick");
    free(answer);
    answer = NULL;

    ok = TrenchScriptMealyEval(
        sm,
        "(varlet (rootlet) 's2-save-ran #f)\n"
        "(set! (b 'next_think_tick) (+ (world-tick) 1))\n"
        "(define (on-body-tick self inbox fired)\n"
        "  (world-save! \"" TEST_STRATUM2_SAVE_PATH "\")\n"
        "  (varlet (rootlet) 's2-save-ran #t))\n",
        NULL);
    trench_world_step(mw, NULL, 0u, 1024u);
    ok = TrenchScriptMealyEval(sm, "s2-save-ran", &answer);
    FILE *s2f = fopen(stratum2_save_path, "rb");
    Check(test, ok && answer && strcmp(answer, "#f") == 0 && s2f == NULL,
          "stratum 2 refuses (world-save! path) with isolation error");
    if (s2f)
        fclose(s2f);
    free(answer);
    answer = NULL;
    remove(save_path);
    remove(stratum2_save_path);

    /* SyncTables idempotency + Reload preserving TRENCH_<EXT>_KIND_ID constants. */
    Check(test, TrenchScriptMealySyncTables(sm) && TrenchScriptMealySyncTables(sm),
          "TrenchScriptMealySyncTables is idempotent across repeated calls");
    const char *reload_path = TEST_RELOAD_PATH;
#undef TEST_SAVE_PATH
#undef TEST_STRATUM2_SAVE_PATH
#undef TEST_RELOAD_PATH
    FILE *rf = fopen(reload_path, "w");
    Check(test, rf != NULL, "ext reload script fixture opens");
    if (rf)
    {
        fputs("(define ext-reloaded-count (length (world-ext-handles TRENCH_UNIT_KIND_ID)))\n"
              "(define ext-reloaded-id TRENCH_PROJECTILE_KIND_ID)\n", rf);
        fclose(rf);
        Check(test, TrenchScriptMealyReload(sm, reload_path), "TrenchScriptMealyReload succeeds");
        remove(reload_path);
        ok = TrenchScriptMealyEval(
            sm, "(and (= ext-reloaded-count 1) (= ext-reloaded-id 6))", &answer);
        Check(test, ok && answer && strcmp(answer, "#t") == 0,
              "TrenchScriptMealyReload preserves TRENCH_<EXT>_KIND_ID constants");
        free(answer);
        answer = NULL;
    }

    TrenchScriptMealyClose(sm);
    free(mw);
    free(gs);
    free(units);
    free(projs);
}

int main(void)
{
    Test test = {0};
    InputChecks(&test);
    TransformChecks(&test);
    QueryAndCameraChecks(&test);
    MealyCanvasScriptChecks(&test);
    {
        TrenchWorld *mw = calloc(1, sizeof *mw);
        Check(&test, mw != NULL, "mealy world alloc");
        if (mw)
        {
            trench_world_init(mw);
            TrenchScriptMealy *sm = TrenchScriptMealyOpen(mw);
            Check(&test, sm != NULL, "script mealy open");
            if (sm)
            {
                bool ok = TrenchScriptMealyEval(
                    sm,
                    "(varlet (rootlet) 'a (body-spawn! 1024 0 0 1))\n"
                    "(varlet (rootlet) 'b (body-spawn! 4096 0 0 2))\n"
                    "(set! (a 'next_think_tick) 1)\n"
                    "(define (on-body-tick self inbox fired)\n"
                    "  (set! (self 'vel_x) 512)\n"
                    "  (emit-fx! 7 1024 0 0 1.5)\n"
                    "  (send! b 99))\n",
                    NULL);
                Check(&test, ok, "script mealy setup eval");
                trench_world_step(mw, NULL, 0, 1024);
                Check(&test, mw->fx_count == 1 && mw->fx_queue[0].fx_type == 7, "stratum 2 emits fx");
                /* Now b has inbox; redefine handler to attempt forbidden cross-row mutation of a! */
                ok = TrenchScriptMealyEval(
                    sm,
                    "(define (on-body-tick self inbox fired)\n"
                    "  (set! (a 'pos_x) 999999))\n",
                    NULL);
                Check(&test, ok, "script mealy row-isolation handler defined");
                int32_t a_before = mw->bodies.col_pos_x[0] + 512; /* after stratum 1 vel_x=512 step */
                trench_world_step(mw, NULL, 0, 1024);
                Check(&test, mw->bodies.col_pos_x[0] == a_before,
                      "stratum 2 row isolation refuses cross-entity mutation");
                TrenchScriptMealyClose(sm);
            }
            free(mw);
        }
    }
    ScriptMealyHardeningChecks(&test);
    ExtTableScriptChecks(&test);
    printf("GAMEPLAY TEST failures=%d\n", test.failures);
    return test.failures ? 1 : 0;
}
