# The simulation world

`core/mealy_tick.h` is the engine's fixed-tick simulation: a `TrenchWorld` of generational rows,
bulk C99 kernels, and row-isolated reactive handlers. It is 100% headless — `libtrench_sim` links
no raylib, GL or X11 — so a dedicated server runs the same world a client draws.

## Rows and handles

The world holds fixed-capacity column tables: bodies, renderables and iso actors, plus the
generated `tf_*` kinds beside them (`core/trench_schema_gen.h`). A row is named by a packed
generational handle — `trench_handle_pack(gen, slot)` — so a stale handle fails
`trench_body_alive` instead of naming a recycled row. Spawn with `trench_body_spawn`, write
columns directly, and let the kernels do the bulk work:

```c
TrenchWorld world;
trench_world_init(&world);
uint32_t h = trench_body_spawn(&world.bodies);   /* a packed generational handle */
uint32_t slot = trench_handle_slot(h);
world.bodies.col_pos_x[slot] = 0;                /* Q10 fixed-point world units */
world.bodies.col_next_think_tick[slot] = 1;      /* wake on tick 1 */
```

## One tick, two strata

`trench_world_step(&world, inputs, input_count, dt_q10)` advances one fixed tick:

1. **Stratum 1** — bulk kernels integrate velocity and advance timers over whole columns, with no
   per-row callbacks and no allocation.
2. **Stratum 2** — rows whose inbox or `next_think_tick` came due wake through `body_handler`, one
   row at a time. A handler sees only its own row (`TrenchRowCtx`) and may only append to the
   command and FX queues; spawns, destroys, reparents and sends become commands applied after the
   tick, so no handler can mutate another row mid-step.

Inputs are `TrenchInputCmd` samples (player id, buttons, Q10 move axes, yaw/pitch) stamped with the
tick they belong to. Effects leave through `fx_queue` for the presentation layer to drain; the
simulation never draws.

## Drawing and networking

A client draws from the world's columns directly, interpolating between the previous and current
tick with the alpha `Draw` receives. For networked play, `core/mealy_net.h` wraps the world: the
host is the single authority that steps it, snapshots go into a `TrenchWorldRing`, and
`trench_world_ring_write_delta` / `read_delta` send bit-exact differences against an acknowledged
baseline. See [networking](networking.md).

Game rules usually live in Scheme rather than C: `TrenchScriptMealy` installs itself as the
world's `body_handler` and calls the game's `on-body-tick` per woken row. See
[scripting](scripting.md) and `gameplay/README.md`.