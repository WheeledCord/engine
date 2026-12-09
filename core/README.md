# Core

Modules are ordinary C translation units, built into seven modular archives in `build/core/`
(`libtrench_sim.a`, `libtrench_audio.a`, `libtrench_render_gl21.a`,
`libtrench_fps.a`, `libtrench_iso.a`, `libtrench_script.a`,
`libtrench_authoring.a`). Public headers expose raylib-native types. Core includes only its own
files, raylib and system headers; only the authoring tools (`model_import`, `file_dialog`,
`sprite_bake`, `uv_bake`) may reach each other or vendor/ufbx and
vendor/tinyfiledialogs, and `libtrench_sim` links with no raylib, GL or X11 at all.

- `engine`: window lifetime, accumulator loop, project callback signatures and input buffering.
- `timer`: a countdown that reports a timeout, then starts again unless it is one-shot.
- `mealy_tick`, `mealy_net`: the fixed-tick simulation world. `mealy_tick` holds the generational
  body/renderable/iso-actor tables, integrates velocity and timers in bulk C99 kernels, then wakes
  rows whose inbox or think-tick came due through a row-isolated handler that may only touch its
  own row and append commands; `mealy_net` snapshots the world into a ring and writes/reads
  bit-exact deltas between ticks. `trench_schema_gen` and `trench_verified` carry the generated
  column metadata and the checked slice/quantization algebra underneath.
- `canvas`: skinless 2D auto-layout and reverse-Z pointer hit-testing, 100% headless. A fixed
  arena holds a tree of styled boxes (fixed, percentage, fit-children and grow sizes, padding,
  gaps, scroll offsets, nested scissor clips); a nonzero `zLayer` lifts a box out of the flow as
  an overlay at its parent's padded origin. `CanvasEnd` resolves exact rectangles and answers
  hovered/active/clicked per stable id — highest z wins, ties go to the latest submission — so
  games render any custom art over the layout.
- `network`, `net_clock`: multiplayer transport and clocks. `network` is the ENet transport;
  `net_clock` the fixed server tick, a separate snapshot rate, and the client's interpolation
  clock that draws the world in the past. See `docs/user/networking.md`.
- `waypoints`: a fixed-capacity point graph -- up to 256 points, 8 links each -- with shortest-path
  queries by summed straight-line edge distance (A*, as Godot's AStar3D). A project builds its own
  graph over it and asks for the next hop or the whole route between two of its points.
- `capabilities`: enforces exactly what the project declared in `CoreRequirements` and nothing else.
  A project that declares nothing boots with no probe and no shader compiled; declaring
  `gpuSkinning`, `renderTargets` or `sampleableDepth` is what makes core demand and test them.
  Anything declared and unavailable is fatal — there is no fallback renderer.
- `file`, `shader`: checked disk reads, atomic saves and table-driven GLSL 120 shader loading.
  `CoreAtomicBegin`/`CoreAtomicCommit` write beside the destination and rename over it once the
  bytes are on disk, so a save that fails leaves the previous file untouched. `CoreSetDataRoot`
  names where the engine's own files live so a binary started from another working directory still
  finds them; `CoreResolvePath` leaves absolute paths and files present in the working directory
  alone, so a project can override an engine file by shipping its own.
- `frame_uniforms`: caller-declared names/types/counts, cached locations, per-frame value binding.
  Missing uniforms are skipped. Textures take units of their own above the ones raylib uses for
  material maps and its batch, so a bound frame texture stays bound across every world draw; a card
  without the units fails the declaration instead of sampling something else.
- `render_target`: colour/depth FBO construction and destruction.
- `world_draw`: model-instance drawing with optional shader override across material slots.
- `mesh_builder`: explicit position/normal/UV emission, quad helpers and directional mapping math.
- `skeleton`: hierarchy, local/global pose conversion, posed-pivot rotations, chain collapse and raymath skin matrices.
- `animation`: per-instance playback, explicit FPS, frame sampling, quaternion pose blending, aim and GPU pose upload.
- `playback`: where a clip has got to after a given time -- frame, and the pair either side of it
  for blending. Skeletal animation and sprite sheets both ask it, so neither of them owns the rule
  and the two cannot answer differently.
- `sprite_sheet`: a grid atlas played frame by frame, its plain-text sidecar, and the ground anchor
  saying where in a cell its subject's feet are, so a drawer never has to guess at the offset. Any
  producer will do: baked out of 3D, hand-drawn, whatever fills the grid. `SpriteAnim` keeps the
  clock, as Actor does for skeletons. Loading finds each frame's opaque rectangle, and draws cover
  only that where the result is pixel-identical (`SpriteSheetCanTrim`: zoom 1 or 2, unrotated), so a
  cell's transparent margin costs no fill.
- `particles`: a fixed-capacity pool of physically simulated billboards -- age, gravity, drag,
  curl-noise turbulence, an optional pull toward an anchor and a rotation spin-up -- with a `step`
  hook run after each particle moves and a `look` hook that can replace a particle's drawn size,
  colour, up vector or rotation. A game owns what a `kind` means, its textures and its presets; the
  pool only ages, pushes and draws them.
- `iso_grid`: the two grids Fallout 1/2 lay over the same ground -- a square tile grid for the floor
  and a hex grid twice as fine for everything that moves -- in their own trimetric projection, which
  leans rather than mirroring. Screen conversion both ways, hex neighbours, distance and facing,
  the cell outlines that tile exactly, and the far-to-near order an isometric scene must be painted
  in. No camera and no map size: those belong to a project.
- `iso_map`: a map on those two grids, as Fallout's mapper and RPG Maker lay one out: a floor
  tile per tile, path tiles per hex over it (their outline worked out per pixel from the hexes
  around, a smooth wandering edge rather than a hexagonal one), solid blocks stacked on tiles,
  connected walls one per tile (cardinal neighbours as in OpenRA's wall connector; adjustable
  thickness and placement, with filled regions). Walls reuse the top and side surfaces of an
  ordinary block sheet as clipped textured polygons; no complete-mask sprite sets are needed.
  Styles referring to an existing block share its atlas. Legacy 16-frame wall sheets still work
  when width is zero. Wall topology is cached and navigation conservatively intersects whole
  hex cells with the wall footprint. Roofs sit over tiles (a building's roof found by flood fill,
  as Fallout hides one; a pitched roof autotiles its slopes and ridge), props have hex footprints,
  and objects are left for a game to spawn. A tileset names the kinds; maps store them by name. The ground is
  composited once into point-filtered chunk textures (512 texels, 256 where the device's texture
  limit is under 1024) and refreshed only where edited; `IsoFog` is the map's edge fog, built the same
  way from the bounds alone (clear a given number of tiles in, dithered by `PixelDitherDensity`) and
  drawn around its exactly computed clear middle; blocks come as
  two slices (as do walls) sorted on their own hexes so characters beside them sort correctly. `Tools/map-editor`
  edits these.
- `sprite_bake`: the pixel-art bake -- a toon pass and a world-normal pass through the same camera,
  Floyd-Steinberg over the bands between light and shadow, more toward a wall's foot when ground
  shade is on (a height pass says how high each pixel is) -- plus planar cast shadows and a live draw
  with the same shaders, texture clean-up (median denoise, blur, flatten, brightness, median-cut
  colours) and median-cut palette reduction. `Tools/sprite-baker` and `Tools/sprite-maker`
  both use it, so everything baked shares one look.
- `model_import`: any model in metres, Y up: FBX and OBJ through ufbx (vendor/ufbx), which converts
  units and axes in the geometry and the animation curves alike -- the centimetre armature of a
  Mixamo download included -- and glTF, IQM, M3D and VOX through raylib. Skeletons come out with
  parents first and unweighted end bones dropped to fit the bone budget; clips can be held in place
  and added from other files by bone name, their root motion carried relative to the source's rest.
- `file_dialog`: the system's Open, Save and Choose Folder dialogs for tools, through
  tinyfiledialogs (vendor/tinyfiledialogs): native on Windows and macOS, zenity or kdialog on Linux.
  Blocking, as those dialogs are; a queued answer lets scripted checks go through it with no window.
- `fps_camera`: movement smoothing, accepted-distance gait, footfall events, breath/bob and viewmodel sway. Input mappings and collision/terrain policy belong to callers.
- `viewmodel`: one scoped projection/depth function and camera-space transform helper.
- `transform`: local/world movement, rotation, conversion and bounded turning. Forward is +Z, up
  +Y, right -X, matching FpsCamera, ActorLookAt and glTF models. [Usage](TRANSFORMS.md).
- `collision3d`: a fixed-capacity set of Models with layers and a caller tag, and a closest-hit ray
  query over their meshes -- the 3D counterpart to `collision2d`'s shape queries. It stores each
  Model pointer, so a query always sees that model's current transform and meshes.
- `font`: the compiled `.font_c` runtime font. The container is verified headlessly, the glyph
  arrays are copied out, and the RGBA8 atlas uploads as one point-filtered texture. Glyph lookup
  is a binary search over ascending codepoints; UTF-8 text draws and measures with a `?` fallback,
  `\n` line breaks and fontSize/baseSize scaling. A solid white texel inside the same atlas
  (`whiteRec`) is what `CoreFontDrawRect` and `CoreFontDrawNineSlice` stretch, so text and solid
  rectangles batch into a single rlgl draw call. `CoreFontLoadDefault` finds the bundled GNU
  Unifont beside the binary or in an installed SDK.
- `pixel_draw`: integer-world-pixel lines and paths. Pixels are 1×1 world quads, so a camera's
  zoom scales their stair steps and width exactly like point-filtered sprite texels. Closed paths
  blend each shared corner once. This is opt-in; ordinary smooth line rendering is unchanged.

The project owns its config and defines `Init`, `FrameInput`, `Update`, `Draw`, `Shutdown` callbacks. `EngineRun` owns the loop. `Draw` runs inside `BeginDrawing`/`EndDrawing`; it receives interpolation alpha, never simulation time advancement. Shutdown also handles partially completed initialization.

`gameplay/` sits above core and may include its headers; project code may include either layer. Core's
dependency guard rejects actual compiler dependencies on gameplay, projects, or legacy root headers.

With `fixed_dt>0`, Update runs zero or more times and alpha is the remaining accumulator fraction. With `fixed_dt=0`, Update runs once with elapsed time and alpha is 1. `max_frame_dt=0` disables time clamping; a positive value explicitly caps catch-up time and logs when applied.

Input is sampled once per rendered frame. Mouse deltas/wheel accumulate until an update consumes them. Press/release edges are OR-latched through frames with no update, delivered on the first subsequent Update, then cleared; later updates see held states with no repeated edges or deltas. Multiple presses before any update coalesce into one edge. `FrameInput` sees raw frame input for window/cursor controls, not simulation events.

A project that wants pointer routing supplies `CaptureInput`: it sees the raw frame input during
drawing and returns an `EngineInputCapture` saying what the interface consumed, which the runner
filters out of gameplay input. A skinless `TrenchCanvas` (see `canvas` above) is the headless way
to decide that: lay out the HUD, ask `CanvasCapturesMouse`, and report the capture. There is no
built-in widget chrome; games draw their own art over the computed rectangles.

Fonts ship compiled: `core/fonts/unifont-17.0.04.bdf.font_c` is a verified container of glyph
rects and an RGBA8 atlas, loaded by `core/font.h` with no BDF parsing at runtime. Projects can
compile their own `.font_c` or load any compiled font by path; the default candidates resolve
through the data root, beside the binary and inside an installed SDK.

`EngineRun` sets the data root from `EngineConfig.engine_path`, or the executable's directory when
that is null, walking up until the engine's own `core/` data is in reach — an executable in a build
directory sits several levels below it. Shader and font loads resolve through it; writes
never redirect, since the caller is naming where the file should go.

Ownership: shader tables own loaded shaders; the uniform registry copies names but borrows shaders. MB transfers buffers to raylib when uploaded. Actor borrows its model, clips and aim-joint list, and owns its pose state. Call `ActorUploadPose` immediately before drawing each instance when models are shared. Models load through raylib's loaders; the engine's own formats are the sprite-sheet sidecar and the compiled binary asset containers (`.spr_c`, `.font_c`, `.rig_c`, `.map_c`). A `.rig` path first tries its sibling `.rig_c` compiled container, and a `.sheet`/`.sprite` sidecar its sibling `.spr_c`, falling back to the raw parser only when the compiled file is missing or invalid.

`make` always runs `tools/check_core_dependencies.py` on compiler-produced dependency lists for core sources and headers before compilation/linking. Relative, absolute and transitive includes escaping the allowed roots fail the build. The executable project includes only core headers and system C headers. This is build enforcement, not a sandbox against deliberately disabling the build rules.

Run instructions and verification live in `tests/integration/core/README.md`.

## Application authoring

`EngineConfigDefault()` supplies a 960×540 window, 60 FPS, a 1/60 fixed step and a 0.25 second catch-up
clamp. These are explicit defaults: overriding fixed_dt with zero still means variable-only, targetFps
zero means uncapped, and max_frame_dt zero means no clamp. No camera or GPU feature is assumed.
All EngineProject callbacks are now optional; absent Update keeps running, absent Draw leaves the
application clear colour. Invalid configuration logs a reason before returning failure.

`idleFps` and `backgroundFps` optionally lower the frame limit (zero disables each policy). Background
means unfocused or minimized. Idle means no keyboard, mouse, text or resize activity for 250 ms and
an application `NeedsContinuousFrames` callback returning false. Input restores the normal limit;
fixed updates still consume elapsed time. Animation, exports and tests can keep continuous frames.
The lower limits never raise an already lower `targetFps`.
Tools can also opt into `waitWhenIdle`: EndDrawing waits for window/input events instead of polling
when the application reports no continuous work. Mouse/key/window events wake it immediately. The
callback must keep returning true for animation, text cursor blinking, pending work or deadlines;
external jobs must likewise keep frames running until completed. This option defaults to false.

`IsoMapQueryCache` caches collision grids and roof regions using keys from their source contents.
Zero-initialise it, call `IsoMapCachedBlocking`/`IsoMapCachedRoofRegion`, and release it with
`IsoMapQueryCacheFree`. Returned buffers are borrowed. Resizes, undo, direct map-array edits and
changed tileset blocking/footprints automatically invalidate the relevant result. Allocation failure
returns NULL. This avoids rebuilding collision or flood-filling a stationary actor's roof each frame.

`EngineApplicationDefault()` combines config, callbacks, context and clear colour. Run it with
`EngineRunApplication` from your own `main`, or define only `EngineApplicationMain(argc, argv)`: the
standard `main` in `core/entry.c` is part of libtrench_render_gl21, and the linker takes it only when a program has
no `main` of its own. Returning a descriptor
does not extend the lifetime of its pointers: use static state or otherwise retain it for the run.
Games are built with `engine-build` from an `engine.project` manifest; see the root README.

A complete core-only moving rectangle needs no initialization callback:

```c
#include "core/engine.h"
static float x;
static bool Update(void *context, double dt, const EngineInput *input)
{
    (void)context;
    if (input->down[KEY_D]) x += 100 * (float)dt;
    return !input->pressed[KEY_ESCAPE];
}
static void Draw(void *context, float alpha)
{
    (void)context; (void)alpha;
    DrawRectangle((int)x, 100, 24, 24, WHITE);
}
EngineApplication EngineApplicationMain(int argc, char **argv)
{
    (void)argc; (void)argv;
    EngineApplication app = EngineApplicationDefault();
    app.config.fixed_dt = 0;
    app.callbacks.Update = Update;
    app.callbacks.Draw = Draw;
    return app;
}
```

## Input actions and capture routing

`core/input.h` retains EngineInput's raw keys, mouse and text. InputAction borrows a binding array;
InputActionRead supplies held/pressed/released state, InputAxis combines two actions, and InputVector
limits digital diagonals to length one. Bindings currently support keyboard and mouse buttons; changing
the binding array changes the mapping without changing behaviour code. No allocation or name lookup
occurs during queries. Alternate bindings do not retrigger an action already held by another binding.
As with raw EngineInput, multiple transitions within a pending interval coalesce; event ordering is not
preserved. A press and release before the next update are both reported.

`CoreMouseCaptureUpdate` owns relative pointer capture for first-person and free-look views. Call it
once per rendered frame with whether gameplay currently wants the pointer; use only its returned
delta. It releases capture while the window is unfocused and suppresses cursor rebasing after focus,
fullscreen, or size transitions. Call `CoreMouseCaptureRelease` before destroying the window.

Applications that route input to an interface supply `CaptureInput`. The runner calls it once per
rendered frame with the raw input snapshot and combines its returned capture flags with the frame:
captured keys, buttons, edges and deltas are filtered out of what Update sees, so a click used to
dismiss an interface element does not also activate gameplay. Captured edges/deltas are discarded,
not replayed after dismissal; held keys resume after capture ends. With zero updates, uncaptured
edges/deltas accumulate; with multiple updates, they drain after the first update while held state
remains available to all updates. `FrameInput` always receives the raw snapshot.

## Model import texture overrides

`ModelImport` loads FBX/OBJ material images through ufbx and GLB/glTF images through raylib.
FBX texture nodes are resolved to their first usable file image (not a layered-shader evaluator);
embedded PNG/JPEG signatures and relocated Windows filenames are handled. Import reports include
the number of textured materials, including zero when the source has no images.

`ModelImportSetAlbedo(imported, path)` replaces all base-colour maps with an importer-owned
image, keeps UVs/geometry/animation intact and uses a white material tint. NULL/empty restores
the exact imported maps and tints. A failed load leaves the active appearance unchanged.
`ModelImportFree` also frees any active override; callers must not unload these textures directly.
Other material channels are not overridden. References: Godot `modules/fbx/fbx_document.cpp:126-136,
1053-1075`; raylib `src/rmodels.c:1193-1210` documents model/texture lifetime separation.

Sprite baking uses geometric normals, the imported base colour, the existing lighting bands and
Floyd–Steinberg dither. Imported normal/AO maps do not override that style, and baking does not
silently change a model's texture sampler. Texture cleanup and source-colour palette reduction
remain separate, explicit import operations.

An authored scene plate can set `backdrop 1` in its `.prop` sidecar. Collected map pieces carry
that role so frontends draw them after terrain and before standing objects. Collision remains
independent (`blocking`, footprint and map collision paths). Ordinary props default to standing
pieces; backdrops do not need a second copy of their texture for each placed object.
