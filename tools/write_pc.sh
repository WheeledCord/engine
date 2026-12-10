#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
set -eu

if [ "$#" -lt 3 ]; then
    echo "usage: $0 <prefix> <revision> <out-dir>" >&2
    exit 1
fi

PREFIX="$1"
REVISION="$2"
OUT_DIR="$3"
VERSION="0.1.0-${REVISION}"

mkdir -p "$OUT_DIR"

write_pc() {
    name="$1"
    desc="$2"
    reqs="$3"
    cflags="$4"
    libs="$5"
    file="${OUT_DIR}/${name}.pc"
    {
        printf 'prefix=%s\n' "$PREFIX"
        printf 'exec_prefix=${prefix}\n'
        printf 'libdir=${prefix}/lib\n'
        printf 'includedir=${prefix}/include\n'
        printf 'bindir=${prefix}/bin\n'
        printf 'datadir=${prefix}/share/engine\n'
        printf 'revision=%s\n\n' "$REVISION"
        printf 'Name: %s\n' "$name"
        printf 'Description: %s\n' "$desc"
        printf 'Version: %s\n' "$VERSION"
        if [ -n "$reqs" ]; then
            printf 'Requires: %s\n' "$reqs"
        fi
        printf 'Cflags: %s\n' "$cflags"
        if [ -n "$libs" ]; then
            printf 'Libs: %s\n' "$libs"
        fi
    } > "$file"
}

write_pc "engine-sim" \
    "Headless engine simulation: world rows, canvas layout, files, transforms, spatial queries, clocks and net" \
    "" \
    "-I\${includedir} -ffp-contract=off -DRAYMATH_STATIC_INLINE" \
    "-Wl,--gc-sections -L\${libdir} -ltrench_sim -lm -lpthread"

write_pc "engine-audio" \
    "Engine audio on miniaudio/raylib" \
    "engine-sim" \
    "-I\${includedir}" \
    "-L\${libdir} -ltrench_audio -lraylib -lm -lpthread -ldl"

write_pc "engine-render" \
    "Engine OpenGL 2.1+ renderer: shaders, textures, fonts, meshes, animation, application loop" \
    "engine-sim" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    "-L\${libdir} -ltrench_render_gl21 -lraylib -lm -lpthread -ldl -lGL -lX11"

write_pc "engine-core" \
    "Engine runtime (sim, render, audio)" \
    "engine-render engine-audio" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    ""

write_pc "engine-fps" \
    "Engine first-person viewmodel" \
    "engine-render" \
    "-I\${includedir}" \
    "-L\${libdir} -ltrench_fps"

write_pc "engine-iso" \
    "Engine isometric maps, walls and movement" \
    "engine-render" \
    "-I\${includedir}" \
    "-L\${libdir} -ltrench_iso"

write_pc "engine-script" \
    "Headless Scheme scripting over the simulation world, through s7" \
    "engine-sim" \
    "-I\${includedir}" \
    "-L\${libdir} -ltrench_script -lm -ldl"

write_pc "engine-authoring" \
    "Engine authoring tools" \
    "engine-render" \
    "-I\${includedir}-authoring" \
    "-L\${libdir} -ltrench_authoring"

write_pc "engine" \
    "TrenchEngine C99 runtime with Scheme scripting" \
    "engine-core engine-script engine-fps engine-iso" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    ""

echo "engine pkg-config: wrote .pc packages into ${OUT_DIR}"
