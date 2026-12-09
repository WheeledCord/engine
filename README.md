<img width="1516" height="332" alt="logo" src="https://github.com/user-attachments/assets/88411dfc-dbc6-4271-8780-d1e7bc8d4829" />

Trench Engine is a general-purpose engine for 2D and 3D games, written in C on top of raylib and
targeting modest hardware (OpenGL 2.1, GLSL 120). The engine does the heavy lifting in C —
rendering, animation, audio, input, collision, saving and networking — and games decide what
happens. It is developed alongside real games: when one of them needs something an engine would
normally provide, it goes into the engine for every game to use, but game rules never do.

Games are meant to be written in Scheme, with scripting as easy as Godot's and powerful enough to
build new features without writing C. C remains the engine's own language, and a game drops into it
only when it truly needs to. The aim is an engine that is simple, readable and easy to use, and small
enough for one person to understand.

This repository is the engine. Games and tools built with it live beside it in the workspace, each a
project of its own:

    trenchengine/
      engine/        this repository
      references/    other engines' source, kept to read
      Games/         trenchfoot, isometric, skyrift, authoring-demo
      Tools/         ui-editor, sprite-baker, texture-baker

`core/` is the engine: window and main loop, input, shaders, render targets, mesh building,
skeletons and animation, sprite sheets, isometric grids, an FPS camera, audio, networking, saving
and an immediate-mode UI. A project declares the GPU capabilities it needs and core checks those
and nothing else. `gameplay/` holds entities, scenes and Scheme scripting on top of core. `tests/`
holds the engine's own checks.

## Building

Linux, with a C compiler, make, git, python3 and the X11/GL development packages.

    git clone --recurse-submodules https://github.com/WheeledCord/engine.git
    cd engine
    make all

raylib is a submodule, compiled from source into `build/` on the first build (about 30 seconds)
and cached after that. If you cloned without `--recurse-submodules`, run
`git submodule update --init` first.

    make run           # optional graphical integration test
    make smoke         # quick gameplay, regression, and documentation checks
    make integration   # graphical rendering and runner integration checks
    make full-check    # smoke plus all integration checks
    make sdk           # the SDK games are built against

Binaries locate the engine's own files relative to themselves, so they can be run from any working
directory.

## Checks

`make smoke` runs the fast gameplay and regression suites plus documentation checks; `make integration`
runs the graphical/runner integration checks, and `make full-check` runs both. One of the suites,
`regression_test`, holds a check for every bug that has been found and fixed here, so they stay
fixed. The UI editor carries its own suite, run from the editor: `ui-editor --smoke`. They check
behaviour rather than pixels. The UI tool's suite drives itself with scripted mouse, keyboard and
clipboard input, and exports screenshots to `build/core/`.

There is no test framework and no CI.

## Documentation

The in-repository [documentation hub](docs/index.md) separates task-focused game-author guides,
Godot-style XML API references, and engine-developer standards. Run `make docs-check`
to validate the checked-in API references. [CONTRIBUTING.md](CONTRIBUTING.md) requires documentation
to change with public behaviour and public APIs.

## Writing a project

`EngineApplicationDefault()` provides the application defaults; implement only the callbacks needed.
The optional standard entry point calls a project-defined `EngineApplicationMain`. Core-only projects
can use this directly. `GameplayApplication` additionally handles the world, class registration, scene
loading, systems and cleanup. Entity callbacks receive their payload, input, timing and project context;
field declarations provide keyvalue parsing before Spawn.

See the complete authoring example in the sibling workspace at `../Games/authoring-demo`,
[core application/input APIs](core/README.md#application-authoring), and
[gameplay authoring and migration](gameplay/README.md).

## Building a game with it

The engine builds an SDK: headers, nine modular static libraries, its runtime data, and a pkg-config
package per module describing them.

    make sdk                  # build/core/sdk
    make install PREFIX=~/.local

A project lives anywhere and says only what it is, in an `engine.project` manifest — no build rules
and no path into the engine. By default it gets the whole runtime; the linker keeps only what the
game calls, and a game that defines no `main` of its own gets the standard one:

    name authoring_demo

    source src/*.c
    scenes scenes

`module` lines name the parts a project uses instead: `sim`, `ui`, `audio`, `render`, `core`, `fps`,
`iso`, `gameplay`, `script`, `authoring`. A `module sim` project links no raylib, GL or X11 at all and
runs headlessly; the authoring tools (model import, file dialogs, sprite and UV bakes) stay out of
every build unless `module authoring` asks for them, and their headers live apart in
`include-authoring/`:

    name dedicated_server
    module sim
    source src/*.c

`engine-build` reads it, finds the SDK (named with `--sdk`, in `ENGINE_SDK`, vendored at `./sdk`, or
installed and found through pkg-config), compiles in parallel only the sources that changed since the
last build, links one static binary, synchronizes the project's declared
content trees (including removing stale packaged files), and puts the
engine's runtime data beside it so it runs from anywhere, and checks that nothing has reached past
the SDK into the engine's own files.

An SDK says which engine it is: `engine.pc` carries the revision it was built from, and `-dirty`
when that tree had uncommitted changes. A project can insist on one, and is not built against
another by accident:

    engine >= 0.1.0          a floor
    engine 0.1.0-ad0546a     exactly that build
    engine ad0546a           that revision, however it was versioned

Every build writes `build/engine-build.stamp` beside the binary: the engine and revision, the SDK it
came from, the compiler and its flags, and what went in. Installing the SDK puts `engine-build` and
`engine-new` on your PATH, so a game is built without reaching into the engine's directory at all.

    engine-new ~/games/mine --language scheme
    engine-build ~/games/mine        # add --sdk <dir> when nothing is installed
    ~/games/mine/build/mine

Everything in `Games/` and `Tools/` is a project of exactly that shape, built the way anyone else's
would be.

## Scripting

Scheme, through s7. The script-facing API is described once as data in
`gameplay/script/script_api.def`, and the Scheme frontend is a loop over that table rather than a
set of hand-written bindings. `gameplay/script/README.md` explains the arrangement; `../Games/skyrift`
and `../Games/isometric` are scripted games.

## UI

Layouts are authored in the editor (`run-ui-tool`) and saved as plain text. A game loads one and
draws it through the same call the editor uses. Elements carry anchors, minimum and maximum sizes,
and containers divide space among their contents, so a layout resolves to any window size without
scaling: the 16px text and the controls keep their size and the space between them changes instead.

The UI editor lives in the sibling workspace at `../Tools/ui-editor`; `core/README.md` covers the engine modules.

## License

MPL 2.0, see `LICENSE`. Per-file copyleft: the engine can be used inside a program under other
terms, but changes to these files stay under the MPL.

## Third-party

raylib is under zlib/libpng (`raylib/LICENSE`). The UI font is GNU Unifont under the SIL Open Font
License (`core/fonts/`). The test character in `tests/integration/core` is CC0. raylib's source is
unmodified; the build only passes it different flags.
