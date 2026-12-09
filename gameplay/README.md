# Gameplay

Gameplay depends on core. Core never includes gameplay or a project. This layer holds two things:
isometric routing and movement over the hex grid, and the Scheme frontend over the fixed-tick
simulation world.

## Routing and walking a hex grid

`iso_move` plans and walks routes over the hex grid in `core/iso_grid.h`. `IsoPathfinder` is an A*
workspace sized once and reused, because a search that allocates is one a turn cannot afford often;
`IsoPathfinderSolve` fills an `IsoPath`, and `IsoMover` walks it, turning to face each step.

Nothing here knows what blocks a hex, what a move costs, or whether there are turns at all. The
caller answers what is blocked through `IsoBlockedFn`, so walls, scenery, other characters and shut
doors are all the same question asked of the project. A game that rations movement plans a walk and
then cuts it with `IsoMoverTruncate`; what the allowance is, and what it is called, stays with the
game.

## Scripting

`script/` holds `TrenchScriptMealy`, the zero-malloc s7 frontend directly over `TrenchWorld`
(`core/mealy_tick.h`). Every engine row is a packed `trench-handle` c-object: `(h 'field)` reads a
column, `(set! (h 'field) value)` writes one, and spawns/sends inside a body handler become
commands applied after the tick. An optional `TrenchCanvas` can be bound so scripts lay out
HUD/menu boxes and query pointer state headlessly. See [script/README.md](script/README.md) for the
arrangement and `make script-api` for the generated builtin reference.

## Authoring

A simulation game owns a `TrenchWorld`, steps it with `trench_world_step` from its Update callback,
and draws from its columns. See [the project game-state guide](../docs/user/project-game-state.md)
for the small-game pattern, or `engine-new <dir> --language scheme` for a running starter project.