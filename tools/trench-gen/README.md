# trench_gen

Verified code generator for the Trench engine's headless simulation schema, written in Lean 4
(`leanprover/lean4:v4.36.0`, built with Lake).

`TrenchGen/Spec.lean` is the locked formal specification and `TrenchGen/Proofs.lean` discharges
every invariant in it without `sorry` (generational handles, draw-key ordering, snapshot delta
algebra, the Q10 wire quantizer, overflow-safe binary validators, stratum read/write
disjointness). Both files are audited by SHA-256 — do not edit them. `TrenchGen/EngineSchema.lean`
declares the engine's kinds and kernels, `TrenchGen/EmitC.lean` emits the C and Scheme output,
and `Main.lean` is the command-line driver.

## Generated files

- `core/trench_verified.h` — the proven algebra as `static inline` C99: handles, draw keys,
  delta masks, Q10 quantizer, binary validators, bitstream reader/writer.
- `core/trench_schema_gen.h` / `core/trench_schema_gen.c` — one columnar table per built-in
  engine kind (`TrenchBodyTable`, `TrenchRenderableTable`, `TrenchIsoActorTable`) with
  spawn/destroy, generational slot reuse, networked snapshotting, bit-exact delta
  write/read, and a `TrenchTableVTable` descriptor. Compiled into `libtrench_sim.a` with
  `-DRAYMATH_STATIC_INLINE`: no raylib, GL, X11 or s7 symbols.
- `gameplay/script/trench_schema_gen.scm` — kind ID constants (`TRENCH_BODY_KIND_ID`, ...) and
  the `*trench-schema*` association list: each kind's name, kind id, capacity and its fields
  with their networked flags.

The generated engine files are checked in; a normal engine build never runs the generator.

## Game extension schemas (`--schema`)

Games declare their own columnar tables in `schema/*.schema.scm` and compile them with
`trench-gen --schema` (or let `engine-build` invoke it automatically):

```scheme
(kind "unit" 4 64
  ("owner"      (handle "body") #t "0u")
  ("pos_x"      q10             #t "0")
  ("hp"         i32             #t "100")
  ("walk_phase" f32             #f "0.0f"))

(stratum "unit_stratum"
  (kernel "k1" (reads ("unit" "hp")) (writes ("unit" "walk_phase"))))
```

- `kind-id` must be in `4..255` (kinds `1..3` are reserved for the engine); `capacity` must be
  `> 0`, `<= 1048576`, and a multiple of `64`.
- Supported field types: `bool`, `i32`, `u32`, `f32`, `vec2`, `vec3`, `quat`, `color`, `q10`,
  and `(handle "<target>")`.
- Each field specifies `networked?` (`#t` or `#f`) and an optional C default expression.
- Any `(stratum ...)` block is checked by `stratumValid` for kernel read/write disjointness;
  hazards fail code generation with a non-zero exit code.

At runtime, games allocate storage for the generated `Trench<Kind>Table` struct and register it
against a `TrenchWorld`:

```c
TrenchUnitTable units;
trench_world_register_table(&world, &trench_unit_vtable, &units, NULL);
```

Pass a 16-byte aligned (`TRENCH_ALIGN16` or `calloc`) buffer of
`trench_ext_ring_bytes(&trench_unit_vtable)` bytes as the fourth argument when using
`TrenchWorldRing` or `MealyNet` snapshot replication.

## Usage

```sh
cd tools/trench-gen
lake build
./.lake/build/bin/trench_gen --core-dir ../../core --scm-out ../../gameplay/script/trench_schema_gen.scm
```

Flags (combinable):

- `--schema <path.scm>` — parse, validate, and compile a game extension schema into
  `<stem>_schema_gen.{h,c}` (requires `--header-out` + `--source-out`, or `--out-dir`).
- `--header-out <h>` / `--source-out <c>` — exact output paths for `--schema` C codegen.
- `--core-dir <path>` — write `trench_verified.h`, `trench_schema_gen.h` and
  `trench_schema_gen.c` into `<path>` (the engine's `core/`).
- `--scm-out <path>` — write `trench_schema_gen.scm` to exactly `<path>`.
- `--out-dir <path>` — standalone mode: write generated files into `<path>`. With no flags at
  all this defaults to `generated/`.

From the engine root, `make -f Makefile.core codegen` runs the whole chain (Lake build +
generation into `core/` and `gameplay/script/`). It is opt-in and needs the elan toolchain.

The headless test `tests/headless_sim/main.c` exercises the generated tables and the verified
algebra; run it with `make -f Makefile.core build/core/headless_sim_test` and
`DISPLAY= ./build/core/headless_sim_test`.
