#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
set -eu

if [ "$#" -lt 3 ]; then
    echo "usage: $0 <prefix> <revision> <out-dir> [linux|win64]" >&2
    exit 1
fi

PREFIX="$1"
REVISION="$2"
OUT_DIR="$3"
TARGET="${4:-linux}"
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

if [ "$TARGET" = "win64" ]; then
    SIM_LIBS="-Wl,--gc-sections -Wl,--stack,8388608 -L\${libdir} -ltrench_sim -lws2_32 -lwinmm -lm -static-libgcc"
    AUDIO_LIBS="-L\${libdir} -ltrench_audio -lraylib -lopengl32 -lgdi32 -lwinmm -lole32 -lm"
    RENDER_LIBS="-Wl,--stack,8388608 -L\${libdir} -ltrench_render -lraylib -lopengl32 -lgdi32 -lwinmm -lole32 -ladvapi32 -lws2_32 -lm -static-libgcc"
    SCRIPT_LIBS="-L\${libdir} -ltrench_script -Wl,-Bstatic,-lpthread,-Bdynamic -lm"
    GUI_LIBS="-mwindows -Wl,--major-subsystem-version,6 -Wl,--minor-subsystem-version,0"
else
    SIM_LIBS="-Wl,--gc-sections -L\${libdir} -ltrench_sim -lm -lpthread"
    AUDIO_LIBS="-L\${libdir} -ltrench_audio -lraylib -lm -lpthread -ldl"
    RENDER_LIBS="-L\${libdir} -ltrench_render -lraylib -lm -lpthread -ldl -lGL -lX11"
    SCRIPT_LIBS="-L\${libdir} -ltrench_script -lm -ldl"
    GUI_LIBS=""
fi

write_pc "engine-sim" \
    "Headless engine simulation: world rows, canvas layout, files, transforms, spatial queries, clocks and net" \
    "" \
    "-I\${includedir} -ffp-contract=off -DRAYMATH_STATIC_INLINE" \
    "$SIM_LIBS"

write_pc "engine-audio" \
    "Engine audio on miniaudio/raylib" \
    "engine-sim" \
    "-I\${includedir}" \
    "$AUDIO_LIBS"

write_pc "engine-render" \
    "Engine OpenGL 2.1+ renderer: shaders, textures, fonts, meshes, animation, application loop" \
    "engine-sim" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    "$RENDER_LIBS"

write_pc "engine-core" \
    "Engine runtime (sim, render, audio)" \
    "engine-render engine-audio" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    ""

write_pc "engine-script" \
    "Headless Scheme scripting over the simulation world, through s7" \
    "engine-sim" \
    "-I\${includedir}" \
    "$SCRIPT_LIBS"

write_pc "engine-gui" \
    "GUI subsystem link flags (Windows -mwindows + Subsystem 6.0; no-op on Linux)" \
    "engine-render" \
    "" \
    "$GUI_LIBS"

write_pc "engine" \
    "TrenchEngine C99 4-archive genre-agnostic runtime (sim, render, audio, script)" \
    "engine-core engine-script" \
    "-I\${includedir} -DGRAPHICS_API_OPENGL_21" \
    ""

echo "engine pkg-config (${TARGET}): wrote 7 .pc packages into ${OUT_DIR}"
