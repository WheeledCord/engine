# Testing and regressions

Run `make smoke` for every engine change. It requires no display and verifies:

- `make purity` — confirms `libtrench_sim.a` and `libtrench_script.a` reference no GL/X11/raylib window or draw symbols;
- `make test-gameplay` — runs `tests/integration/gameplay/main.c` (input, transforms, 2D camera/collision, `TrenchCanvas`, and `TrenchScriptMealy` Scheme/extension-table tests);
- `make test-regression` — runs headless behavioral regressions in `tests/regression/main.c`;
- `headless_sim_test` — links `libtrench_sim.a` alone (with `DISPLAY` unset) and verifies `TrenchWorld`, extension tables, snapshots/deltas, `MealyNet`, `TrenchCanvas`, `bin_assets`, and `trench-gen --schema`;
- `make test-sdk` — stages the SDK and compiles/runs smoke binaries against `pkg-config` (`engine-sim` and `engine`).

Run `make integration` when changing rendering, windowing, or shaders; it runs
`core_integration --smoke` and `regression_test --runner` against a working X display. `make full-check`
runs both `smoke` and `integration`.

Add a regression check for every fixed bug. New features need success coverage and expected-failure
coverage where they validate input or capability requirements.
