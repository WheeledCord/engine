# Core integration test

This is an optional graphical integration test, not a game project. Run it from the repository root:

```sh
make integration
```

Or launch the built executable directly:

```sh
./build/core/core_integration
./build/core/core_integration --smoke
./build/core/core_integration --smoke --variable
./build/core/core_integration --smoke --slow-fixed
```

`--smoke` runs for a fixed frame count, asserts input accumulation, skeletal skinning/blending,
render target depth sampling, `DrawTrenchWorld` / `TrenchRenderQueue`, and `TrenchCanvas` +
`CoreFont` rendering, and exits nonzero on failure.

The build needs a C99 compiler, `make`, `git`, `tar`, and the Linux/X11/OpenGL development packages
used by raylib (zero Python required). A working X display is required to run it. It exports
raylib's committed source into `build/core/raylib/` and builds with `GRAPHICS_API_OPENGL_21`.

The character asset in `assets/` (`greenman.glb` by @iP, CC0; see `assets/LICENSE`) is loaded
using raylib's model/animation loaders.

## Known limits

GPU skinning (`CORE_BONE_CAPACITY` in `core/config.h`) and sampleable depth are required via
`CoreRequirements`; unsupported machines fail at startup with no CPU fallback.
