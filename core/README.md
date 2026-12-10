# Core

Modules are C99 translation units compiled into four static archives in `build/core/`:
`libtrench_sim.a`, `libtrench_render.a`, `libtrench_audio.a`, and `libtrench_script.a` (the fourth
built from `gameplay/script/` + vendored `s7`). Core includes only its own headers, raylib,
ENet, and system headers (`make boundary` enforces zero dependencies on `gameplay/`). `libtrench_sim.a`
and `libtrench_script.a` are 100% headless: `make purity` verifies they reference no GL, X11, or
raylib window/draw symbols.

## `libtrench_sim.a` (`engine-sim.pc`)

- `mealy_tick`, `mealy_net`: fixed-tick deterministic SoA `TrenchWorld`. `mealy_tick` manages
  generational `body` (Q10 positions, 3D `rot` quaternion, `scale` vec3) and `renderable` tables
  plus up to 8 registered game `.schema.scm` extension tables, runs Stratum 1 bulk C99 kernels,
  wakes due rows through a row-isolated Stratum 2 handler (`TrenchRowCtx`), and provides lossless
  atomic `TWLD` world save/load. `mealy_net` provides a 32-slot `TrenchWorldRing`, bit-packed
  XOR-delta codecs, and single-authority ENet replication with configurable `tick_rate`/`send_rate`
  and genre-agnostic `TrenchInputCmd`.
- `trench_schema_gen`, `trench_verified`: Lean-verified algebra (`static inline` C99 handles, draw
  keys, delta masks, Q10 quantizer, overflow-safe binary validators, bitstream reader/writer) and
  generated built-in tables (`TrenchBodyTable`, `TrenchRenderableTable`).
- `bin_assets`, `rig_file`: 16-byte-aligned verified binary containers (`.rig_c`, `.spr_c`,
  `.font_c`) with overflow-checked section slicing, plus `.rig`/`.rig_c` skeletal rig loader/saver.
- `canvas`: skinless 2D auto-layout and reverse-Z pointer hit-testing in a fixed arena (fixed,
  fraction, fit-children, and grow sizes, padding, gaps, scroll offsets, nested scissor clips, and
  `zLayer` overlays).
- `network`, `net_clock`: ENet UDP client/server transport (`network`) and fixed tick rate, snapshot
  send rate, and client interpolation clock (`net_clock`).
- `transform`: 2D/3D local/world movement, rotation, conversion, and bounded turning (`+Z` forward,
  `+Y` up, `-X` right).
- `camera2d`, `collision2d`: optional 2D follow/bounds/interpolated camera and spatial-hash circle/AABB
  overlap and sweep queries (no physics response).
- `waypoints`: fixed-capacity point graph (up to 256 points, 8 links each) with A* shortest-path queries.
- `timer`, `playback`: repeating/one-shot countdown timers and shared clip frame/blend timing.
- `file`: data-root path resolution (`CoreSetDataRoot`, `CoreResolvePath`), checked reads, and atomic
  writes (`CoreAtomicBegin` / `CoreAtomicCommit`).

## `libtrench_render.a` (`engine-render.pc`)

- `engine`, `entry`, `input`, `capabilities`, `diagnostics`: GL 2.1+ window lifetime, fixed/variable
  accumulator loop, `CaptureInput` routing, `InputAction`/`InputAxis`/`InputVector`, focus-safe
  `CoreMouseCaptureUpdate`, strict opt-in `CoreRequirements` probing (no silent fallback), and
  `CoreDebug` timing/overlay primitives. `entry.c` supplies `main` calling `EngineApplicationMain`
  only if the program defines no `main` of its own.
- `render_queue`, `world_draw`: 64-bit radix-sorted `TrenchRenderQueue` across `TRENCH_PASS_SHADOW`,
  `WORLD_OPAQUE`, `WORLD_TRANS`, `OVERLAY`, `UI`, and `POST`, sphere-frustum culling
  (`TrenchFrustum`), and `DrawTrenchWorld` / `DrawWorldSurfacesCulled`.
- `mesh_builder`, `shader`, `frame_uniforms`, `render_target`, `texture`: explicit vertex/index mesh
  construction, GLSL 120 shader tables with `#include` expansion, dedicated-unit frame uniforms,
  colour/depth FBOs, and data-root texture loading.
- `skeleton`, `animation`: skeletal pose hierarchy, local/global conversion, quaternion slerp clip
  blending, additive aim, chain collapse, and GPU skinning matrix upload.
- `sprite_sheet`: grid atlas animation, plain-text sidecar or verified `.spr_c` container, ground
  anchors, opaque-rect trimming, and deterministic draw sorting (`SpriteDrawItemCompare`).
- `font`: compiled `.font_c` batch renderer with O(log N) glyph lookup, UTF-8 text, white-texel
  `CoreFontDrawRect` / `CoreFontDrawNineSlice` batching, and an embedded 1.5 KB 8×16 ASCII fallback
  in `CoreFontLoadDefault`.
- `particles`, `collision3d`: fixed-capacity billboard particle pool (`step` and `look` hooks) and
  layer-tagged closest-hit 3D ray queries over `Model` meshes.

## `libtrench_audio.a` (`engine-audio.pc`)

- `audio`: owned sound/music cache resolved through the data root, named volume/mute buses,
  polyphonic playback, and 3D positional voices (`CoreAudioSetListener`, `CoreAudioPlaySoundAt`,
  `CoreAudioVoiceCreate`).

## Application authoring

`EngineConfigDefault()` supplies a 960×540 window, 60 FPS, a 1/60 fixed step, and a 0.25 second
catch-up clamp (`max_frame_dt`). All `EngineProject` callbacks (`Init`, `FrameInput`, `Update`,
`Draw`, `Shutdown`) are optional. `idleFps`, `backgroundFps`, and `waitWhenIdle` optionally lower
power usage when idle or unfocused.

`EngineApplicationDefault()` combines config, callbacks, context, and clear colour. Run it with
`EngineRunApplication` from your own `main`, or define `EngineApplicationMain(int argc, char **argv)`
and link `libtrench_render.a`. Build external games with standard `make` / `cc` and
`pkg-config --cflags --libs engine` (see the root [README](../README.md)).

```c
#include "core/engine.h"

static float x;

static bool Update(void *context, double dt, const EngineInput *input)
{
    (void)context;
    if (input->down[KEY_D]) x += 100.0f * (float)dt;
    return !input->pressed[KEY_ESCAPE];
}

static void Draw(void *context, float alpha)
{
    (void)context; (void)alpha;
    DrawRectangle((int)x, 100, 24, 24, WHITE);
}

EngineApplication EngineApplicationMain(int argc, char **argv)
{
    (void)argc; (void)argv;
    EngineApplication app = EngineApplicationDefault();
    app.config.fixed_dt = 0;
    app.callbacks.Update = Update;
    app.callbacks.Draw = Draw;
    return app;
}
```

## Input actions and capture routing

`core/input.h` provides `EngineInput` raw keys, mouse, and text, plus `InputAction` / `InputAxis` /
`InputVector` over caller-owned `InputBinding` arrays with zero allocation. `CoreMouseCaptureUpdate`
manages relative pointer locking cleanly across focus/fullscreen/resize transitions (call
`CoreMouseCaptureRelease` before closing).

Applications that route pointer input to UI supply `EngineApplication.CaptureInput`, which inspects
raw frame input (typically via `TrenchCanvas` + `CanvasCapturesMouse`) and filters captured
keys/buttons/deltas out of `Update` while keeping `FrameInput` raw.

## Data root and ownership

`EngineRun` sets the data root from `EngineConfig.engine_path`, or walks up from the executable's
directory when `NULL`. Reads resolve through the working directory first (allowing project overrides),
then the data root; writes never redirect.

Shader tables own loaded shaders; `FrameUniforms` borrows shaders and copies names. `MeshBuilder`
uploads vertex/index buffers to raylib meshes. `Actor` borrows its model, clips, and aim-joint list,
and owns its pose state (`ActorUploadPose` before each draw when models are shared). `.rig` and
`.sheet`/`.sprite` paths automatically prefer sibling `.rig_c` / `.spr_c` compiled containers when
present and valid.
