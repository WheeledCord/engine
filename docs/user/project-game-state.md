# Project game state and systems

The engine owns the application loop. Your game owns its state: rules, score, current level, transient simulation rows, and persistence. Put that state behind the `EngineApplication.context` pointer, rather than in a global or an engine singleton.

This complete small arena pattern shows the intended boundary. It steps the fixed-tick simulation world, uses a collision-query world to find pickups, and lays out its HUD headlessly — but the project decides what collection, pausing and drawing mean.

```c
typedef struct ArenaState {
    TrenchWorld world;               /* transient simulation rows for this session */
    Collision2DWorld queries;        /* transient index, rebuilt from rows */
    CoreCamera2D camera;
    TrenchCanvas *canvas;            /* headless HUD layout and pointer routing */
    int score;
    bool paused;
    char savePath[256];              /* persistent-data boundary, not row state */
} ArenaState;

static bool ArenaInit(void *context) {
    ArenaState *game = context;
    *game = (ArenaState){.camera = CoreCamera2DDefault()};
    trench_world_init(&game->world);
    game->canvas = CanvasCreate(0);
    return game->canvas && Collision2DWorldInit(&game->queries, 128, 64.0f) &&
           ArenaSpawnRound(game);
}

static bool ArenaUpdate(void *context, double dt, const EngineInput *input) {
    ArenaState *game = context;
    if (input->pressed[KEY_R]) ArenaResetRound(game);       /* destroys only transient round data */
    if (game->paused) return true;
    TrenchInputCmd cmd = {0};
    cmd.tick = game->world.tick;
    cmd.move_x_q10 = (input->down[KEY_D] ? 1024 : 0) - (input->down[KEY_A] ? 1024 : 0);
    trench_world_step(&game->world, &cmd, 1, (uint32_t)(dt * 1024.0));
    ArenaSyncCollisionProxies(game);                        /* updates Collision2DWorldSetShape */
    Collision2DHit collected[8];
    int count = Collision2DQueryCircle(&game->queries, ArenaPlayerPosition(game), 12,
                                       LAYER_PICKUP, collected, 8);
    for (int i = 0; i < count; i++) ArenaCollectPickup(game, collected[i].user, &game->score);
    CoreCamera2DFollow(&game->camera, ArenaPlayerPosition(game), (float)dt);
    return true;
}
```

Attach `ArenaState` as the application context. `CaptureInput` runs once per rendered frame with the raw input, before updates: lay out the HUD in the canvas, act on its pointer answers, and report what the interface consumed so those clicks never reach `ArenaUpdate`. Keep interface policy there, not in simulation handlers.

```c
static EngineInputCapture ArenaCaptureInput(void *context, const EngineInput *frame) {
    ArenaState *game = context;
    CanvasId pause = CanvasHashStr("pause");
    CanvasBegin(game->canvas, (float)GetScreenWidth(), (float)GetScreenHeight(),
                (CanvasInput){.mouseX = frame->mousePosition.x, .mouseY = frame->mousePosition.y,
                              .mouseDown = frame->mouseDown[MOUSE_BUTTON_LEFT],
                              .mousePressed = frame->mousePressed[MOUSE_BUTTON_LEFT],
                              .mouseReleased = frame->mouseReleased[MOUSE_BUTTON_LEFT]});
    CanvasBoxBegin(game->canvas, pause, (CanvasStyle){.width = 120, .height = 28});
    CanvasBoxEnd(game->canvas);
    CanvasEnd(game->canvas);
    if (CanvasClicked(game->canvas, pause)) game->paused = !game->paused;
    return (EngineInputCapture){.mouse = CanvasCapturesMouse(game->canvas)};
}

EngineApplication app = EngineApplicationDefault();
app.context = &arena;
app.callbacks = (EngineProject){.Init = ArenaInit, .Update = ArenaUpdate,
                                .Draw = ArenaDraw, .Shutdown = ArenaShutdown};
app.CaptureInput = ArenaCaptureInput;
```

`Draw` renders the world's columns and then draws custom art over the canvas rectangles (`CanvasGetRect`, `CanvasGetClip`); the canvas itself draws nothing. `Shutdown` frees the canvas and the collision world; the world is caller-owned storage with no heap of its own.

Treat a save file as a deliberate boundary. Either serialize durable facts (level identifier, score, unlocked items) or use `trench_world_save_file` / `trench_world_load_file` (or `(world-save! path)` / `(world-load! path)` from Scheme) to persist a schema-checked, zero-base `TWLD` snapshot of `TrenchWorld` and all registered extension tables atomically. On load, `trench_world_load_file` validates the magic, version, `ext_count`, and `trench_world_schema_hash` transactionally before swapping the live world. Do not serialize raw row pointers, canvas ids, or the spatial hash; all are transient implementation details. A networked game replicates the world itself through `core/mealy_net.h` snapshots instead — see [networking](networking.md).

```text
load durable facts -> validate -> ArenaSpawnRound -> register collision proxies
reset round        -> destroy rows -> ArenaSpawnRound -> preserve score if rules say so
shutdown           -> save durable facts -> Collision2DWorldFree -> CanvasDestroy
```

Game-specific simulation tables belong in the project, not in the engine. Declare them in `schema/*.schema.scm` (which `engine-build` compiles via `trench-gen --schema` into `<name>_schema_gen.{h,c}` under `build/gen`), own the generated `Trench<Kind>Table` storage in your game state struct, and register it on the world at init with `trench_world_register_table(&game->world, &trench_<kind>_vtable, &game->units, NULL)` (passing a `TRENCH_ALIGN16` / `calloc` ring buffer of `trench_ext_ring_bytes` bytes instead of `NULL` if replicated over `MealyNet`).

The headless suite at `tests/headless_sim/main.c` exercises the world, extension table, canvas and font contracts this pattern relies on. This is intentionally a documented pattern instead of a bundled game project: games belong outside the engine repository.