# Regression checks

One check per bug that has been found and fixed in the engine, so none of them return unnoticed.
Each check asserts on a value read back in-process: a framebuffer pixel, a resolved rectangle, a
world/snapshot state, or a return code.

```sh
./build/core/regression_test           # headless and single-window behavioral regressions
./build/core/regression_test --runner  # checks requiring EngineRun / EngineApplication loop
```

The headless/windowed pass runs as part of `make smoke` (via `make test-regression`); the `--runner`
pass runs under `make integration`.
