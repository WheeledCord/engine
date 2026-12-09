#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
"""Start a project that builds against the engine SDK.

Writes a manifest, a source file that runs, and the directories a game keeps its content in. The
project knows nothing about where the engine is; engine-build finds that."""
import argparse
import pathlib
import re
import sys

C_MAIN = '''#include "core/engine.h"

static float x = 40;

static bool Update(void *context, double dt, const EngineInput *input)
{
    (void)context;
    if (input->down[KEY_D] || input->down[KEY_RIGHT])
        x += 120 * (float)dt;
    if (input->down[KEY_A] || input->down[KEY_LEFT])
        x -= 120 * (float)dt;
    return !input->pressed[KEY_ESCAPE];
}

static void Draw(void *context, float alpha)
{
    (void)context;
    (void)alpha;
    DrawRectangle((int)x, 200, 48, 48, (Color){102, 191, 255, 255});
    DrawText("A and D move. Escape quits.", 16, 16, 20, RAYWHITE);
}

EngineApplication EngineApplicationMain(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    EngineApplication application = EngineApplicationDefault();
    application.config.title = "%(name)s";
    application.config.fixed_dt = 0;
    application.callbacks.Update = Update;
    application.callbacks.Draw = Draw;
    return application;
}
'''

SCHEME_MAIN = '''#include "core/engine.h"
#include "core/mealy_tick.h"
#include "gameplay/script/script_mealy.h"

typedef struct Game
{
    TrenchWorld world;
    TrenchScriptMealy *script;
} Game;

static bool Init(void *context)
{
    Game *game = context;
    trench_world_init(&game->world);
    game->script = TrenchScriptMealyOpen(&game->world);
    if (!game->script)
        return false;
    /* engine-build copies the declared script beside the binary, so it loads by its own name. */
    return TrenchScriptMealyLoad(game->script, "main.scm");
}

static bool Update(void *context, double dt, const EngineInput *input)
{
    Game *game = context;
    TrenchInputCmd cmd = {0};
    cmd.tick = game->world.tick;
    cmd.move_x_q10 = (input->down[KEY_D] ? 1024 : 0) - (input->down[KEY_A] ? 1024 : 0);
    trench_world_step(&game->world, &cmd, 1, (uint32_t)(dt * 1024.0));
    return !input->pressed[KEY_ESCAPE];
}

static void Draw(void *context, float alpha)
{
    Game *game = context;
    (void)alpha;
    const TrenchBodyTable *bodies = &game->world.bodies;
    for (uint32_t slot = 0; slot < bodies->high_water; slot++)
    {
        if (!trench_body_alive(bodies, trench_handle_pack(bodies->gen[slot], slot)))
            continue;
        int x = 320 + bodies->col_pos_x[slot] / 1024;
        int y = 240 + bodies->col_pos_y[slot] / 1024;
        DrawRectangle(x, y, 16, 16, (Color){102, 191, 255, 255});
    }
    DrawText("A and D move. Escape quits.", 16, 16, 20, RAYWHITE);
}

static void Shutdown(void *context)
{
    Game *game = context;
    if (game->script)
        TrenchScriptMealyClose(game->script);
}

EngineApplication EngineApplicationMain(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static Game game;
    EngineApplication application = EngineApplicationDefault();
    application.config.title = "%(name)s";
    application.config.fixed_dt = 1.0 / 60.0;
    application.context = &game;
    application.callbacks.Init = Init;
    application.callbacks.Update = Update;
    application.callbacks.Draw = Draw;
    application.callbacks.Shutdown = Shutdown;
    return application;
}
'''

SCHEME_SCRIPT = '''; %(name)s. The world wakes a body when its next_think_tick comes due; on-body-tick
; runs row-isolated: (self 'pos_x) reads a column, (set! (self 'pos_x) v) writes one, and
; spawns/sends inside it become commands applied after the tick.

(define me (body-spawn! 0 0 0 0))
(set! (me 'next_think_tick) 1)

(define (on-body-tick self inbox? timer?)
  ; Move with the player input that came with this tick, then think again next tick.
  (let ((n (ctx-input-count)))
    (if (and n (> n 0))
        (let ((cmd (ctx-input 0)))
          (set! (self 'pos_x) (+ (self 'pos_x) (list-ref cmd 3))))))
  (set! (self 'next_think_tick) (+ (world-tick) 1)))
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=pathlib.Path)
    parser.add_argument('--name', help='the binary to build (default: the directory name)')
    parser.add_argument('--language', choices=('c', 'scheme'), default='c')
    args = parser.parse_args()

    directory = args.directory
    name = args.name or directory.resolve().name
    # The name lands in a C string literal, a manifest line and a binary path: anything outside
    # this set (quotes, backslashes, whitespace, newlines) would break one of them.
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]*', name):
        sys.exit(f'engine-new: {name!r} is not a usable name (letters, digits, _ and - only)')
    if directory.is_file():
        sys.exit(f'engine-new: {directory} is a file, not a project directory')
    if directory.exists() and any(directory.iterdir()):
        sys.exit(f'engine-new: {directory} is not empty')
    (directory / 'src').mkdir(parents=True, exist_ok=True)
    for content in ('assets', 'shaders'):
        (directory / content).mkdir(exist_ok=True)

    manifest = [f'name {name}',
                '',
                '# Pin the engine this is meant for, so another one cannot be used by accident:',
                '#   engine >= 0.1.0        a floor',
                '#   engine 0.1.0-ad0546a   exactly that build']
    if args.language == 'scheme':
        (directory / 'scripts').mkdir(exist_ok=True)
        (directory / 'src' / 'main.c').write_text(SCHEME_MAIN % {'name': name})
        (directory / 'scripts' / 'main.scm').write_text(SCHEME_SCRIPT % {'name': name})
        manifest += ['', '# The renderer runs the window; the script module is headless s7 over the sim.',
                     'module render', 'module script',
                     'source src/*.c', 'script scripts/main.scm']
    else:
        (directory / 'src' / 'main.c').write_text(C_MAIN % {'name': name})
        manifest += ['', 'source src/*.c']
    manifest += ['assets assets', 'shaders shaders', '']
    (directory / 'engine.project').write_text('\n'.join(manifest))
    (directory / 'README.md').write_text(
        f'# {name}\n\n```sh\nengine-build .        # add --sdk <dir> when the SDK is not installed\n'
        f'./build/{name}\n```\n\n`build/engine-build.stamp` says which engine built it.\n')
    print(f'engine-new: {directory}. Build it with engine-build {directory}')


if __name__ == '__main__':
    main()
