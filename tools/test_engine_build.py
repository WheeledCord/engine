#!/usr/bin/env python3
"""Focused regression checks for engine-build's filesystem and compile contracts."""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import engine_build

ROOT = pathlib.Path(__file__).resolve().parent.parent


def check(condition, message):
    if not condition:
        raise SystemExit(f'engine-build tests: FAIL: {message}')


def sync_tree_replaces_stale_files(root):
    source = root / 'source'
    output = root / 'build'
    source.mkdir()
    (source / 'current.txt').write_text('current')
    (output / 'assets').mkdir(parents=True)
    (output / 'assets' / 'stale.txt').write_text('stale')
    engine_build.sync_tree(source, output / 'assets', output)
    check((output / 'assets' / 'current.txt').read_text() == 'current', 'synced file present')
    check(not (output / 'assets' / 'stale.txt').exists(), 'stale file removed')


def module_lines_select_packages(root):
    manifest = root / 'engine.project'
    manifest.write_text('name demo\nmodule sim\nsource src/*.c\n')
    project = engine_build.read_manifest(manifest)
    check(project['module'] == ['sim'], 'a module line is read into the project')
    check(engine_build.pc_packages(project) == ['engine-sim'], 'a sim project asks for engine-sim alone')
    manifest.write_text('name demo\nsource src/*.c\n')
    project = engine_build.read_manifest(manifest)
    check(engine_build.pc_packages(project) == ['engine'], 'no module lines get the runtime umbrella')
    manifest.write_text('name demo\nmodule authoring\nsource src/*.c\n')
    project = engine_build.read_manifest(manifest)
    check(engine_build.pc_packages(project) == ['engine', 'engine-authoring'],
          'authoring alone gets the umbrella plus the authoring tools')
    manifest.write_text('name demo\nmodule iso\nmodule script\nsource src/*.c\n')
    project = engine_build.read_manifest(manifest)
    check(engine_build.pc_packages(project) == ['engine-iso', 'engine-script'],
          'explicit modules are queried in the order they were named')
    manifest.write_text('name demo\nmodule nonsense\nsource src/*.c\n')
    try:
        engine_build.read_manifest(manifest)
    except SystemExit as error:
        check('unknown module' in str(error.code) and 'nonsense' in str(error.code),
              'an unknown module fails with a clear message')
    else:
        check(False, 'an unknown module is refused')


def same_named_sources_get_separate_objects(root):
    project = root / 'project'
    objects = root / 'objects'
    a = project / 'src' / 'util.c'
    b = project / 'lib' / 'util.c'
    check(engine_build.object_for(project, objects, a) != engine_build.object_for(project, objects, b),
          'two util.c files in different folders compile to different objects')


def compiles_only_what_changed(root):
    cc = shutil.which(os.environ.get('CC', 'cc'))
    if not cc:
        print('engine-build tests: skipping compile checks, no C compiler')
        return
    project = root / 'compiled'
    (project / 'src').mkdir(parents=True)
    (project / 'lib').mkdir()
    (project / 'src' / 'util.h').write_text('int helper(void);\n')
    (project / 'src' / 'util.c').write_text('#include "util.h"\nint helper(void) { return 1; }\n')
    (project / 'lib' / 'util.c').write_text('int other(void) { return 2; }\n')
    sources = [project / 'src' / 'util.c', project / 'lib' / 'util.c']
    objects = project / 'build' / 'objects'
    built, paths = engine_build.compile_sources(cc, ['-std=c99'], [], sources, project, objects)
    check(built == 2 and all(pathlib.Path(p).is_file() for p in paths),
          'a first build compiles every source, same-named ones included')
    built, _ = engine_build.compile_sources(cc, ['-std=c99'], [], sources, project, objects)
    check(built == 0, 'a second build with nothing changed compiles nothing')
    time.sleep(0.01)
    header = project / 'src' / 'util.h'
    header.write_text('int helper(void);\n/* changed */\n')
    future = time.time() + 5
    os.utime(header, (future, future))
    built, _ = engine_build.compile_sources(cc, ['-std=c99'], [], sources, project, objects)
    check(built == 1, 'changing a header recompiles only the source that includes it')
    built, _ = engine_build.compile_sources(cc, ['-std=c99', '-O1'], [], sources, project, objects)
    check(built == 2, 'changing the compile flags recompiles everything')


def build_sdk():
    """A current SDK to build real projects against: the modular archives and their .pc files."""
    build = os.environ.get('BUILD', 'build/core')
    result = subprocess.run(['make', '-f', 'Makefile.core', f'BUILD={build}', 'sdk'], cwd=ROOT,
                            capture_output=True, text=True)
    check(result.returncode == 0, f'make sdk failed: {result.stderr[-2000:]}')
    return ROOT / build / 'sdk'


def run_engine_build(project, sdk, *extra):
    environment = dict(os.environ)
    environment.pop('DISPLAY', None)  # a sim project must not need a display even by accident
    return subprocess.run([sys.executable, str(ROOT / 'tools' / 'engine_build.py'), str(project),
                           '--sdk', str(sdk), *extra],
                          capture_output=True, text=True, env=environment)


def sim_project_builds_and_runs_headless(root):
    if not all(shutil.which(tool) for tool in ('make', 'pkg-config', 'ldd', os.environ.get('CC', 'cc'))):
        print('engine-build tests: skipping headless sim check, missing build tools')
        return
    sdk = build_sdk()
    project = root / 'sim_project'
    (project / 'src').mkdir(parents=True)
    (project / 'engine.project').write_text('name sim_demo\nmodule sim\nsource src/*.c\n')
    (project / 'src' / 'main.c').write_text(
        '#include "core/canvas.h"\n'
        '#include "core/iso_grid.h"\n'
        '#include "core/mealy_tick.h"\n'
        '#include <stdio.h>\n'
        'int main(void)\n'
        '{\n'
        '    TrenchWorld world;\n'
        '    trench_world_init(&world);\n'
        '    trench_world_step(&world, NULL, 0, 17);\n'
        '    TrenchCanvas *canvas = CanvasCreate(0);\n'
        '    if (!canvas) return 1;\n'
        '    CanvasId panel = CanvasHashStr("panel");\n'
        '    CanvasBegin(canvas, 640, 480, (CanvasInput){0});\n'
        '    CanvasBoxBegin(canvas, panel, (CanvasStyle){.width = 100, .height = 40});\n'
        '    CanvasBoxEnd(canvas);\n'
        '    CanvasEnd(canvas);\n'
        '    CanvasRect rect = CanvasGetRect(canvas, panel);\n'
        '    CanvasDestroy(canvas);\n'
        '    if (rect.width != 100.0f || rect.height != 40.0f) return 1;\n'
        '    IsoHex origin = {0, 0};\n'
        '    if (IsoHexDistance(origin, IsoHexNeighbour(origin, ISO_E)) != 1) return 1;\n'
        '    printf("sim project ran headlessly\\n");\n'
        '    return 0;\n'
        '}\n')
    result = run_engine_build(project, sdk, '--run')
    check(result.returncode == 0,
          f'a module sim project builds and runs without DISPLAY: {result.stdout} {result.stderr}')
    binary = project / 'build' / 'sim_demo'
    ldd = subprocess.run(['ldd', str(binary)], capture_output=True, text=True)
    check(ldd.returncode == 0 and 'libGL' not in ldd.stdout and 'libX11' not in ldd.stdout,
          f'a sim binary links no GL or X11: {ldd.stdout}')


def authoring_module_gates_authoring_headers(root):
    if not all(shutil.which(tool) for tool in ('make', 'pkg-config', os.environ.get('CC', 'cc'))):
        print('engine-build tests: skipping authoring gate check, missing build tools')
        return
    sdk = build_sdk()
    check(not (sdk / 'include' / 'core' / 'file_dialog.h').exists(),
          'authoring headers are not in the runtime include tree')
    check((sdk / 'include-authoring' / 'core' / 'file_dialog.h').is_file(),
          'authoring headers live apart in include-authoring')
    project = root / 'authoring_project'
    (project / 'src').mkdir(parents=True)
    (project / 'src' / 'main.c').write_text(
        '#include "core/file_dialog.h"\n'
        '#include "core/model_import.h"\n'
        '#include "core/sprite_bake.h"\n'
        '#include "core/uv_bake.h"\n'
        'int main(void)\n'
        '{\n'
        '    char out[64];\n'
        '    (void)ModelImportDefaults();\n'
        '    CoreFileDialogQueueAnswer("/tmp/engine-build-test");\n'
        '    return CoreOpenFileDialog(out, sizeof out, "pick", NULL, NULL, 0, NULL) ? 0 : 1;\n'
        '}\n')
    manifest = project / 'engine.project'
    manifest.write_text('name authoring_demo\nsource src/*.c\n')
    result = run_engine_build(project, sdk)
    check(result.returncode != 0,
          'a project including core/file_dialog.h fails without module authoring')
    manifest.write_text('name authoring_demo\nmodule authoring\nsource src/*.c\n')
    result = run_engine_build(project, sdk)
    check(result.returncode == 0,
          f'the same project builds with module authoring: {result.stdout} {result.stderr}')


def schema_compilation_builds_extension_tables(root):
    if not all(shutil.which(tool) for tool in ('make', 'pkg-config', os.environ.get('CC', 'cc'))):
        print('engine-build tests: skipping schema check, missing build tools')
        return
    sdk = build_sdk()
    trench_gen = sdk / 'bin' / 'trench-gen'
    if not trench_gen.is_file():
        print('engine-build tests: skipping schema check, trench-gen not built')
        return
    project = root / 'schema_project'
    (project / 'src').mkdir(parents=True)
    (project / 'schema').mkdir()
    (project / 'engine.project').write_text('name schema_demo\nmodule sim\nsource src/*.c\n')
    (project / 'schema' / 'custom.schema.scm').write_text(
        '(kind "beacon" 4 64\n'
        '  ("pos_x" q10 #t "0")\n'
        '  ("power" i32 #t "10"))\n')
    (project / 'src' / 'main.c').write_text(
        '#include "core/mealy_tick.h"\n'
        '#include "custom_schema_gen.h"\n'
        'int main(void)\n'
        '{\n'
        '    TrenchWorld world;\n'
        '    TrenchBeaconTable beacons;\n'
        '    trench_world_init(&world);\n'
        '    if (!trench_world_register_table(&world, &trench_beacon_vtable, &beacons, NULL)) return 1;\n'
        '    uint32_t h = trench_beacon_spawn(&beacons);\n'
        '    if (h == TRENCH_HANDLE_NIL || beacons.col_power[0] != 10) return 1;\n'
        '    beacons.col_pos_x[0] = 99999999;\n'
        '    trench_world_step(&world, NULL, 0, 1024);\n'
        '    return beacons.col_pos_x[0] == 8388607 ? 0 : 1;\n'
        '}\n')
    result = run_engine_build(project, sdk, '--run')
    check(result.returncode == 0,
          f'schema/*.schema.scm auto-compiles and runs: {result.stdout} {result.stderr}')
    check((project / 'build' / 'gen' / 'custom_schema_gen.h').is_file() and
          (project / 'build' / 'gen' / 'custom_schema_gen.c').is_file(),
          'generated schema header and source live in build/gen')

    # Hazard in schema/*.schema.scm fails engine-build cleanly.
    schema_file = project / 'schema' / 'custom.schema.scm'
    schema_file.write_text(
        '(kind "beacon" 4 64 ("x" i32 #t))\n'
        '(stratum "bad"\n'
        '  (kernel "k1" (reads ("beacon" "x")) (writes ("beacon" "x")))\n'
        '  (kernel "k2" (reads ("beacon" "x")) (writes)))\n')
    future = time.time() + 2
    os.utime(schema_file, (future, future))
    bad_result = run_engine_build(project, sdk)
    check(bad_result.returncode != 0, 'stratum hazard in schema/*.schema.scm fails engine-build')


def script_and_runtime_data_staged_out_of_tree(root):
    if not all(shutil.which(tool) for tool in ('make', 'pkg-config', os.environ.get('CC', 'cc'))):
        print('engine-build tests: skipping out-of-tree script check, missing build tools')
        return
    sdk = build_sdk()
    trench_gen = sdk / 'bin' / 'trench-gen'
    if not trench_gen.is_file():
        print('engine-build tests: skipping out-of-tree script check, trench-gen not built')
        return
    project = root / 'script_project'
    (project / 'src').mkdir(parents=True)
    (project / 'schema').mkdir()
    (project / 'scripts').mkdir()
    (project / 'engine.project').write_text(
        'name script_demo\nmodule sim\nmodule script\nsource src/*.c\nscript scripts/main.scm\n')
    (project / 'schema' / 'quest.schema.scm').write_text(
        '(kind "quest" 4 64\n'
        '  ("stage" i32 #t "1")\n'
        '  ("done" bool #t "false"))\n')
    (project / 'scripts' / 'main.scm').write_text(
        '(define q (ext-spawn! TRENCH_QUEST_KIND_ID))\n'
        '(set! (q \'stage) 7)\n'
        '(define ok-schema (defined? \'*trench-schema*))\n')
    (project / 'src' / 'main.c').write_text(
        '#include "core/file.h"\n'
        '#include "core/mealy_tick.h"\n'
        '#include "gameplay/script/script_mealy.h"\n'
        '#include "quest_schema_gen.h"\n'
        '#include <stdio.h>\n'
        '#include <stdlib.h>\n'
        '#include <string.h>\n'
        'int main(int argc, char **argv)\n'
        '{\n'
        '    if (argc > 0 && argv[0]) CoreSetDataRoot(argv[0]);\n'
        '    TrenchWorld world;\n'
        '    TrenchQuestTable quests;\n'
        '    trench_world_init(&world);\n'
        '    if (!trench_world_register_table(&world, &trench_quest_vtable, &quests, NULL)) return 1;\n'
        '    TrenchScriptMealy *sm = TrenchScriptMealyOpen(&world);\n'
        '    if (!sm) return 2;\n'
        '    if (!TrenchScriptMealyLoad(sm, "main.scm")) { TrenchScriptMealyClose(sm); return 3; }\n'
        '    char *ans = NULL;\n'
        '    bool eval_ok = TrenchScriptMealyEval(sm, "(and ok-schema (= (q \'stage) 7))", &ans);\n'
        '    bool pass = eval_ok && ans && strcmp(ans, "#t") == 0;\n'
        '    free(ans);\n'
        '    if (pass) {\n'
        '        pass = TrenchScriptMealyEval(sm, "(world-save! \\"quest_save.twld\\")", &ans) && ans && strcmp(ans, "#t") == 0;\n'
        '        free(ans);\n'
        '    }\n'
        '    if (pass) {\n'
        '        quests.col_stage[0] = 99;\n'
        '        pass = TrenchScriptMealyEval(sm, "(and (world-load! \\"quest_save.twld\\") (= (q \'stage) 7))", &ans) && ans && strcmp(ans, "#t") == 0;\n'
        '        free(ans);\n'
        '    }\n'
        '    remove("quest_save.twld");\n'
        '    TrenchScriptMealyClose(sm);\n'
        '    return pass ? 0 : 4;\n'
        '}\n')
    result = run_engine_build(project, sdk)
    check(result.returncode == 0,
          f'out-of-tree script project builds: {result.stdout} {result.stderr}')
    check((project / 'build' / 'core' / 'fonts' / 'unifont-17.0.04.bdf.font_c').is_file(),
          'default font staged into build/core/fonts')
    check((project / 'build' / 'core' / 'shaders' / 'toonlit.fs').is_file(),
          'core shaders staged into build/core/shaders')
    check((project / 'build' / 'core' / 'trench_schema_gen.scm').is_file(),
          'trench_schema_gen.scm staged into build/core')

    binary = project / 'build' / 'script_demo'
    for cwd in (project, project / 'build'):
        run = subprocess.run([str(binary)], cwd=cwd, capture_output=True, text=True)
        check(run.returncode == 0,
              f'out-of-tree script project runs from {cwd}: rc={run.returncode} stderr={run.stderr}')
        check('trench-error' not in run.stderr,
              f'out-of-tree TrenchScriptMealyOpen emits no trench-error: {run.stderr}')


def main():
    for test in (sync_tree_replaces_stale_files, module_lines_select_packages,
                 same_named_sources_get_separate_objects, compiles_only_what_changed,
                 sim_project_builds_and_runs_headless, authoring_module_gates_authoring_headers,
                 schema_compilation_builds_extension_tables,
                 script_and_runtime_data_staged_out_of_tree):
        with tempfile.TemporaryDirectory() as temporary:
            test(pathlib.Path(temporary))
    print('engine-build tests: PASS')


if __name__ == '__main__':
    main()