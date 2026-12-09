# Engine verification

Nothing in this directory is a game project. These are fixtures and executable checks owned by the
engine, arranged by cost and dependency:

- `integration/gameplay/` is a non-graphical integration check for entities, scenes, systems, input,
  and transforms. Run `make test-gameplay`.
- `regression/` preserves behavioral checks for fixed bugs. Run `make test-regression`.
- `headless_sim/` links `libtrench_sim.a` alone — no raylib, GL, X11 or dl — and exercises objects,
  files, the hex grid, transforms, the net clock and rig loading with no display at all. `make smoke`
  runs it with `DISPLAY` unset.
- `integration/core/` needs a working X/GL display and verifies rendering, shaders, animation, UI,
  and render targets. Run `make integration`.

`make smoke` runs the gameplay and regression checks, the headless sim check, the `engine-build`
contract tests and `docs-check`; it is the routine pre-commit command.
`make full-check` adds every graphical and runner integration check. `make` itself only builds the
engine's nine module archives.

Keep fixtures small and specific to the behavior they verify. A playable showcase or a game belongs
outside this repository.
