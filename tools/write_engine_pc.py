#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
"""Write the modular engine .pc files for an SDK tree, with the paths it was put at.

One package per module archive, so a project takes only the parts it calls: engine-sim alone is
headless (no raylib, GL or X11), and engine.pc is the runtime umbrella that leaves the authoring
tools out. Requires edges point from a module at what it depends on, which is the order GNU ld
needs for static archives in one pass."""
import argparse
import pathlib

RELEASE = '0.1.0'

parser = argparse.ArgumentParser()
parser.add_argument('--prefix', required=True, help='where the SDK tree lives')
parser.add_argument('--revision', default='unknown', help='the engine revision this was built from')
parser.add_argument('--out-dir', type=pathlib.Path, help='the pkgconfig directory to write every .pc into')
parser.add_argument('--out', type=pathlib.Path, help='legacy engine.pc path; every .pc is written into its parent')
args = parser.parse_args()
if args.out_dir:
    out_dir = args.out_dir
elif args.out:
    out_dir = args.out.parent
else:
    parser.error('pass --out-dir (or --out)')

# The version says which engine this is, not merely which release series: two SDKs built from
# different revisions have to be tellable apart by anything that depends on one.
version = f'{RELEASE}-{args.revision}'

# (name, description, requires, cflags, libs). The umbrella packages carry no library of their own.
MODULES = [
    ('engine-sim', 'Headless engine simulation: world rows, canvas layout, files, transforms, grids, clocks and net',
     '', '-I${includedir} -ffp-contract=off -DRAYMATH_STATIC_INLINE',
     '-Wl,--gc-sections -L${libdir} -ltrench_sim -lm -lpthread'),
    ('engine-audio', 'Engine audio on raylib',
     'engine-sim', '-I${includedir}',
     '-L${libdir} -ltrench_audio -lraylib -lm -lpthread -ldl'),
    ('engine-render', 'Engine OpenGL 2.1 renderer: shaders, textures, fonts, meshes, animation, application loop',
     'engine-sim', '-I${includedir} -DGRAPHICS_API_OPENGL_21',
     '-L${libdir} -ltrench_render_gl21 -lraylib -lm -lpthread -ldl -lGL -lX11'),
    ('engine-core', 'Engine runtime without the gameplay modules',
     'engine-render engine-audio', '-I${includedir} -DGRAPHICS_API_OPENGL_21', ''),
    ('engine-fps', 'Engine first-person viewmodel',
     'engine-render', '-I${includedir}', '-L${libdir} -ltrench_fps'),
    ('engine-iso', 'Engine isometric maps, walls and movement',
     'engine-render', '-I${includedir}', '-L${libdir} -ltrench_iso'),
    ('engine-script', 'Headless Scheme scripting over the simulation world, through s7',
     'engine-sim', '-I${includedir}', '-L${libdir} -ltrench_script -lm -ldl'),
    ('engine-authoring', 'Engine authoring tools: model import, file dialogs, sprite and UV bakes',
     'engine-render', '-I${includedir}-authoring', '-L${libdir} -ltrench_authoring'),
    ('engine', 'C engine on raylib, with scripting (runtime, no authoring tools)',
     'engine-core engine-script engine-fps engine-iso', '-I${includedir} -DGRAPHICS_API_OPENGL_21', ''),
]

out_dir.mkdir(parents=True, exist_ok=True)
for name, description, requires, cflags, libs in MODULES:
    lines = [f'prefix={args.prefix}',
             'exec_prefix=${prefix}',
             'libdir=${prefix}/lib',
             'includedir=${prefix}/include',
             'bindir=${prefix}/bin',
             'datadir=${prefix}/share/engine',
             f'revision={args.revision}',
             '',
             f'Name: {name}',
             f'Description: {description}',
             f'Version: {version}']
    if requires:
        lines.append(f'Requires: {requires}')
    lines.append(f'Cflags: {cflags}')
    if libs:
        lines.append(f'Libs: {libs}')
    (out_dir / f'{name}.pc').write_text('\n'.join(lines) + '\n')
print(f'engine pkg-config: wrote {len(MODULES)} packages into {out_dir}')