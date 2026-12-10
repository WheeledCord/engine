# Build and run a first project

Trench Engine is a C99 engine built on raylib and currently supports the Linux/X11 build described
in the repository README. Install a C99 compiler, `make`, `git`, `pkg-config`, and the X11/OpenGL
development packages required by raylib (no Python required).

```sh
git clone --recurse-submodules https://github.com/WheeledCord/engine.git
cd engine
make smoke
```

`make smoke` builds the 4 static archives (`libtrench_sim.a`, `libtrench_render.a`,
`libtrench_audio.a`, `libtrench_script.a`), checks headless archive purity, runs the headless,
gameplay, and regression checks without a display, and smoke-tests the `pkg-config` SDK.
`make integration` runs the graphical checks and needs a working X display.

To build a game outside this repository, stage or install the SDK and compile with standard `make`
or `cc` using `pkg-config`:

```sh
make install PREFIX=~/.local

PKG_CONFIG_PATH=~/.local/lib/pkgconfig cc -std=c99 -O2 \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --cflags engine) \
  main.c \
  $(PKG_CONFIG_PATH=~/.local/lib/pkgconfig pkg-config --libs engine) \
  -o mygame
```

For a headless dedicated server with zero raylib, GL, or X11 dependencies, link `engine-sim`
(or `engine-script` for Scheme scripting) instead of `engine`.

Next: [create an application](application-loop.md).
