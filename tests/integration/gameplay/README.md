# Gameplay integration test

This is a non-graphical integration test linking against `core` and `gameplay/script` (`s7`).

```sh
make test-gameplay
```

It exercises input routing and `InputAction` latching, 2D/3D transforms, `CoreCamera2D` +
`Collision2DWorld`, `TrenchCanvas` + `TrenchScriptMealy` Scheme bindings, Stratum 2 row isolation
and error/reload hardening, and custom `.schema.scm` extension table registration and inspection
from Scheme.
