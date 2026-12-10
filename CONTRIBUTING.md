# Contributing to Trench Engine

Thank you for improving the engine. Keep a change small enough that it can be reviewed, built, and
reverted independently. Discuss a new subsystem or a change to an established public contract before
writing a large implementation.

## Before sending a change

1. Build and run `make smoke` (and `make integration` when changing rendering, windowing, or shaders).
2. Add a regression check in `tests/regression/main.c` for a bug fix, and success plus
   expected-failure coverage for a feature.
3. Update documentation as part of the same logical commit or pull request.
4. Use a clear imperative commit subject, such as `Add frustum sphere culling` or `Script: Reject writes to a foreign row`.

## Documentation is part of the change

Update documentation when a change affects a public API, authoring workflow, visible behaviour,
configuration, file format, compatibility requirement, limitation, build/deployment process, or
contributor workflow. A behaviour-preserving internal refactor needs no user guide update, but does
need developer documentation when it changes an invariant, ownership/lifetime rule, architecture, or
maintenance workflow.

For a public C API, update its `/** ... */` documentation block in the public header in the same
change. The block must describe each added or changed function's purpose, arguments, return/failure
behaviour, ownership, and relevant limitations.

Do not describe an unfinished feature as supported. Record deliberate limits in the relevant guide or
in [docs/reference/compatibility.md](docs/reference/compatibility.md).

## Engine standards

- `core/` may depend only on core, raylib, ENet, and system headers. It must not depend on
  `gameplay/` or a project (`make boundary` enforces this).
- `libtrench_sim.a` and `libtrench_script.a` must remain 100% headless with zero raylib, GL, or X11
  link dependencies (`make purity` enforces this).
- The engine provides genre-agnostic systems; games provide their rules, content, and `.schema.scm`
  extension tables.
- Public APIs must state ownership, lifetime, failure behaviour, and cleanup responsibility.
- Do not add hidden process-wide game state. Pass project state through the documented context.
- Preserve the OpenGL 2.1 / GLSL 120 contract unless a deliberate, documented compatibility change
  is accepted.
- Treat every game-usable simulation/layout capability as script-facing by default. Add its
  `s7_define_function` binding in `gameplay/script/script_mealy.c` and document it in
  `gameplay/script/README.md`. Never expose raw pointers or platform handles; document intentional
  omissions in `gameplay/script/README.md`.
- Exercise new builtins and columns from `tests/headless_sim/main.c`, `tests/integration/gameplay/main.c`,
  and `tests/regression/main.c`, including success and expected-failure cases, and verify with
  `make smoke`.

Read the [developer documentation](docs/developer/index.md) before changing engine internals.
