# Compatibility and deliberate limits

Trench Engine builds on raylib and targets OpenGL 2.1 with GLSL 120. A project declares required GPU
features (`CoreRequirements`); unsupported declared features fail at startup rather than selecting a
fallback renderer.

The documented build target is Linux with X11 and OpenGL development packages. The engine does not
provide physics or collision response; games that need them supply their own. `core/collision2d.h`
is a spatial-hash query helper, and `core/collision3d.h` is a ray-query helper — neither is a
physics system. `TrenchWorld` carries a `body` parent hierarchy (up to `TRENCH_MAX_HIERARCHY_DEPTH`
= 8) for Q10 position composition, not a general scene-graph transform tree.

Audio buses are volume/mute groups for engine-owned cached sounds and music, not a DSP graph.
Debug primitives (`core/diagnostics.h`) visualize geometry a game supplies; they are not collision
or query facilities. Sprite presentation remains immediate drawing (`SpriteSheetDraw` / `SpriteAnimDraw`)
and does not batch sprites automatically. `CoreFontLoadDefault` embeds a 1.5 KB 8×16 ASCII fallback
(codepoints `0x20`–`0x7E`); full UTF-8/Unicode fonts are loaded from external `.font_c` files via
`CoreFontLoad`.

Networking provides the ENet transport and single-authority replication of `TrenchWorld`:
the host steps it and sends table delta snapshots, clients send inputs and numbered commands and
draw the authoritative world in the past. Joining is gated on an engine protocol, game version, and
schema hash. Projects still choose what they spawn, input validation, and any prediction. There is
no reconciliation, interest management, lag compensation, matchmaking, authentication, encryption,
NAT traversal, or persistence. The current documented platform remains Linux; the vendored ENet
transport is portable, but the engine build has not yet enabled or verified its Windows backend.
