# Game-author guides

These guides explain how to use Trench Engine in a game. Start with a task-focused guide, then check
the public headers in `core/*.h` and `gameplay/script/script_mealy.h` for exact lifetime and error
contracts.

## Start here

1. [Build the engine and link against the SDK](getting-started.md).
2. [Create an application and game loop](application-loop.md).
3. Step the [simulation world](gameplay.md) from your update callback.

## Guides

- [Application loop](application-loop.md) — callbacks, fixed updates, drawing, and input routing.
- [Relative mouse capture](mouse-capture.md) — focus-safe pointer locking for free-look views.
- [The simulation world](gameplay.md) — fixed ticks, generational rows, commands, extension schemas, and snapshots.
- [2D space, camera, and queries](2d-space.md) — optional camera conventions and collision queries without physics.
- [Project game state](project-game-state.md) — spawning, score, reset, pointer capture, and persistence boundaries.
- [Scripting](scripting.md) — headless `s7` Scheme over `TrenchWorld` and `TrenchCanvas`.
- [Networking](networking.md) — single-authority `MealyNet` replication, clocks, and interpolation.
- [Diagnostics, audio, and sprite presentation](diagnostics-audio-sprites.md) — optional runtime helpers.

Module overviews for rendering, skeletal animation, shaders, and binary containers live in
[core/README.md](../../core/README.md) and [gameplay/script/README.md](../../gameplay/script/README.md).
