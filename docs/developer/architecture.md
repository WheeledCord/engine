# Architecture

```text
project code  -->  gameplay/script (optional)  -->  core  -->  raylib / ENet / s7 / system
                    |                                |
                    +-- s7 Scheme over TrenchWorld   +-- sim (headless), render (GL 2.1+), audio
```

`core/` contains the engine's runtime systems and must not include `gameplay/` or project code
(`make boundary` enforces this). The engine compiles into four static archives in `build/core/`:

- `libtrench_sim.a` (`engine-sim.pc`) — 100% headless C99 simulation (`TrenchWorld`, snapshots,
  deltas, `MealyNet` + ENet, `CoreNetClock`, `TrenchCanvas`, transforms, 2D camera/collision,
  waypoints, timers, playback, file I/O, verified `.rig_c`/`.spr_c`/`.font_c` containers).
- `libtrench_render.a` (`engine-render.pc`) — OpenGL 2.1+ / GLSL 120 windowing, input,
  capabilities, diagnostics, 64-bit radix-sorted `TrenchRenderQueue`, frustum culling,
  `DrawTrenchWorld`, shaders, frame uniforms, render targets, textures, meshes, skeletal
  animation, sprite sheets, `.font_c` / fallback fonts, particles, and 3D ray queries.
- `libtrench_audio.a` (`engine-audio.pc`) — sound/music cache, buses, and 3D positional voices.
- `libtrench_script.a` (`engine-script.pc`) — 100% headless `s7` Scheme bindings over
  `TrenchWorld`, extension tables, and `TrenchCanvas`.

`make purity` verifies that `libtrench_sim.a` and `libtrench_script.a` reference no GL, X11, or
raylib window/draw symbols.

The engine provides genre-agnostic systems; games provide their own rules, content, and
`.schema.scm` extension tables. Physics and collision response are not engine systems;
`core/collision2d.h` and `core/collision3d.h` answer overlap/sweep/ray queries without resolving
movement.

The application loop samples frame input once, applies the project's `CaptureInput` routing when
configured, runs zero or more fixed simulation updates, then draws. Keep simulation advancement in
`Update`; `Draw` only renders an interpolated view.
