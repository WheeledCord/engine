# Feature catalogue

This is the complete map of supported engine services. The linked header is the public contract; the
linked guide explains authoring where one exists.

| Area | Service | Public header / guide |
| --- | --- | --- |
| Runtime | Window, fixed/variable loop, callback lifecycle, input capture routing | `core/engine.h`; [application loop](../user/application-loop.md) |
| Runtime | Timing snapshot and opt-in debug overlay, text and transient primitives | `core/diagnostics.h` |
| Audio | Owned sound/music cache, data-root paths, named volume groups, positional sound with a listener, falloff and pan, overlapping voices, and held voices that move, loop and stop | `core/audio.h`; [audio](../user/diagnostics-audio-sprites.md) |
| Runtime | GPU capability contract | `core/capabilities.h` |
| Input | Raw input, actions, axes, vectors, and focus-safe relative pointer capture | `core/input.h`; [mouse capture](../user/mouse-capture.md) |
| Files | Data-root resolution, checked reads, atomic writes | `core/file.h` |
| Networking | ENet-backed client/server endpoints, peer events, reliable messages and replaceable snapshots | `core/network.h`; [networking](../user/networking.md) |
| Networking | Fixed server tick, a separate snapshot rate, and the client clock that draws the world in the past | `core/net_clock.h`; [networking](../user/networking.md) |
| Simulation | Fixed-tick world of generational rows, bulk kernels, row-isolated reactive handlers and command queues; schema-checked save/load (`trench_world_save_file`, `trench_world_load_file`) | `core/mealy_tick.h` |
| Simulation | World snapshot ring and bit-exact network deltas over the verified schema | `core/mealy_net.h`, `core/trench_schema_gen.h`, `core/trench_verified.h` |
| Rendering | GLSL 120 shader tables, `#include` expansion, and frame uniforms | `core/shader.h`, `core/frame_uniforms.h` |
| Rendering | Colour/depth render targets | `core/render_target.h` |
| Rendering | Model instances and shader overrides | `core/world_draw.h` |
| Geometry | Explicit mesh construction | `core/mesh_builder.h` |
| Textures | Data-root loading with explicit mipmap, filtering, wrapping, and ownership | `core/texture.h` |
| Textures | Bake a material shader into a mesh's UV layout, with seam dilation and mip-safe background fill | `core/uv_bake.h`; [texture baking](../user/texture-baking.md) |
| Textures | Surface maps: colour plus height in one texture, normal derived from it | `core/shaders/surface_map.glsl`; [texture baking](../user/texture-baking.md) |
| Text | Compiled `.font_c` fonts: UTF-8 draw and measure, binary-search glyphs, white-texel rects and nine-slices on one atlas | `core/font.h` |
| Animation | Skeleton poses, clips, blending, aim, GPU skinning | `core/skeleton.h`, `core/animation.h`, `core/playback.h` |
| Animation | Load a binary `.rig` file (bones, rest matrices, per-vertex weights, pose clips) into skeleton/animation data an Actor can play; a sibling `.rig_c` compiled container is preferred automatically | `core/rig_file.h`, `core/bin_assets.h` |
| Sprites | Grid atlases, animation, ground anchors; a sibling `.spr_c` compiled atlas loads directly, with no text parsing or image decode | `core/sprite_sheet.h`, `core/bin_assets.h` |
| Sprites | Anchored scale/tint/flip/rotation presentation and deterministic draw ordering | `core/sprite_sheet.h` |
| Isometric | Trimetric tile/hex conversion, ordering, neighbours; `.map_c` binary map cache (`IsoMapSaveBinary`/`IsoMapLoadBinary`) | `core/iso_grid.h`, `core/iso_map.h` |
| Camera | FPS camera and viewmodel helpers | `core/fps_camera.h`, `core/viewmodel.h` |
| Camera | Optional 2D follow, bounds, interpolation, and world/screen conversion | `core/camera2d.h`; [2D guide](../user/2d-space.md) |
| Transforms | 2D/3D movement, conversion, bounded turns | `core/transform.h` |
| Collision | Optional circles/AABBs, layer/mask filtering, overlap and sweep queries, spatial hash | `core/collision2d.h`; [2D guide](../user/2d-space.md) |
| Layout | Skinless auto-layout boxes, nested scissor clips and reverse-Z pointer state, headless in a fixed arena | `core/canvas.h` |
| Gameplay | A* routing and movement over the isometric hex grid | `gameplay/iso_move.h` |
| Timing | A countdown that reports timeouts, repeating or one-shot | `core/timer.h` |
| Scripting | Scheme over the simulation world: row handles, column reads/writes, commands, canvas builtins | `gameplay/script/script_mealy.h`; [scripting guide](../user/scripting.md) |

## Not provided yet

Physics and collision response are not engine systems yet; games that need them currently supply
their own. The collision package supplies query indexing, not a physics model. Widget chrome is
not an engine system either: `core/canvas.h` computes layout and pointer state, and games draw
their own art over it.
See [compatibility and limits](compatibility.md).

## Reference coverage

The XML reference begins with the application contract, whose lifetime rules are the most
consequential. Add XML files service by service as their public API is maintained; do not claim a
service is fully reference-covered until all exported symbols and public types in its header are
documented.
