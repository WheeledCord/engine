# Architecture

```text
project code  -->  gameplay (optional)  -->  core  -->  raylib / ENet / system
                    |                         |
                    +-- scripting             +-- window, input, rendering, simulation
```

`core/` contains the engine's runtime systems and may not include gameplay or project code. The build checks this boundary from compiler dependency output. The authoring tools (`model_import`, `file_dialog`, `sprite_bake`, `uv_bake`) are the only core files that may reach each other or their vendored backends (ufbx, tinyfiledialogs); the runtime archives link without them, and `libtrench_sim` and `libtrench_script` link without raylib, GL or X11 altogether. `gameplay/` holds isometric routing and the Scheme frontend over the fixed-tick simulation world. The engine provides systems; games provide their rules and content. Some systems a game would expect from an engine do not exist yet: there is no physics or collision response, and `core/collision2d.h` answers overlap and sweep queries without resolving movement. Until those systems exist, games that need them supply their own.

The application loop samples frame input once, applies the project's `CaptureInput` routing when configured, runs zero or more simulation updates, then draws. Keep simulation advancement in `Update`; `Draw` only renders an interpolated view.
