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
- `core/trench_schema_gen.h` / `core/trench_schema_gen.c` — one columnar table per kind
  (`TrenchBodyTable`, `TrenchRenderableTable`, `TrenchIsoActorTable`, `TrenchTfGameTable`,
  `TrenchTfSoldierTable`, `TrenchTfEnemyTable`, `TrenchTfShellTable`, `TrenchTfPropTable`) with
  spawn/destroy, generational slot reuse, networked snapshotting and bit-exact delta
  write/read. Compiled into `libtrench_sim.a` with `-DRAYMATH_STATIC_INLINE`: no raylib, GL,
  X11 or s7 symbols.
- `gameplay/script/trench_schema_gen.scm` — kind ID constants (`TRENCH_BODY_KIND_ID`, ...) and
  the `*trench-schema*` association list: each kind's name, kind id, capacity and its fields
  with their networked flags.

The generated files are checked in; a normal build never runs the generator.

## Usage

```sh
cd tools/trench-gen
lake build
./.lake/build/bin/trench_gen --core-dir ../../core --scm-out ../../gameplay/script/trench_schema_gen.scm
```

Flags (combinable):

- `--core-dir <path>` — write `trench_verified.h`, `trench_schema_gen.h` and
  `trench_schema_gen.c` into `<path>` (the engine's `core/`).
- `--scm-out <path>` — write `trench_schema_gen.scm` to exactly `<path>`.
- `--out-dir <path>` — standalone mode: write all four files into `<path>`. With no flags at
  all this defaults to `generated/`.

From the engine root, `make -f Makefile.core codegen` runs the whole chain (Lake build +
generation into `core/` and `gameplay/script/`). It is opt-in and needs the elan toolchain.

The headless test `tests/headless_sim/main.c` exercises the generated tables and the verified
algebra; run it with `make -f Makefile.core build/core/headless_sim_test` and
`DISPLAY= ./build/core/headless_sim_test`.
