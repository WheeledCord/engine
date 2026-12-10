# Feature catalogue

This is the complete map of supported engine services. Each public header in `core/*.h` or
`gameplay/script/*.h` is the public contract; the linked guide explains authoring where one exists.

| Area | Service | Public header / guide |
| --- | --- | --- |
| Runtime | Window, fixed/variable loop, callback lifecycle, input capture routing | `core/engine.h`; [application loop](../user/application-loop.md) |
| Runtime | Timing snapshot and opt-in debug overlay, text and transient primitives | `core/diagnostics.h` |
| Audio | Owned sound/music cache, data-root paths, named volume groups, positional sound with a listener, falloff and pan, overlapping voices, and held voices that move, loop, and stop | `core/audio.h`; [audio](../user/diagnostics-audio-sprites.md) |
| Runtime | GPU capability contract | `core/capabilities.h` |
| Input | Raw input, actions, axes, vectors, and focus-safe relative pointer capture | `core/input.h`; [mouse capture](../user/mouse-capture.md) |
| Files | Data-root resolution, checked reads, atomic writes | `core/file.h` |
| Networking | ENet-backed client/server endpoints, peer events, reliable messages, and replaceable snapshots | `core/network.h`; [networking](../user/networking.md) |
| Networking | Fixed server tick, configurable snapshot rate, and the client clock that draws the world in the past | `core/net_clock.h`; [networking](../user/networking.md) |
| Simulation | Headless fixed-tick SoA `TrenchWorld` (`body` with Q10 pos + 3D `rot` quat + `scale` vec3, `renderable`, plus custom `.schema.scm` tables), row-isolated handlers, and lossless `TWLD` save/load | `core/mealy_tick.h`; [simulation world](../user/gameplay.md) |
| Simulation | 32-slot snapshot ring and bit-packed delta replication over the verified schema | `core/mealy_net.h`, `core/trench_schema_gen.h`, `core/trench_verified.h` |
| Rendering | 64-bit radix-sorted `TrenchRenderQueue` (`SHADOW`, `WORLD_OPAQUE`, `WORLD_TRANS`, `OVERLAY`, `UI`, `POST`) and `TrenchFrustum` sphere culling | `core/render_queue.h` |
| Rendering | Interpolated `DrawTrenchWorld` over `TrenchWorld` + `TrenchAssetSet`, and `DrawWorldSurfacesCulled` | `core/world_draw.h` |
| Rendering | GLSL 120 shader tables, `#include` expansion, and dedicated-unit frame uniforms | `core/shader.h`, `core/frame_uniforms.h` |
| Rendering | Colour/depth render targets | `core/render_target.h` |
| Geometry | Explicit mesh construction | `core/mesh_builder.h` |
| Textures | Data-root loading with explicit mipmap, filtering, wrapping, and ownership | `core/texture.h` |
| Text | Compiled `.font_c` batch renderer (UTF-8 draw/measure, O(log N) glyph lookup, white-texel rects and nine-slices, plus embedded 1.5 KB ASCII fallback in `CoreFontLoadDefault`) | `core/font.h` |
| Animation | Skeleton poses, clips, blending, aim, GPU skinning | `core/skeleton.h`, `core/animation.h`, `core/playback.h` |
| Animation | `.rig` / verified `.rig_c` binary skeletal rig loading and saving | `core/rig_file.h`, `core/bin_assets.h` |
| Sprites | Grid atlases, animation, ground anchors, opaque-rect trimming, verified `.spr_c` container, and deterministic draw sorting | `core/sprite_sheet.h`, `core/bin_assets.h`; [sprites](../user/diagnostics-audio-sprites.md) |
| Particles | Fixed-capacity billboard particle pool with `step` and `look` hooks | `core/particles.h` |
| Camera | Optional 2D follow, bounds, interpolation, and world/screen conversion | `core/camera2d.h`; [2D guide](../user/2d-space.md) |
| Transforms | 2D/3D movement, conversion, bounded turns | `core/transform.h` |
| Collision | Optional 2D circles/AABBs, layer/mask filtering, overlap and sweep queries, spatial hash | `core/collision2d.h`; [2D guide](../user/2d-space.md) |
| Collision | Fixed-capacity 3D closest-hit ray queries over `Model` meshes | `core/collision3d.h` |
| Navigation | Fixed-capacity point graph (up to 256 points, 8 links each) with A* shortest-path queries | `core/waypoints.h` |
| Layout | Skinless auto-layout boxes, nested scissor clips, and reverse-Z pointer state, headless in a fixed arena | `core/canvas.h` |
| Timing | Repeating or one-shot countdown timer | `core/timer.h` |
| Scripting | Headless `s7` Scheme over `TrenchWorld`, extension tables, and `TrenchCanvas` | `gameplay/script/script_mealy.h`; [scripting guide](../user/scripting.md) |

## Not provided yet

Physics and collision response are not engine systems; games that need them supply their own. The
2D and 3D collision packages supply query indexing, not a physics solver. Widget chrome is not an
engine system either: `core/canvas.h` computes layout and pointer state, and games draw their own
art over it. See [compatibility and limits](compatibility.md).
