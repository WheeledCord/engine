# Scripting

Games are scripted in Scheme, through s7, directly over the fixed-tick simulation world. Every
engine row is a packed `trench-handle`: `(h 'field)` reads a column, `(set! (h 'field) value)`
writes one, and `handle-alive?` / `handle-kind` say what a handle names. Spawns, sends and
structural changes inside a body handler become commands applied after the tick, so a handler can
only touch its own row.

The game's rules live in `on-body-tick`, called for each row the world wakes:

```scheme
(define me (body-spawn! 0 0 0 0))
(set! (me 'next_think_tick) 1)

(define (on-body-tick self inbox? timer?)
  (set! (self 'pos_x) (+ (self 'pos_x) 1024))
  (set! (self 'next_think_tick) (+ (world-tick) 1)))
```

An optional `TrenchCanvas` binds the skinless layout engine: scripts open styled boxes, resolve
rectangles and clips, and ask `canvas-hovered?` / `canvas-clicked?` per stable id — headlessly, with
no widget chrome.

Use the [scripting README](../../gameplay/script/README.md) for the full builtin list, row
isolation, schema constants, loading and reload. `make script-api` writes the reference for every
builtin into the build directory, generated from the registrations themselves.