# Scripting

Games are scripted in Scheme, through the s7 interpreter, directly over the fixed-tick simulation
world (`core/mealy_tick.h`). `TrenchScriptMealy` is the frontend: one interpreter instance per
world, zero process-global state, and no raylib, GL or X11 dependency — `libtrench_script` links
against `libtrench_sim` alone and runs headlessly.

```
script_mealy.c        the frontend: handles, column access, builtins, loading and reload
script_mealy.h        the C embedding contract
trench_schema_gen.scm generated kind-id constants and the *trench-schema* alist (do not edit)
```

The script-facing API is the `s7_define_function` registrations in `script_mealy.c` themselves.
`make script-api` parses them, together with the generated schema constants, into
`build/<BUILD>/script-api.md` and `script-api.json` (via `tools/write_script_api.py`); the SDK
ships both beside the headers. There is no separate binding table to keep in sync.

## Rows as handles

Every engine row — a body, renderable, iso actor, or a registered game extension kind — is a
packed `trench-handle` c-object. The handle's generation and slot live in the c-object's value
pointer, so wrapping a row allocates nothing and collecting one frees nothing.

```scheme
(define me (body-spawn! 0 0 0 0))   ; x y z flags, in Q10 world units
(handle-alive? me)                  ; #t until the row is destroyed and its slot reused
(handle-kind me)                    ; 'body, 'renderable, 'iso_actor, or #f
(me 'pos_x)                         ; read a column
(set! (me 'pos_x) 1024)             ; write one
(body-world-pos me)                 ; (list world_x world_y world_z), hierarchy resolved
```

Field names are interned once at open, so a read or write matches a column by symbol pointer
equality, never by string comparison. HANDLE-typed fields (`parent`, `body`) come back as handles
of the kind the schema says they point at.

## Thinking: stratum 2

`trench_world_step` integrates velocity and timers in bulk C99 kernels (stratum 1), then wakes the
rows whose inbox or `next_think_tick` came due (stratum 2). For each woken row the frontend calls
the game's `on-body-tick`, looked up in the game environment:

```scheme
(define (on-body-tick self inbox? timer?)
  ; self is the woken row's handle; inbox? says a send! arrived, timer? a think-tick came due.
  (set! (self 'pos_x) (+ (self 'pos_x) 1024))
  (set! (self 'next_think_tick) (+ (world-tick) 1)))
```

A one-argument `(define (on-body-tick self) ...)` works too. While a handler runs, the row is
isolated: `set!` may only touch the row's own columns, and `body-spawn!`, `destroy-body!`,
`reparent-body!`, `send!` and `emit-fx!` become commands applied after the tick, never mutations
of another row mid-handler. `ctx-dt-q10`, `ctx-inbox-tag`, `ctx-input-count` and `ctx-input`
describe the tick; outside stratum 2 they answer `#f`. `set-awake!` and `mark-teleported!` are
stratum-2 only.

## Builtins

World and rows:

| Call | Meaning |
| --- | --- |
| `(world-tick)` | the current tick |
| `(body-spawn! x y z flags)` | a new body handle, or `#t` inside stratum 2 (a command) |
| `(renderable-spawn! body mesh-id tex-id shader-id)` | a renderable attached to a body |
| `(iso-actor-spawn! parent hex-q hex-r elevation)` | an iso actor on the hex grid |
| `(handle-alive? h)` / `(handle-kind h)` | liveness and kind of a handle |
| `(body-world-pos h)` | `(list x y z)` with the parent hierarchy resolved |
| `(send! target tag)` | wake the target with a message tag |
| `(destroy-body! target)` / `(reparent-body! target parent-or-#f)` | queued structural changes |
| `(emit-fx! type x y z param)` | queue an effect event for the presentation layer |
| `(set-awake! bool)` | keep this row awake or let it sleep (stratum 2) |
| `(mark-teleported!)` | mark this row as teleported (stratum 2) |
| `(ctx-dt-q10)` / `(ctx-inbox-tag)` / `(ctx-input-count)` / `(ctx-input i)` | this tick's context |
| `(world-bodies)` | every live body handle, ascending slot order |
| `(world-save! path)` / `(world-load! path)` | save or transactionally load a schema-checked `TWLD` world snapshot (outside stratum 2) |
| `(ext-spawn! kind-id)` | spawn a row in a registered extension table (outside stratum 2) |
| `(ext-destroy! h)` | destroy an extension row (outside stratum 2) |
| `(ext-alive? h)` | whether the extension handle names a live row (safe in stratum 2) |
| `(world-ext-handles kind-id)` | every live handle of a registered extension kind, ascending slot order |

Canvas (requires `TrenchScriptMealyBindCanvas`; every call errors cleanly when unbound):

| Call | Meaning |
| --- | --- |
| `(canvas-id name)` | the stable FNV-1a id of a string or symbol |
| `(canvas-begin! w h mx my down? pressed? released?)` | start a layout frame |
| `(canvas-box-begin! id . plist)` | open a box; style pairs `'axis 'width 'height 'grow 'pad 'pad-left 'pad-top 'pad-right 'pad-bottom 'gap 'scroll-x 'scroll-y 'z 'clip 'interactive` |
| `(canvas-box-end!)` | close the innermost open box |
| `(canvas-end!)` | resolve layout, clips and pointer state |
| `(canvas-rect id)` / `(canvas-clip id)` | `(list x y w h)` of a box / its scissor clip; zeros when unknown |
| `(canvas-hovered? id)` / `(canvas-active? id)` / `(canvas-clicked? id)` | reverse-Z pointer state |
| `(canvas-captures-mouse?)` | whether any box is hovered or active |

Loading and errors: `trench-load`, `trench-read`, `trench-eval` and `trench-invoke` are prelude
procedures; `trench-on-error` reports a caught script error and lets the engine carry on.

## Schema constants

`trench_schema_gen.scm` is generated beside the C schema (`core/trench_schema_gen.h`) and loaded
at open: the `TRENCH_*_KIND_ID` constants and `*trench-schema*`, an alist of every kind's id,
capacity and networked fields. When the file does not resolve (a minimal install), the kind-id
constants are defined directly from the C headers instead.

## Embedding from C

```c
TrenchWorld world;
TrenchUnitTable units;
trench_world_init(&world);
trench_world_register_table(&world, &trench_unit_vtable, &units, NULL); /* optional game kinds */
TrenchScriptMealy *script = TrenchScriptMealyOpen(&world);   /* installs world.body_handler & syncs tables */
TrenchScriptMealyBindCanvas(script, canvas);                 /* optional, any time */
TrenchScriptMealyLoad(script, "scripts/main.scm");
/* ... trench_world_step(&world, inputs, count, dt_q10) each fixed update ... */
TrenchScriptMealyClose(script);
```

Extension tables registered before `TrenchScriptMealyOpen` are synced automatically (`TRENCH_<KIND>_KIND_ID`
constants, kind/field symbols, and cross-table `(handle "<target>")` bindings); if you register more
tables later, call `TrenchScriptMealySyncTables(script)`. Inside Stratum 2 (`on-body-tick`), scripts
can read extension fields and call `ext-alive?` / `world-ext-handles`, while mutations (`set!`,
`ext-spawn!`, `ext-destroy!`) are refused to preserve row isolation.

`TrenchScriptMealyLoad` loads into the game environment, a sublet of the rootlet, so the prelude
and builtins stay reachable. `TrenchScriptMealyReload` loads into a fresh environment and swaps it
in only on a clean load — a failed reload leaves the running game untouched, and the world itself
is never touched by either, so authoritative state persists through success and failure. Paths
resolve through the data root (`core/file.h`), beside the binary, or absolutely.