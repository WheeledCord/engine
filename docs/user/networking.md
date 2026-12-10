# Networking

A game says what is shared and what it means; the engine does the rest. `core/mealy_net.h`
replicates the fixed-tick simulation world with a single authority: the host steps it, clients
send inputs and commands and draw what arrives. Under it, `core/net_clock.h` keeps the server tick
and the client's interpolation clock, and `core/network.h` is the ENet transport. All of it is
headless — a dedicated server links no raylib, GL, or X11.

## A session

```c
static void Step(void *user, TrenchWorld *world, const TrenchInputCmd *inputs,
                 uint32_t input_count, uint32_t dt_q10)
{
    trench_world_step(world, inputs, input_count, dt_q10);   /* the game may add policy around it */
}

static const MealyConfig config = {
    .game_version = 3, .world_seed = 1234,   /* a joiner that differs is refused */
    .tick_rate = 60, .send_rate = 20,        /* 0 defaults to MEALY_TICK_RATE / MEALY_SEND_RATE */
    .step = Step,                            /* server only: the one place the sim advances */
    .allow_cmd = AllowCmd,                   /* the game's policy for client commands; NULL allows all */
};

MealyNet net = {0};
MealyNetHost(&net, &world, &config, 7431);              /* host: the authority, with the world */
/* or */ MealyNetJoin(&net, &clientWorld, &config, "10.0.0.2", 7431);

/* every frame, on both sides */
MealyNetStep(&net, dt);
```

The host is the server. Only its `step` callback advances the simulation; a joiner's world is
render-only (`MealyNetJoin` clears its body handler), so a client never steps, spawns, or destroys
on its own. `MealyNetPort` reads back the UDP port a host bound when given zero.

Joining is gated, as id Tech 3's connected / primed / active: the joiner says which game version it
runs; the server refuses a mismatch or a full session with a reason, or welcomes it with a player
id, the current tick, the world seed, and a schema hash. The hash is FNV-1a over the generated field
metadata, so two machines built from different schemas refuse each other before any state moves.
The welcome is followed by a reliable full snapshot; the joiner's first acknowledgement doubles as
its READY, and only then is it sent ongoing snapshots. A player who times out is disconnected.

Inputs and commands:

- `MealyNetSendInput(&net, &cmd)` sends one genre-agnostic `TrenchInputCmd` sample (`tick`,
  `player_id`, `kind`, `buttons`, `axes[TRENCH_INPUT_AXES]`), unreliably. The server checks the
  `player_id` and drops samples outside the current tick window (`[-32, 8]`), then banks accepted
  samples for the next tick; game code interprets and validates `kind`, `buttons`, and `axes`.
- `MealyNetSendCmd(&net, &cmd)` asks the server to apply one discrete `TrenchCmd`, reliably.
  Sequence numbers never go backwards per player, and the game's `allow_cmd` callback decides
  whether a command is accepted at all. Accepted commands enter the world's queue in arrival order
  and apply after the tick, exactly like a local handler's commands.

## Two rates, and drawing in the past

A server does not send a snapshot because a packet arrived. It simulates on a fixed tick and sends
world snapshots at its own, lower rate. Source runs 66 ticks a second and sends about 20 snapshots,
and never sends more snapshots than it has simulated ticks. Broadcasting on arrival instead ties the
world's cadence to whoever happens to be talking, and the traffic grows with the square of the
player count.

`core/net_clock.h` is those two rates, and `MealyNetStep` drives them using `cfg.tick_rate` and
`cfg.send_rate` (defaulting to `MEALY_TICK_RATE` = 60 and `MEALY_SEND_RATE` = 20 when 0), with a
ceiling on catch-up so a long stall cannot demand an unbounded backlog — time beyond the ceiling is
discarded instead.

```c
CoreNetClock clock;
CoreNetClockInit(&clock, CORE_NET_TICK_RATE, CORE_NET_SEND_RATE);   /* 60 and 20 */

int due = CoreNetClockAdvance(&clock, dt, 8);    /* banked, not rounded */
for (int i = 0; i < due; i++) {
    CoreNetClockTicked(&clock);
    /* simulate one fixed step, then remember it */
    trench_world_ring_push(&ring, &world);
}
if (CoreNetClockShouldSend(&clock))
    /* send each active client a snapshot against its own acknowledged base */;
```

A client cannot draw the newest snapshot the moment it arrives, because it has nothing to
interpolate toward and the next one may be late or lost. It draws the world slightly in the past
instead, far enough back that both snapshots bracketing the moment being drawn have arrived. Two
snapshot intervals is the usual answer — one snapshot can be lost outright and there is still
something ahead — and it is where Source's default 100ms lands at 20 snapshots a second.

```c
/* MealyNet keeps the interpolator fed as snapshots apply; each frame: */
double t = MealyNetRenderTick(&net);   /* fractional server tick to draw at */
```

The render point runs forward on the client's own clock between snapshots. When it drifts from
where it should be, playback is retimed — run a little fast or a little slow until it lines up —
rather than the point being moved, because moving it makes the whole world jump by the correction.
It is snapped only when a long way out, which is a join or a stall, not jitter. The client samples
its held snapshots (`TrenchWorldRing`) at that tick and blends the networked columns between them.

## Sending only what changed

A world that is mostly still should cost almost nothing to send. The host pushes a snapshot into a
32-slot ring (`TRENCH_SNAPSHOT_RING_SIZE`) every simulated tick, and each client acknowledges the
newest tick it holds plus a bitfield of the ones before it. A snapshot is then written as the
difference from that client's acknowledged base:

```c
trench_world_ring_write_delta(&ring, baseTick, &world, buf, cap, &bytes);   /* sender */
trench_world_ring_read_delta(&ring, baseTick, &target, buf, bytes);         /* receiver */
```

Only rows present are written, and within each only the networked columns that differ from the
baseline; a column nobody touched costs nothing and keeps the value it had. Rows the baseline held
and this snapshot does not are named so the receiver drops them. The codecs are generated from the
same schema as the tables (`core/trench_schema_gen.h`), bit-exact and verified
(`core/trench_verified.h`).

Game-specific extension tables generated from `*.schema.scm` (`trench-gen --schema`) replicate
the same way without heap allocation inside the step loop. Allocate a 16-byte aligned
(`TRENCH_ALIGN16` or `calloc`) buffer of `trench_ext_ring_bytes(&trench_<kind>_vtable)` bytes
(32 snapshot ring slots + zero baseline + transactional scratch slot) and register each table on
both host and joiner in the same order before `MealyNetHost` / `MealyNetJoin`:

```c
uint8_t *unit_ring = calloc(1, trench_ext_ring_bytes(&trench_unit_vtable));
trench_world_register_table(&world, &trench_unit_vtable, &units, unit_ring);
```

`SchemaHash` folds every registered extension table's metadata (including whether a replication ring
buffer is attached), so mismatched schemas are refused at `WELCOME`, and `ClientApply` decodes all
built-in and extension tables into their scratch slots before swapping the live world.

Two rules keep this safe. A baseline the *sender* no longer holds falls back to a reliable full
snapshot against a zero baseline, which is always readable. A baseline the *receiver* does not hold
means the packet cannot be reconstructed, so it is deliberately not applied — the client re-acks
the newest tick it does hold, forcing a re-base or a full snapshot. Neither case loses the world.

Each receiver is sent its own snapshot, against its own acknowledgement. Two players who have
missed different packets cannot share a baseline, which is why id Tech 3 keeps its backup ring per
client.

Snapshots travel in chunks of at most 1300 bytes (up to 64 per snapshot, inside the UDP budget),
and a client applies one only when every chunk arrived. Application is transactional: the decode
runs into a scratch world, and the live world moves only on a clean decode whose tick matches the
header and is newer than what is held. Snapshots older than the one already applied are read,
checked, and then deliberately not applied — UDP reorders, and rewinding the world to a state it
has already passed is worse than dropping the packet.

## What is still missing

There is no client-side prediction of a player's own movement against the server and no
reconciliation: a client sends inputs and draws the authoritative world in the past. There is no
lag compensation, no interest management (every active player is sent the whole world), no
encryption, no authentication, no matchmaking, and no NAT traversal. `MealyNet` is C only for now;
the Scheme frontend exposes the world and the canvas, not hosting or joining.
