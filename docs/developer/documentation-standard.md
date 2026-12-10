# Documentation standard

Documentation serves two audiences:

- A **user guide** answers a task such as “build and link with `pkg-config`” with prerequisites,
  a complete minimal example, variations, and pitfalls.
- A **header contract** states the exact C API contract directly in `core/*.h` and
  `gameplay/script/*.h`.

Write a `/** ... */` block immediately above each exported declaration in public headers, with
`@brief`, one `@param` per parameter, and `@return`, plus ownership, lifetime, and failure
behaviour in the description.

Keep `README.md`, `core/README.md`, `gameplay/script/README.md`, `docs/reference/feature-catalogue.md`,
and `docs/user/*.md` synchronized with code changes in the same commit. When adding a new
script-facing capability in `gameplay/script/script_mealy.c`, document the builtin (or intentional
C-only boundary) in `gameplay/script/README.md`. Do not describe an unfinished feature as
supported; record deliberate limits in `docs/reference/compatibility.md`.
