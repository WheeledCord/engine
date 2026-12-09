/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef GAMEPLAY_SCRIPT_MEALY_H
#define GAMEPLAY_SCRIPT_MEALY_H

#include "core/canvas.h"
#include "core/mealy_tick.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The zero-malloc s7 Scheme frontend directly over TrenchWorld. Every engine row is a packed
   `trench-handle` c-object: (h 'field) reads a column, (set! (h 'field) value) writes one, with
   Stratum 2 row isolation enforced while a body handler runs. All interpreter state hangs off
   the instance, recovered from the rootlet binding *trench-mealy-instance* -- no process-global
   state, so several worlds can each carry their own interpreter. */
typedef struct TrenchScriptMealy TrenchScriptMealy;

/* Initializes s7, hooks world->body_handler / world->handler_user, loads the generated schema
   constants (or defines them directly when the .scm cannot be resolved), and creates the game
   environment callbacks resolve against. Returns NULL only on allocation/interpreter failure. */
TrenchScriptMealy *TrenchScriptMealyOpen(TrenchWorld *world);

/* Re-syncs registered world extension tables (kind_id >= 4) into the s7 frontend, interning
   their kind/field symbols and resolving cross-table handle targets. Called automatically by
   TrenchScriptMealyOpen; call again if tables are registered after Open. */
bool TrenchScriptMealySyncTables(TrenchScriptMealy *sm);

/* Optional: attaches a skinless TrenchCanvas so game scripts can build auto-layout HUD/menu
   trees and query hover/active/click states headlessly from s7 Scheme. */
void TrenchScriptMealyBindCanvas(TrenchScriptMealy *sm, TrenchCanvas *canvas);

/* Detaches the world handler and frees the interpreter and the instance. */
void TrenchScriptMealyClose(TrenchScriptMealy *sm);

/* Loads a file into the game environment, reporting a failure rather than unwinding. */
bool TrenchScriptMealyLoad(TrenchScriptMealy *sm, const char *path);

/* Loads into a fresh sublet of the rootlet and swaps it in for the game environment ONLY if the
   load succeeds without error. A failed reload keeps the previous environment; the authoritative
   TrenchWorld state is untouched either way. */
bool TrenchScriptMealyReload(TrenchScriptMealy *sm, const char *path);

/* Evaluates every form in the text in the game environment through a string port with caught
   read/eval, so trailing comments, several forms, and any input length all read correctly. When
   out_answer is given it receives a printable result of the last form, to free. */
bool TrenchScriptMealyEval(TrenchScriptMealy *sm, const char *code, char **out_answer);

#ifdef __cplusplus
}
#endif

#endif /* GAMEPLAY_SCRIPT_MEALY_H */
