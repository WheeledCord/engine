# Tools

`check_core_dependencies.py` keeps core's includes inside core, raylib and the system, and keeps the
runtime out of the authoring tools: only `model_import`, `file_dialog`, `sprite_bake`
and `uv_bake` may include each other or vendor/ufbx and vendor/tinyfiledialogs. The build runs it
before compiling anything.

`write_engine_pc.py` writes the modular `.pc` files for an SDK tree — one per module archive, plus
the `engine-core` runtime umbrella (core without the gameplay modules) and the full `engine`
umbrella — with the paths that tree was put at and the engine revision it was
built from, so anything built against it can name the engine it used. `make sdk` and `make install`
both call it, which is why an SDK works from wherever it is.

`engine_build.py` and `engine_new.py` are installed into an SDK as `engine-build` and `engine-new`
(alongside `trench-gen` when built). They are the whole of a project's build: `engine-new` starts
one, `engine-build` reads its manifest, finds the SDK, compiles any `schema/*.schema.scm` files
through `trench-gen --schema` into `build/gen/<stem>_schema_gen.{h,c}` (failing on schema or
stratum read/write hazards), and produces a static binary with the project's content and the
engine's runtime data beside it.

`write_script_api.py` writes Markdown and JSON from the `s7_define_function` registrations in
`gameplay/script/script_mealy.c` and the generated schema constants. Run `make script-api` to
create both in the build directory; `make sdk` packages them under `share/engine/docs/`. The
registrations are the one contract for the runtime bindings and their reference.
