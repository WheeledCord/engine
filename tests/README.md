# Engine verification

Nothing in this directory is a game project. These are fixtures and executable checks owned by the
engine, arranged by cost and dependency:

- `integration/gameplay/` — non-graphical integration checks for `input`, `transform`, `camera2d`,
  `collision2d`, `TrenchCanvas`, and `TrenchScriptMealy` (`s7` Scheme + extension tables). Run
  `make test-gameplay`.
- `regression/` — behavioral checks for fixed bugs (headless by default, plus `--runner` for
  window/loop checks). Run `make test-regression`.
- `headless_sim/` — links `libtrench_sim.a` alone (no raylib, GL, X11, or `dl`) and exercises
  `TrenchWorld`, generated `.schema.scm` tables, snapshot rings, delta codecs, `MealyNet`,
  `CoreNetClock`, `TrenchCanvas`, transforms, 2D collision, rig/binary asset containers, and
  `trench-gen` validation with `DISPLAY` unset.
- `integration/core/` — requires a working X/GL display and verifies GL 2.1+ rendering, shaders,
  `TrenchRenderQueue` / `DrawTrenchWorld`, animation, `TrenchCanvas` + `CoreFont`, and render
  targets. Run `make integration`.

`make smoke` runs `purity`, `test-gameplay`, `test-regression`, `headless_sim_test`, and `test-sdk`;
it is the routine pre-commit check. `make full-check` adds `integration`. `make all` builds the
engine's four static archives (`libtrench_sim.a`, `libtrench_render.a`, `libtrench_audio.a`,
`libtrench_script.a`).

Keep fixtures small and specific to the behavior they verify. Playable games belong outside this
repository.
