<img width="1516" height="332" alt="logo" src="https://github.com/user-attachments/assets/88411dfc-dbc6-4271-8780-d1e7bc8d4829" />

Trench Engine is a general-purpose, genre-agnostic engine for 2D and 3D games, written in C99 on
top of raylib and targeting modest hardware (OpenGL 2.1, GLSL 120). The engine provides the
systems games share — deterministic headless simulation, radix-sorted rendering, skeletal animation,
sprites, audio, input, collision queries, saving, networking, skinless layout, and Scheme
scripting — and games provide their own rules, art, and extension tables.

`core/` holds the simulation, rendering, and audio modules; `gameplay/script/` holds the headless
`s7` Scheme frontend over `TrenchWorld` and `TrenchCanvas`. `tools/trench-gen/` is the Lean 4
verified schema and algebra generator. `tests/` holds the engine's headless, integration, and
regression checks.

## Building

Linux (C99 compiler, `make`, `git`, `pkg-config`, and X11/OpenGL development packages) or Windows
64-bit (`TARGET=win64`, native MinGW-w64 or Linux cross-compile with `x86_64-w64-mingw32-gcc`; zero
Python required):

```sh
git clone --recurse-submodules https://github.com/WheeledCord/engine.git
cd engine
make all                  # Linux (default TARGET=linux, output in build/core/)
make TARGET=win64 sdk     # Windows x86_64 SDK in build/win64/sdk/ (static winpthread/libgcc)
```

raylib is a submodule, compiled from source into `build/core/raylib/` on the first build and cached
after that. If you cloned without `--recurse-submodules`, run `git submodule update --init` first.

```sh
make all                  # build the 4 static archives in build/core/
make sdk                  # stage headers, archives, raylib, shaders, and .pc files in build/core/sdk
make install              # install Linux SDK into PREFIX (default ~/.local)
make TARGET=win64 install # install Windows x86_64 SDK into PREFIX (default ~/.local/win64)
make smoke                # purity, gameplay, regression, headless_sim_test, and pkg-config SDK checks
make integration          # graphical core_integration --smoke and regression_test --runner
make full-check           # smoke plus integration
make run                  # run graphical core_integration interactively
```

## Documentation

The in-repository [documentation hub](docs/index.md) separates task-focused [game-author guides](docs/user/index.md),
the [feature catalogue](docs/reference/feature-catalogue.md), and [developer standards](docs/developer/index.md).
[CONTRIBUTING.md](CONTRIBUTING.md) requires documentation to stay in sync with public behaviour and headers.

## Writing a project

`EngineApplicationDefault()` provides window and fixed-step loop defaults; implement only the
callbacks needed (`Init`, `FrameInput`, `Update`, `Draw`, `Shutdown`). Defining `EngineApplicationMain`
links the standard entry point in `core/entry.c` when you do not write your own `main`.

A simulation game owns a `TrenchWorld` (`core/mealy_tick.h`), steps it with `trench_world_step` from
`Update`, optionally registers custom `.schema.scm` tables compiled with `trench-gen --schema`,
and optionally attaches `TrenchScriptMealy` (`gameplay/script/script_mealy.h`) so game rules run in
Scheme. Rendering reads the world directly via `DrawTrenchWorld` (`core/world_draw.h`) or custom
`TrenchRenderQueue` submissions (`core/render_queue.h`).

See [the project game-state guide](docs/user/project-game-state.md),
[core module overview](core/README.md#application-authoring), and
[scripting reference](gameplay/script/README.md).

## Building a game with the SDK

`make sdk` (or `make install PREFIX=~/.local`) stages headers, the four static archives, raylib,
GLSL 120 shaders, `trench_schema_gen.scm`, `trench-gen` (if built), and `pkg-config` `.pc` files:

- `libtrench_sim.a` (`engine-sim.pc`) — 100% headless C99 simulation, world/delta/save codecs,
  ENet + `MealyNet`, `CoreNetClock`, `TrenchCanvas` layout, `transform`, `camera2d`, `collision2d`,
  `waypoints`, `timer`, `playback`, `file`, and verified `.rig_c`/`.spr_c`/`.font_c` containers.
- `libtrench_render.a` (`engine-render.pc`) — GL 2.1+ window/loop/input/capabilities/diagnostics,
  64-bit radix-sorted `TrenchRenderQueue`, frustum culling, `DrawTrenchWorld`, `mesh_builder`,
  `shader`, `frame_uniforms`, `render_target`, `texture`, `skeleton`, `animation`, `sprite_sheet`,
  `font`, `particles`, and `collision3d`.
- `libtrench_audio.a` (`engine-audio.pc`) — sound/music cache, named buses, and 3D positional voices.
- `libtrench_script.a` (`engine-script.pc`) — 100% headless `s7` Scheme bindings over `TrenchWorld`,
  extension tables, and `TrenchCanvas`.
- Umbrella packages: `engine-core.pc` (`engine-render` + `engine-audio` + `engine-sim`),
  `engine.pc` (`engine-core` + `engine-script`), and `engine-gui.pc` (adds Windows `-mwindows` +
  Subsystem 6.0 for shipping GUI games; transparent no-op on Linux).

Projects build with standard `make` or `cc` using `pkg-config`:

```sh
# Full runtime (sim + render + audio + script; add engine-gui for GUI subsystem on Windows)
PKG_CONFIG_PATH=~/.local/lib/pkgconfig cc -std=c99 -O2 \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --cflags engine engine-gui) \
  src/*.c \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --libs engine engine-gui) \
  -o mygame

# Windows GUI executable cross-compiled from Linux (manifest, VERSIONINFO, optional .ico, no console)
~/.local/win64/bin/trench-win32-res --out build/app.res.o \
  --name "My Game" --exe mygame.exe --version 1.0.0.0 --icon assets/app.ico
PKG_CONFIG_PATH=~/.local/win64/lib/pkgconfig x86_64-w64-mingw32-gcc -std=c99 -O2 \
  $(PKG_CONFIG_PATH=~/.local/win64/lib/pkgconfig pkg-config --cflags engine engine-gui) \
  src/*.c build/app.res.o \
  $(PKG_CONFIG_PATH=~/.local/win64/lib/pkgconfig pkg-config --libs engine engine-gui) \
  -o mygame.exe

# Headless dedicated server (zero raylib, GL, or X11)
PKG_CONFIG_PATH=~/.local/lib/pkgconfig cc -std=c99 -O2 \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --cflags engine-sim) \
  server.c \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --libs engine-sim) \
  -o myserver
```

Every `.pc` file carries `Version: 0.1.0-<rev>` (with `-dirty` if built from an uncommitted tree),
so projects can check versions with `pkg-config --atleast-version`.

## Scripting

Scheme, through vendored `s7`, runs directly over `TrenchWorld`: every row is a zero-malloc packed
`trench-handle`, `(h 'field)` reads a column, and `(set! (h 'field) v)` writes one, with Stratum 2
row isolation enforced while `on-body-tick` runs. `gameplay/script/README.md` documents the builtins,
schema constants, and C embedding API.

## Layout and text

`core/canvas.h` is a skinless, headless 2D auto-layout: styled boxes resolve to exact rectangles,
nested scissor clips, and reverse-Z pointer states in a fixed arena with zero per-frame allocation.
`core/font.h` loads compiled `.font_c` atlases (with an embedded 1.5 KB 8×16 ASCII fallback in
`CoreFontLoadDefault`) and batches UTF-8 text, solid rectangles, and nine-slices through a shared
white texel.

## License

MPL 2.0; see `LICENSE`.

## Third-party

- raylib (`raylib/`, zlib/libpng)
- ENet (`vendor/enet/`, MIT)
- s7 Scheme (`vendor/s7/`, BSD-0)
- Test assets in `tests/integration/core/` (CC0)
