# Local patches to vendored s7

This file records every change Trench makes to the vendored `s7.c`/`s7.h`, so a future
re-vendor can re-apply them deliberately. Each entry says what changed, where, and why.

## 1. Deterministic symbol hashing (`hash_map_symbol`, `hash_symbol`)

**Where:** the `/* ---------------- hash symbols ---------------- */` block (search for
`hash_map_symbol`).

**What:**

- `hash_map_symbol` now returns
  `raw_string_hash((const uint8_t *)symbol_name(key), symbol_name_length(key))`
  instead of `pointer_map(key)`.
- `hash_symbol` computes its bucket as
  `(is_symbol(key) ? hash_map_symbol(sc, table, key) : pointer_map(key)) % hash_table_mask(table)`
  instead of `pointer_map(key) % hash_table_mask(table)`.

**Why hash by name:** upstream s7 hashes a symbol key by the *address* of its interned cell
(`pointer_map`). Symbol cells are heap allocations, so their addresses depend on the process's
allocation history and on ASLR. Two runs of the same program therefore lay a symbol-keyed hash
table out differently, and iterating it (`for-each`, `make-iterator`, `object->string`) yields a
different key order each run. Trench wants replayable, deterministic behavior — a hash table of
symbols must iterate in the same order every run — so the hash is taken over the symbol's *name*
bytes via the same `raw_string_hash` s7 already uses for string keys. Symbols are interned (one
cell per name), so name-equality and cell-equality agree; only the bucket placement changes, and
it becomes a pure function of the names and the table size.

**Why the `is_symbol(key)` guard in `hash_symbol`:** `hash_symbol` is
`default_hash_checks[T_SYMBOL]`, the checker a table adopts when its first symbol key is inserted.
`s7_hash_table_set` looks a new key up with the table's *current* checker **before** it calls
`hash_table_set_default_checker`, which is what transitions a mixed table to `hash_equal`. So when
the first *non-symbol* key (a string, integer, …) is inserted into a table that currently holds
symbols, `hash_symbol` is invoked with that non-symbol key. Without the guard it would call
`symbol_name(key)` on a cell that is not a symbol and read garbage. The guard falls back to the
address hash for non-symbol keys: the lookup simply finds no matching symbol entry, returns
`sc->unentry`, and `s7_hash_table_set` then proceeds to switch the table to `hash_equal`. Symbol
keys still take the name-hash path, keeping placement consistent with `hash_map_symbol` (the
mapper used by `hash_loc` for both insertion and rehash).

**Compatibility:** lookups are unchanged in result. `hash_equal`'s symbol branch compares symbols
with `eq?` (cell identity), which for interned symbols is exactly name equality, so moving the
bucket to a name-derived location does not change which entry a lookup finds.

## 2. Aligned block compare in `local_strncmp`

**Where:** `local_strncmp`, the `#if ((!s7_Aligned) && (defined(__x86_64__) || defined(__i386__)))`
fast path (search for `local_strncmp`).

**What:** the 8-byte-at-a-time comparison no longer casts the `const char *` arguments to
`s7_int *` and dereferences them. Each block is `memcpy`'d into an aligned `s7_int` local and the
locals are compared; the pointers advance by `sizeof(s7_int)` bytes. The byte-at-a-time tail is
unchanged.

**Why:** s7 string bodies live inside malloc'd cells and are not guaranteed 8-byte aligned, so
the original `*(s7_int *)s1` dereference is a misaligned load — undefined behavior per the C
standard even though x86 hardware tolerates it. Under `-fsanitize=undefined` every long string
comparison reported a `load of misaligned address` runtime error. `memcpy` into aligned locals
expresses the same word-sized compare without the UB; compilers fold it into the same single
load-and-compare on x86, so there is no measurable cost.

**Compatibility:** identical results for all inputs, including embedded NULs (the compare is
still over exactly `n` bytes, never stopping at a NUL). Only active when `s7_Aligned` is 0 on
x86, exactly as before.

## 3. Retain the four never-read permanent-string roots (`An_*_File/String_Port_String`)

**Where:** the `/* these are constants (hence the upper case) */` static declaration block
(search for `An_Input_File_Port_String`).

**What:** `An_Input_File_Port_String`, `An_Input_String_Port_String`,
`An_Output_File_Port_String` and `An_Output_String_Port_String` are moved out of the big
`static s7_pointer` list into their own declaration marked `__attribute__((used))` under
`#if defined(__GNUC__) || defined(__clang__)`. Nothing else changes; `init_strings` still
assigns them exactly as upstream.

**Why:** these four roots are written once in `init_strings` and never read anywhere in
`s7.c`. At `-O1`/`-O2` GCC eliminates the dead statics (the `make_permanent_string` calls
survive for their side effect), so at process exit the four `Malloc`'d cells — 48 bytes each,
192 bytes total — are unreachable and LeakSanitizer reports them as direct leaks. Every other
permanent string survives because its root is read somewhere, keeping its cell reachable.
`used` forces the four roots to be emitted, so their cells stay reachable like all the others
and LSan runs clean with no suppression file. s7 never frees permanent-string cells by design
(they live outside every GC; see the `s7_free` comment), so retention — not freeing — is the
correct fix.

**Compatibility:** no behavior change; the strings are still created once per process and
still never freed, exactly as upstream. On compilers without the attribute the declaration is
plain, as before. Verified with `nm` (the four roots present in `.bss`) and a zero-report
`detect_leaks=1` run at `-O2` with `--gc-sections`.
