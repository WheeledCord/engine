/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "gameplay/entity.h"
#include "core/transform.h"
#include "core/camera2d.h"
#include "core/collision2d.h"
#include "gameplay/scene.h"
#include "gameplay/systems.h"
#include "gameplay/script/script.h"
#include "gameplay/script/script_mealy.h"
#include "gameplay/script/script_s7.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Counter
{
    int thinks;
    float period;
    char name[64];
} Counter;

typedef struct Test
{
    int failures;
    int systemUpdates;
} Test;

static void Check(Test *test, bool condition, const char *message)
{
    printf("%s: %s\n", message, condition ? "PASS" : "FAIL");
    if (!condition)
        test->failures++;
}

static const Counter counterDefaults = {.period = 1.0f};
static const EntityField counterFields[] = {
    ENTITY_FIELD(Counter, name, ENTITY_STRING),
    {.name = "period", .type = ENTITY_FLOAT, .offset = offsetof(Counter, period),
     .size = sizeof(float), .ranged = true, .minimum = 0.01, .maximum = 60}
};

static bool Spawn(EntityContext *entity)
{
    Counter *counter = entity->data;
    EntityThinkAfter(entity, counter->period);
    return true;
}

static void Think(EntityContext *entity)
{
    Counter *counter = entity->data;
    counter->thinks++;
    EntityThinkAfter(entity, counter->period);
}

static void SystemUpdate(void *context, GameplayWorld *world, double dt)
{
    Test *test = context;
    (void)dt;
    test->systemUpdates++;
    GameplayWorldStep(world);
}

static EntityHandle FindCounter(const GameplayWorld *world)
{
    for (size_t i = 0; i < world->maxEntities; i++)
    {
        EntityHandle entity = {(uint32_t)i, world->entities[i].generation};
        if (EntityAlive(world, entity) && !strcmp(EntityClassname(world, entity), "demo_counter"))
            return entity;
    }
    return ENTITY_NULL;
}

typedef struct Probe
{
    int value;
    Vector2 position;
    void *resource;
    double step, elapsed;
    bool sawKey;
} Probe;
static int destroyed;
static bool ProbeSpawn(EntityContext *e)
{
    Probe *p = e->data;
    p->resource = malloc(1);
    EntityThinkAfter(e, 0.3);
    return p->resource && p->value != 9;
}
static void ProbeDestroy(EntityContext *e)
{
    Probe *p = e->data;
    free(p->resource);
    destroyed++;
    EntityDestroy(e->world, e->entity); // Recursive destruction must not invoke us twice.
}
static void ProbeThink(EntityContext *e)
{
    Probe *p = e->data;
    p->step = e->dt;
    p->elapsed = e->elapsed;
    p->sawKey = e->input->down[KEY_W] && e->app != NULL;
    EntityThinkNext(e);
}
static void AuthoringChecks(Test *test)
{
    const Probe defaults = {.value = 1};
    const EntityField fields[] = {
        {.name = "value", .type = ENTITY_INT, .offset = offsetof(Probe, value),
         .size = sizeof(int), .ranged = true, .minimum = 0, .maximum = 9},
        ENTITY_FIELD(Probe, position, ENTITY_VECTOR2)
    };
    EntityClass type = {.classname = "probe", .size = sizeof(Probe), .defaults = &defaults,
        .fields = fields, .fieldCount = 2, .Spawn = ProbeSpawn, .Destroy = ProbeDestroy, .Think = ProbeThink};
    GameplayWorld world = {0};
    bool ok = GameplayWorldInit(&world, (GameplayWorldConfig){8, 0.1}) &&
              EntityRegister(&world, type);
    Check(test, ok, "authoring world setup");
    if (!ok) { GameplayWorldFree(&world); return; }
    world.context = test;
    EntityProperty props[] = {{"value", "7"}, {"position", "12 24"}};
    EntityHandle handle = EntitySpawnWith(&world, "probe", props, 2);
    Probe *p = EntityData(&world, handle);
    Check(test, p && p->value == 7 && p->position.y == 24, "properties override defaults before Spawn");
    if (p)
    {
        Check(test, !EntityKeyValue(&world, handle, "value", "10") && p->value == 7 &&
                    !EntityKeyValue(&world, handle, "position", "1 nan") && p->position.x == 12 &&
                    !EntityKeyValue(&world, handle, "unknown", "1"), "invalid properties reject without partial writes");
        Check(test, EntityKeyValue(&world, handle, "value", "5") && EntityKeyValueCount(&world, handle) == 2 &&
                    !strcmp(EntityKeyValueAt(&world, handle, 0)->value, "5"), "property edits update saved source values");
        GameplayWorldStep(&world);
        GameplayWorldStep(&world);
        EngineInput input = {0}; input.down[KEY_W] = true;
        GameplayWorldStepInput(&world, &input);
        Check(test, fabs(p->step - 0.1) < 1e-9 && fabs(p->elapsed - 0.3) < 1e-9 && p->sawKey,
              "Think receives step time, elapsed time, input and project context");
        GameplayWorldStep(&world);
        Check(test, fabs(p->elapsed - 0.1) < 1e-9 && !p->sawKey, "next-step scheduling and scoped input");
    }
    int before = destroyed;
    EntityProperty fail = {"value", "9"};
    EntityHandle failed = EntitySpawnWith(&world, "probe", &fail, 1);
    Check(test, !EntityAlive(&world, failed) && destroyed == before + 1, "failed Spawn cleans partial resources exactly once");
    Check(test, !EntityRegister(&world, (EntityClass){.classname = "late", .size = 1}),
          "registration cannot invalidate live class pointers");
    // Walking the world. Nothing could ask what was in it before, which is where an AI choosing a
    // target or a sweep over an area has to begin.
    {
        int seen = 0, probes = 0;
        for (EntityHandle at = EntityFirst(&world, NULL); EntityAlive(&world, at);
             at = EntityNext(&world, at, NULL))
            seen++;
        for (EntityHandle at = EntityFirst(&world, "probe"); EntityAlive(&world, at);
             at = EntityNext(&world, at, "probe"))
        {
            probes++;
            Check(test, !strcmp(EntityClassname(&world, at), "probe"), "a walk of one class finds only that class");
            break; // one report is enough; the count below is what proves the rest
        }
        Check(test, seen > 0 && probes > 0, "a walk of the world reaches what is living in it");
        Check(test, !EntityAlive(&world, EntityFirst(&world, "nothing-of-the-kind")),
              "a walk of a class nobody is stops at once");
        // Destroying as it goes: the walk carries on from where it was, not from a dead handle.
        int walked = 0;
        for (EntityHandle at = EntityFirst(&world, NULL); EntityAlive(&world, at);)
        {
            EntityHandle next = EntityNext(&world, at, NULL);
            EntityDestroy(&world, at);
            walked++;
            at = next;
        }
        Check(test, walked == seen, "a walk that destroys as it goes still reaches every one");
        Check(test, !EntityAlive(&world, EntityFirst(&world, NULL)), "a walk of an empty world finds nothing");
    }
    GameplayWorldClear(&world);
    Check(test, !EntityAlive(&world, handle), "world clear destroys remaining entities");
    GameplayWorldFree(&world);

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

// ---- scripting: packed handles, a robust eval, hot reload, deterministic symbol hashing --------
// A game call of its own, added before the frontend opens, to prove a wide integer reaches a
// SCRIPT_INT row without overflow.
SCRIPT_CALL(int_echo, "int-echo", SCRIPT_INT, "echo an integer back", (SCRIPT_NONE, SCRIPT_INT))
{
    return a[0];
}

static bool ScriptEvalIs(const char *expression, const char *expected)
{
    char *answer = NULL;
    bool ok = ScriptS7Eval(expression, &answer);
    bool same = ok && answer && !strcmp(answer, expected);
    if (!same)
        printf("  %s => %s (wanted %s)\n", expression, answer ? answer : "(error)", expected);
    free(answer);
    return same;
}

static bool WriteFile(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    fputs(text, f);
    fclose(f);
    return true;
}

static void ScriptChecks(Test *test)
{
    GameplayWorld world = {0};
    ScriptHost host;
    bool ok = GameplayWorldInit(&world, (GameplayWorldConfig){16, 0.1}) &&
              ScriptHostInit(&host, &world) &&
              ScriptAddBinding(&host, &int_echo_binding) && ScriptS7Open(&host);
    Check(test, ok, "the Scheme frontend opens with the binding table and a game call");
    if (!ok)
    {
        ScriptS7Close();
        ScriptHostFree(&host);
        GameplayWorldFree(&world);
        return;
    }

    // Zero-malloc handles: identity, equal?, and stale rejection by generation.
    Check(test, ScriptS7Eval("(define t1 (make 'timer 1.0))", NULL) &&
                ScriptEvalIs("(object? t1)", "#t") && ScriptEvalIs("(object-type t1)", "timer") &&
                ScriptEvalIs("(alive? t1)", "#t"),
          "a packed handle is an engine object, alive and of its type");
    Check(test, ScriptS7Eval("(define t2 t1)", NULL) && ScriptEvalIs("(equal? t1 t2)", "#t") &&
                ScriptS7Eval("(define t3 (make 'timer 2.0))", NULL) &&
                ScriptEvalIs("(equal? t1 t3)", "#f"),
          "the same handle is equal? to its alias, a different object is not");
    Check(test, ScriptEvalIs("(free! t1)", "#t") && ScriptEvalIs("(alive? t1)", "#f") &&
                ScriptEvalIs("(object? t1)", "#t") && !ScriptS7Eval("(t1 'wait)", NULL) &&
                ScriptEvalIs("(free! t1)", "#f"),
          "a freed handle is stale: refused by name, still a wrapper, and free! twice is #f");
    Check(test, ScriptS7Eval("(define t4 (make 'timer 3.0))", NULL) &&
                ScriptEvalIs("(equal? t1 t4)", "#f") && ScriptEvalIs("(alive? t1)", "#f") &&
                ScriptEvalIs("(alive? t4)", "#t"),
          "a reused slot is a new generation, not the old handle");

    // A robust eval: a trailing comment, several forms, and input longer than the old splice.
    Check(test, ScriptEvalIs("(+ 40 2) ; trailing comment", "42"),
          "a trailing comment with no newline reads");
    Check(test, ScriptEvalIs("(define zz 5) (+ zz 37)", "42"),
          "several forms evaluate in order in the game environment");
    {
        char longExpr[4096];
        int n = snprintf(longExpr, sizeof longExpr, "(+ 40 2) ; ");
        for (int i = n; i < 3000; i++)
            longExpr[i] = 'x';
        longExpr[3000] = '\0';
        Check(test, ScriptEvalIs(longExpr, "42"),
              "input longer than the old 1024-byte splice reads");
    }

    // An integer larger than INT32_MAX reaches a SCRIPT_INT call without overflow UB.
    Check(test, ScriptEvalIs("(int-echo 42)", "42") &&
                ScriptEvalIs("(int-echo #xff0000ff)", "-16776961"),
          "a wide hex integer reinterprets to its two's-complement int, not undefined overflow");

    // Hot reload: a redefined handler takes over while the entity's C state carries on.
    const char *reloadPath = "build/core/s7-reload.scm";
    bool declared = ScriptS7Eval(
        "(begin"
        " (define (r-spawn self) (self 'think-next!))"
        " (define (r-think self) (set! (self 'n) (+ (self 'n) 1)) (self 'think-next!))"
        " (define-entity \"reloader\" '((\"n\" \"int\"))"
        "   '((\"spawn\" \"r-spawn\") (\"think\" \"r-think\"))))",
        NULL);
    EntityHandle ent = EntitySpawn(&world, "reloader");
    ScriptEntity *body = EntityData(&world, ent);
    GameplayWorldStep(&world);
    Check(test, declared && body && body->slots[0].as.integer == 1,
          "reload setup: a scripted entity thinks once");
    bool wroteV2 = WriteFile(reloadPath,
        "(define (r-think self) (set! (self 'n) (+ (self 'n) 10)) (self 'think-next!))\n");
    bool reloaded = ScriptS7Reload(&host, reloadPath);
    GameplayWorldStep(&world);
    Check(test, wroteV2 && reloaded && body && body->slots[0].as.integer == 11,
          "a reload redefines the handler and the entity's state carries on");
    bool wroteBroken = WriteFile(reloadPath, "(+ 1 \"not-a-number\")\n");
    bool brokenReload = ScriptS7Reload(&host, reloadPath);
    GameplayWorldStep(&world);
    Check(test, wroteBroken && !brokenReload && body && body->slots[0].as.integer == 21,
          "a broken reload fails and keeps the previous handler and environment");
    remove(reloadPath);

    // Deterministic symbol hashing: a symbol-keyed table iterates in a fixed, name-derived order.
    Check(test, ScriptEvalIs(
        "(let ((h (make-hash-table 8)))"
        "  (for-each (lambda (k) (hash-table-set! h k 0)) '(alpha beta gamma delta epsilon zeta))"
        "  (let ((acc '()))"
        "    (for-each (lambda (e) (set! acc (cons (car e) acc))) h)"
        "    (reverse acc)))",
        "(zeta gamma epsilon beta delta alpha)"),
        "symbol hash tables iterate in a fixed, name-derived order");

    ScriptS7Close();
    ScriptHostFree(&host);
    GameplayWorldFree(&world);
}

int main(void)
{
    Test test = {0};
    GameplayWorld world = {0};
    GameplaySystems systems = {0};
    bool started = GameplayWorldInit(&world, (GameplayWorldConfig){8, 0.1}) &&
                   EntityRegister(&world, (EntityClass){.classname = "demo_counter", .size = sizeof(Counter),
                       .defaults = &counterDefaults, .fields = counterFields,
                       .fieldCount = sizeof counterFields / sizeof counterFields[0], .Spawn = Spawn, .Think = Think}) &&
                   GameplaySystemsAdd(&systems, (GameplaySystem){"world", &test, SystemUpdate, NULL, NULL}) &&
                   GameplaySceneLoad(&world, "tests/integration/gameplay/assets/demo.scene", true);
    Check(&test, started, "gameplay setup and scene load");
    if (started)
    {
        EntityHandle first = FindCounter(&world);
        Counter *counter = EntityData(&world, first);
        Check(&test,
              counter && !strcmp(counter->name, "scene counter") && fabsf(counter->period - 0.2f) < 0.001f,
              "classname KeyValue configures flat entity payload");

        EntityHandle stale = EntitySpawn(&world, "demo_counter");
        Check(&test, EntityDestroy(&world, stale) && !EntityAlive(&world, stale),
              "destroy invalidates generational handle");
        EntityHandle reused = EntitySpawn(&world, "demo_counter");
        Check(&test, reused.index == stale.index && reused.generation != stale.generation,
              "reused slot receives a new generation");
        EntityDestroy(&world, reused);

        for (int i = 0; i < 10; i++)
            GameplaySystemsUpdate(&systems, &world, 0.1);
        counter = EntityData(&world, first);
        Check(&test, test.systemUpdates == 10 && counter && counter->thinks == 5,
              "system registry advances due Think only when scheduled");

        Check(&test, GameplaySceneWrite(&world, "build/core/gameplay-roundtrip.scene"),
              "scene writer preserves source keyvalues");
        Check(&test, GameplaySceneLoad(&world, "build/core/gameplay-roundtrip.scene", true),
              "written scene reloads through classname registry");
    }
    GameplaySystemsFree(&systems);
    GameplayWorldFree(&world);
    AuthoringChecks(&test);
    TransformChecks(&test);
    QueryAndCameraChecks(&test);
    ScriptChecks(&test);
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
    printf("GAMEPLAY TEST failures=%d\n", test.failures);
    return test.failures ? 1 : 0;
}
