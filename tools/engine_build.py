#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
"""Build a project against an installed or vendored engine SDK.

The project says what it is in engine.project and nothing about how to build it: no rules, no
compiler flags, no paths into the engine. Everything else comes from the SDK, which is found
through pkg-config or named outright, and never lives inside the project."""
import argparse
import concurrent.futures
import datetime
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys

MANIFEST = 'engine.project'
# What a manifest may say. Anything else is a mistake worth stopping for.
KEYS = {'name', 'engine', 'source', 'script', 'assets', 'scenes', 'shaders', 'module'}
# The engine's module archives, each a pkg-config package. A project names the parts it uses;
# without a module line it gets the whole runtime (authoring tools stay out unless asked for).
VALID_MODULES = {'sim', 'audio', 'render', 'core', 'fps', 'iso', 'script', 'authoring'}


def fail(message):
    sys.exit(f'engine-build: {message}')


def read_manifest(path):
    """One key and its value per line, # starts a comment, order does not matter."""
    if not path.is_file():
        fail(f'no {MANIFEST} in {path.parent}')
    project = {'name': None, 'engine': None, 'source': [], 'script': [],
               'assets': [], 'scenes': [], 'shaders': [], 'module': []}
    for number, line in enumerate(path.read_text().splitlines(), 1):
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        key, _, value = line.partition(' ')
        value = value.strip()
        if key not in KEYS or not value:
            fail(f'{path}:{number}: expected one of {" ".join(sorted(KEYS))} and a value')
        if key == 'module' and value not in VALID_MODULES:
            fail(f'{path}:{number}: unknown module `{value}`; expected one of '
                 f'{" ".join(sorted(VALID_MODULES))}')
        if key in ('name', 'engine'):
            project[key] = value
        else:
            project[key].append(value)
    if not project['name']:
        fail(f'{path}: the project needs a name')
    if not re.fullmatch(r'[A-Za-z0-9._-]+', project['name']) or project['name'] in ('.', '..'):
        fail(f'{path}: invalid project name `{project["name"]}`')
    if not project['source']:
        fail(f'{path}: the project needs at least one source')
    return project


def pc_packages(project):
    """Which pkg-config packages the manifest asks for, in the order they were named.

    No module lines: the runtime umbrella. Authoring alone: the umbrella plus the authoring tools,
    whose headers live apart in include-authoring. Explicit modules: exactly those packages, so a
    sim-only project links no raylib, GL or X11 at all."""
    modules = project['module']
    if not modules:
        return ['engine']
    if set(modules) == {'authoring'}:
        return ['engine', 'engine-authoring']
    return [f'engine-{m}' for m in modules]


def pkg_config(sdk, packages, *arguments):
    environment = dict(os.environ)
    if sdk:
        environment['PKG_CONFIG_PATH'] = str(pathlib.Path(sdk).resolve() / 'lib' / 'pkgconfig')
    result = subprocess.run(['pkg-config', *arguments, *packages], capture_output=True, text=True,
                            env=environment)
    if result.returncode:
        where = f'the SDK at {sdk}' if sdk else 'pkg-config'
        fail(f'{where} does not describe the engine: {result.stderr.strip()}')
    return result.stdout.split()


def find_sdk(project_dir, named):
    """Named outright, in the environment, vendored beside the project, beside this tool, or installed."""
    own_prefix = pathlib.Path(__file__).resolve().parent.parent
    for candidate in (named, os.environ.get('ENGINE_SDK'), project_dir / 'sdk', own_prefix):
        if candidate and pathlib.Path(candidate).joinpath('lib/pkgconfig/engine.pc').is_file():
            return pathlib.Path(candidate).resolve()
    if shutil.which('pkg-config') and subprocess.run(['pkg-config', '--exists', 'engine']).returncode == 0:
        return None  # installed: pkg-config knows where everything is
    default_prefix = pathlib.Path.home() / '.local'
    if default_prefix.joinpath('lib/pkgconfig/engine.pc').is_file():
        return default_prefix.resolve()
    fail('no SDK found. Pass --sdk, set ENGINE_SDK, vendor one at ./sdk, or install one')


def warn_if_stale(project_dir, sdk, revision):
    """An SDK built from an older checkout than the engine sitting beside it.

    A stale SDK does not announce itself: the headers are simply older, so the failure arrives as a
    compile error in the project's own source, naming the project's line and suggesting some other
    function. Saying so here costs one git call and turns that into one sentence."""
    if revision in (None, 'unknown'):
        return
    def is_engine(directory):
        return (directory / 'Makefile.core').is_file() and (directory / '.git').exists()

    engine = None
    starts = [pathlib.Path(project_dir), pathlib.Path.cwd()]
    if sdk:
        starts.append(pathlib.Path(sdk))
    for start in starts:
        for directory in (start, *start.parents):
            # The checkout is an ancestor when building inside it, and a sibling from a workspace
            # laid out as engine/ beside Games/ and Tools/, which is how projects here sit.
            for candidate in (directory, directory / 'engine'):
                if is_engine(candidate):
                    engine = candidate
                    break
            if engine:
                break
        if engine:
            break
    if not engine:
        return  # nothing to compare against; an installed SDK on its own is not evidence of staleness
    head = subprocess.run(['git', '-C', str(engine), 'rev-parse', '--short', 'HEAD'],
                          capture_output=True, text=True)
    if head.returncode != 0:
        return
    current = head.stdout.strip()
    if current and not revision.startswith(current):
        print(f'engine-build: warning: this SDK was built from {revision}, but the engine at '
              f'{engine} is now {current}. Rebuild and reinstall it '
              f'(make -f Makefile.core install PREFIX=...) if the build fails oddly.',
              file=sys.stderr)


def check_engine(project, version, revision):
    """A project may say which engine it is meant for, and is not built against another one by
    accident: an exact version or revision, or a floor with >=."""
    wanted = project['engine']
    if not wanted:
        return
    if wanted.startswith('>='):
        floor = wanted[2:].strip()
        if sorted([floor, version.split('-')[0]], key=lambda v: [int(p) for p in v.split('.')])[0] != floor:
            fail(f'this project asks for engine >= {floor}, the SDK is {version}')
        return
    if wanted not in (version, revision):
        fail(f'this project asks for engine {wanted}, the SDK is {version} ({revision})')


def write_stamp(path, project, version, revision, sdk, compiler, cflags, libs, sources):
    """What built this, beside what was built: an engine anyone can check out, and the flags and
    files that went in. A binary with no account of where it came from is the thing that makes a
    build hard to repeat."""
    described = subprocess.run([compiler, '--version'], capture_output=True, text=True)
    lines = [f'project {project["name"]}',
             f'engine {version}',
             f'revision {revision}',
             f'sdk {sdk if sdk else "installed, found through pkg-config"}',
             f'compiler {compiler} ({described.stdout.splitlines()[0] if described.stdout else "?"})',
             f'cflags {" ".join(cflags)}',
             f'libs {" ".join(libs)}',
             f'built {datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")}']
    lines += [f'source {s}' for s in sources]
    lines += [f'module {m}' for m in project['module']]
    lines += [f'script {s}' for s in project['script']]
    path.write_text('\n'.join(lines) + '\n')


def sources_of(project, project_dir):
    files = []
    seen = set()
    for pattern in project['source']:
        matched = sorted(project_dir.glob(pattern))
        if not matched:
            fail(f'no source matches {pattern}')
        for path in matched:
            resolved = path.resolve()
            if resolved not in seen:
                seen.add(resolved)
                files.append(path)
    return files


def object_for(project_dir, objects_dir, source):
    """Where a source's object goes: its path inside the project, so src/util.c and lib/util.c
    cannot overwrite each other."""
    source = pathlib.Path(source)
    try:
        relative = source.resolve().relative_to(pathlib.Path(project_dir).resolve())
    except ValueError:
        relative = pathlib.Path('_outside') / source.name
    return pathlib.Path(objects_dir) / relative.with_suffix('.o')


def _dependencies(depfile):
    """The files a compiler -MMD dependency list names, or None when there is no usable list."""
    try:
        text = depfile.read_text()
    except OSError:
        return None
    _, _, listed = text.replace('\\\n', ' ').partition(':')
    return [pathlib.Path(p) for p in listed.split() if not p.endswith(':')]


def _digest(command):
    return hashlib.sha256('\0'.join(command).encode()).hexdigest()


def _up_to_date(target, source, command):
    """An object is current when it exists, was built by the same command, and is newer than
    its source and every header that source included."""
    record = target.with_suffix('.cmd')
    if not target.is_file() or not record.is_file() or record.read_text() != _digest(command):
        return False
    dependencies = _dependencies(target.with_suffix('.d'))
    if dependencies is None:
        return False
    built = target.stat().st_mtime
    for dependency in [pathlib.Path(source), *dependencies]:
        try:
            if dependency.stat().st_mtime > built:
                return False
        except OSError:
            return False
    return True


def compile_sources(cc, warnings, cflags, sources, project_dir, objects_dir):
    """Compile what changed, in parallel. Returns how many were compiled and every object path."""
    jobs = []
    seen_targets = {}
    for source in sources:
        target = object_for(project_dir, objects_dir, source)
        resolved_target = target.resolve()
        resolved_source = pathlib.Path(source).resolve()
        if resolved_target in seen_targets:
            if seen_targets[resolved_target] == resolved_source:
                continue
            fail(f'two sources map to the same object {target}: '
                 f'{seen_targets[resolved_target]} and {source}')
        seen_targets[resolved_target] = resolved_source
        jobs.append((source, target, [cc, *warnings, *cflags, '-c', str(source), '-o', str(target)]))

    def build(job):
        source, target, command = job
        if _up_to_date(target, source, command):
            return False
        target.parent.mkdir(parents=True, exist_ok=True)
        target.with_suffix('.cmd').unlink(missing_ok=True)
        if subprocess.run(command + ['-MMD', '-MF', str(target.with_suffix('.d'))]).returncode:
            return None
        target.with_suffix('.cmd').write_text(_digest(command))
        return True

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        results = list(pool.map(build, jobs))
    for (source, _, _), result in zip(jobs, results):
        if result is None:
            fail(f'{source} did not compile')
    return sum(1 for r in results if r), [str(target) for _, target, _ in jobs]


def sync_tree(source, destination, output_root):
    """Replace one declared output tree, so removed source assets cannot survive another build."""
    output_root = pathlib.Path(output_root).resolve()
    destination = pathlib.Path(destination).resolve()
    if destination == output_root or output_root not in destination.parents:
        fail(f'refusing to synchronize content outside the build directory: {destination}')
    if destination.is_symlink() or destination.is_file():
        destination.unlink()
    elif destination.exists():
        shutil.rmtree(destination)
    shutil.copytree(source, destination)


def find_trench_gen(sdk):
    """Locate the trench-gen binary in the SDK, beside engine-build, or on PATH."""
    candidates = []
    if sdk:
        candidates.append(pathlib.Path(sdk) / 'bin' / 'trench-gen')
    candidates.append(pathlib.Path(__file__).resolve().parent / 'trench-gen')
    candidates.append(pathlib.Path(__file__).resolve().parent / 'trench-gen' / '.lake' / 'build' / 'bin' / 'trench_gen')
    candidates.append(pathlib.Path.home() / '.local' / 'bin' / 'trench-gen')
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    which = shutil.which('trench-gen')
    return pathlib.Path(which) if which else None


def compile_schemas(project_dir, out, sdk):
    """Compile schema/*.schema.scm -> <out>/gen/<stem>_schema_gen.{h,c} when trench-gen exists."""
    schema_dir = project_dir / 'schema'
    if not schema_dir.is_dir():
        return None, []
    schema_files = sorted(schema_dir.glob('*.schema.scm'))
    if not schema_files:
        return None, []
    trench_gen = find_trench_gen(sdk)
    gen_dir = out / 'gen'
    gen_dir.mkdir(parents=True, exist_ok=True)
    generated_sources = []
    for schema_path in schema_files:
        stem = schema_path.name[:-len('.schema.scm')]
        header_out = gen_dir / f'{stem}_schema_gen.h'
        source_out = gen_dir / f'{stem}_schema_gen.c'
        if trench_gen is None:
            if header_out.is_file() and source_out.is_file():
                generated_sources.append(source_out)
                continue
            fail(f'found {schema_path.relative_to(project_dir)} but trench-gen is not available')
        need_gen = not header_out.is_file() or not source_out.is_file()
        if not need_gen:
            src_mtime = max(schema_path.stat().st_mtime, trench_gen.stat().st_mtime)
            dst_mtime = min(header_out.stat().st_mtime, source_out.stat().st_mtime)
            need_gen = src_mtime > dst_mtime
        if need_gen:
            result = subprocess.run(
                [str(trench_gen), '--schema', str(schema_path),
                 '--header-out', str(header_out), '--source-out', str(source_out)],
                capture_output=True, text=True)
            if result.returncode != 0:
                detail = (result.stderr or result.stdout).strip()
                fail(f'schema compilation failed for {schema_path.relative_to(project_dir)}: {detail}')
        generated_sources.append(source_out)
    return gen_dir, generated_sources


def check_includes(compiler, cflags, sources, project_dir, sdk_includes):
    """The project may reach its own files, the SDK's headers and the system's. Nothing else: a
    project that quietly includes engine internals would be back to depending on this layout."""
    allowed = [project_dir.resolve(), *sdk_includes,
               *(pathlib.Path(p) for p in ('/usr/include', '/usr/lib', '/usr/local/include',
                                           '/usr/local/lib'))]
    for source in sources:
        result = subprocess.run([compiler, '-std=c99', *cflags, '-M', '-MT', 'project', str(source)],
                                capture_output=True, text=True)
        if result.returncode:
            sys.stderr.write(result.stderr)
            fail(f'{source} does not compile')
        for dependency in result.stdout.replace('\\\n', ' ').split(':', 1)[1].split():
            path = pathlib.Path(dependency).resolve()
            if not any(path == directory or directory in path.parents for directory in allowed):
                fail(f'{source} includes {path}, which is outside the project and the SDK')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('project', nargs='?', default='.', type=pathlib.Path)
    parser.add_argument('--sdk', help='an SDK tree to build against')
    parser.add_argument('--out', help='where to put the built project (default: <project>/build)')
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--run', action='store_true', help='run it once it is built')
    args = parser.parse_args()

    project_dir = args.project.resolve()
    project = read_manifest(project_dir / MANIFEST)
    packages = pc_packages(project)
    sdk = find_sdk(project_dir, args.sdk)
    out = pathlib.Path(args.out).resolve() if args.out else project_dir / 'build'
    objects_dir = out / 'objects'
    objects_dir.mkdir(parents=True, exist_ok=True)

    cflags = pkg_config(sdk, packages, '--cflags') + ['-I' + str(project_dir)]
    libs = pkg_config(sdk, packages, '--libs', '--static')
    datadir = pkg_config(sdk, packages, '--variable=datadir')[0]
    version = pkg_config(sdk, packages, '--modversion')[0]
    revision = (pkg_config(sdk, packages, '--variable=revision') or ['unknown'])[0]
    check_engine(project, version, revision)
    sdk_includes = [pathlib.Path(flag[2:]).resolve() for flag in cflags if flag.startswith('-I')]

    gen_dir, gen_sources = compile_schemas(project_dir, out, sdk)
    if gen_dir is not None:
        cflags = [*cflags, '-I' + str(gen_dir), '-I' + str(out)]
        sdk_includes = [*sdk_includes, gen_dir.resolve()]

    sources = sources_of(project, project_dir) + gen_sources
    check_includes(args.cc, cflags, sources, project_dir, sdk_includes)

    # The standard main lives in libtrench_render_gl21: the linker takes it only when the project
    # has none. A sim-only project links no renderer at all and provides its own main.
    warnings = ['-std=c99', '-O2', '-g', '-ffp-contract=off', '-Wall', '-Wextra']
    _, objects = compile_sources(args.cc, warnings, cflags, sources, project_dir, objects_dir)
    binary = out / project['name']
    # One static binary: the SDK's libraries are linked in, so it needs no engine to be installed.
    if subprocess.run([args.cc, *objects, *libs, '-o', str(binary)]).returncode:
        fail('link failed')

    # What the project ships beside it, so the binary finds everything from its own directory.
    for kind in ('assets', 'scenes', 'shaders'):
        for directory in project[kind]:
            source_dir = project_dir / directory
            if not source_dir.is_dir():
                fail(f'{kind} directory {directory} is not there')
            sync_tree(source_dir, out / directory, out)
    for script in project['script']:
        source = project_dir / script
        if not source.is_file():
            fail(f'script {script} is not there')
        (out / source.name).write_bytes(source.read_bytes())
    # The engine's own runtime data travels with the binary, so it runs from anywhere.
    for directory in ('fonts', 'shaders'):
        shutil.copytree(pathlib.Path(datadir) / directory, out / 'core' / directory,
                        dirs_exist_ok=True)
    schema_scm = pathlib.Path(datadir) / 'trench_schema_gen.scm'
    if schema_scm.is_file():
        shutil.copy2(schema_scm, out / 'core' / 'trench_schema_gen.scm')

    write_stamp(out / 'engine-build.stamp', project, version, revision, sdk, args.cc, cflags, libs,
                [str(s.relative_to(project_dir)) for s in sources if project_dir in s.parents])
    warn_if_stale(project_dir, sdk, revision)
    where = sdk if sdk else 'installed, via pkg-config'
    print(f'engine-build: {binary} (engine {version}, sdk: {where})')
    if args.run:
        sys.exit(subprocess.run([str(binary)], cwd=out).returncode)


if __name__ == '__main__':
    main()
