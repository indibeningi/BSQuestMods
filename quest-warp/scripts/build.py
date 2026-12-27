"""Test the core on the PC, or build and package the Quest mod. Does not install on a device."""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
sys.dont_write_bytecode = True
import zipfile

ROOT = Path(__file__).resolve().parents[1]
from common import android_build as helper

TARGET = 'aarch64-linux-android'


def execute(*args, **options):
    subprocess.run([str(x) for x in args], cwd=options.pop('cwd', ROOT), check=True, **options)


def toolchain_directory(ndk):
    return ndk / 'toolchains/llvm/prebuilt' / ('windows-x86_64' if os.name == 'nt' else 'linux-x86_64') / 'bin'


def tool(directory, name, script=False):
    return directory / (name + ('.cmd' if script else '.exe') if os.name == 'nt' else name)


def path_maps():
    """Compiled files must not carry this computer's folders (user name included)."""
    home = Path.home()
    cargo = Path(os.environ.get('CARGO_HOME') or home / '.cargo')
    rustup = Path(os.environ.get('RUSTUP_HOME') or home / '.rustup')
    # The last matching prefix wins in both rustc and clang: most specific last.
    return [(home, '/home'), (rustup, '/rustup'), (cargo, '/cargo'), (helper.cache_root(), '/cache'), (ROOT, '/quest-warp')]


def cargo_environment(ndk):
    environment = dict(os.environ)
    if ndk is None:
        return environment
    bin_directory = toolchain_directory(ndk)
    clang = tool(bin_directory, 'aarch64-linux-android26-clang', script=True)
    maps = path_maps()
    environment.update({
        'CC_aarch64_linux_android': str(clang),
        'AR_aarch64_linux_android': str(tool(bin_directory, 'llvm-ar')),
        'CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER': str(clang),
        'CFLAGS_aarch64_linux_android': ' '.join(f'-ffile-prefix-map={source.as_posix()}={name}' for source, name in maps),
        # Separated by 0x1f so that folders with spaces survive.
        'CARGO_ENCODED_RUSTFLAGS': '\x1f'.join(f'--remap-path-prefix={source}={name}' for source, name in maps),
    })
    return environment


def build_core(ndk, directory):
    environment = cargo_environment(ndk)
    environment['CARGO_TARGET_DIR'] = str(directory)
    execute('cargo', 'build', '--release', '--locked', '--target', TARGET, cwd=ROOT / 'core', env=environment)
    return directory / TARGET / 'release'


def notices(path):
    """Name, version, licence and licence texts of every Rust crate linked into the mod."""
    metadata = json.loads(subprocess.check_output(
        ['cargo', 'metadata', '--format-version', '1', '--locked', '--filter-platform', TARGET],
        cwd=ROOT / 'core', text=True, encoding='utf-8'))
    nodes = {node['id']: node for node in metadata['resolve']['nodes']}
    linked, pending = set(), [metadata['resolve']['root']]
    while pending:
        for dependency in nodes[pending.pop()]['deps']:
            # Build and development dependencies do not end up in the library.
            if any(kind['kind'] is None for kind in dependency['dep_kinds']) and dependency['pkg'] not in linked:
                linked.add(dependency['pkg'])
                pending.append(dependency['pkg'])
    parts = ['Rust crates linked into libquest-warp-core.so. The Rust standard library is MIT OR Apache-2.0.\n']
    for package in sorted((p for p in metadata['packages'] if p['id'] in linked), key=lambda p: p['name']):
        parts.append(f"\n\n===== {package['name']} {package['version']} ({package['license']}) =====\n")
        folder = Path(package['manifest_path']).parent
        for file in sorted(folder.glob('*')):
            if file.is_file() and file.name.upper().startswith(('LICENSE', 'LICENCE', 'COPYING', 'NOTICE')):
                parts.append(f'\n--- {file.name} ---\n{file.read_text(encoding="utf-8", errors="replace")}')
    path.write_text(''.join(parts), encoding='utf-8', newline='\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--quest', choices=['1.40.8', '1.45.3'])
    parser.add_argument('--ndk', type=Path)
    parser.add_argument('--output-dir', type=Path, help='Override the versioned dist output')
    parser.add_argument('--diagnostic', action='store_true', help='With --quest: also build the adb tool qwcheck')
    parser.add_argument('--parallel', default=4, type=int)
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    cargo_directory = helper.build_directory(ROOT, 'cargo')
    if not args.quest:
        environment = dict(os.environ, CARGO_TARGET_DIR=str(cargo_directory))
        execute('cargo', 'test', '--locked', cwd=ROOT / 'core', env=environment)
        return

    version = re.search(r'project\(QuestWarp VERSION ([0-9.]+)', (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')).group(1)
    target = helper.load_target(args.quest, ROOT)
    ndk = helper.resolve_ndk(target, args.ndk)
    core = build_core(ndk, cargo_directory)
    if args.diagnostic:
        print('Diagnostic tool:', core / 'qwcheck')

    dep = target.qpm_root
    helper.link_extern(ROOT, dep)
    config = json.loads((dep / 'qpm.json').read_text(encoding='utf-8-sig'))
    lock_file = dep / 'qpm.shared.json'
    locked = json.loads(lock_file.read_text(encoding='utf-8-sig')) if lock_file.exists() else {}
    if (not (dep / 'extern.cmake').is_file() or not (dep / 'extern/libs').is_dir()
            or locked.get('config', {}).get('dependencies') != config['dependencies']):
        with helper.restore_stage(ROOT, dep) as stage:
            subprocess.run([str(helper.qpm_executable(ROOT)), 'restore'], cwd=stage, check=True)

    import ninja
    build = helper.build_directory(ROOT, args.quest)
    maps = ' '.join(f'-ffile-prefix-map={source.as_posix()}={name}' for source, name in path_maps())
    execute(sys.executable, '-m', 'cmake', '-S', ROOT, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            f'-DCMAKE_MAKE_PROGRAM={Path(ninja.BIN_DIR) / ("ninja.exe" if os.name == "nt" else "ninja")}',
            f'-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake', f'-DCMAKE_ANDROID_NDK={ndk}',
            '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_static',
            f'-DCMAKE_CXX_FLAGS={maps}', f'-DQW_CORE_LIBRARY={(core / "libwarp_core.a").as_posix()}',
            f'-DQW_DEPENDENCY_ROOT={dep}', f'-DQW_CPP_STANDARD={target.cpp_standard}',
            f'-DQW_GAME_GENERATION={target.game_generation}', f'-DQW_GAME_VERSION={target.package_version}')
    execute(sys.executable, '-m', 'cmake', '--build', build, '--parallel', args.parallel)

    # The menu and, apart from it, the network part.
    library, core_library = build / 'libquest-warp.so', build / 'libquest-warp-core.so'
    llvm = toolchain_directory(ndk)
    manifest = json.loads((dep / 'mod.template.json').read_text(encoding='utf-8-sig'))
    manifest.update(version=version, description=
                    'Sends every TCP connection of the game and its mods through Cloudflare WARP, from inside the game '
                    'process, with an optional kill switch. For networks that block the addresses of BeatSaver and '
                    'leaderboard services.')
    system_libraries = {'libc.so', 'libm.so', 'libdl.so', 'liblog.so', 'libandroid.so', 'libsl2.so', core_library.name}
    declared = {d['id'] for d in manifest['dependencies']}
    interface = {'qw_start', 'qw_set_enabled', 'qw_set_fallback', 'qw_set_kill_switch', 'qw_register', 'qw_test',
                 'qw_status'}
    needed = []
    for built, expected in ((library, {'setup', 'late_load'}), (core_library, interface)):
        helper.validate_elf(built.read_bytes())
        dynamic = subprocess.check_output([str(tool(llvm, 'llvm-readelf')), '-d', str(built)], text=True)
        for library_name in re.findall(r'NEEDED.*Shared library: \[([^]]+)\]', dynamic):
            dependency_id = library_name.removeprefix('lib').removesuffix('.so')
            if library_name not in system_libraries and dependency_id not in declared:
                raise RuntimeError(f'No declared QMod dependency for {library_name}; update this profile template')
            needed.append(library_name)
        exported = subprocess.check_output([str(tool(llvm, 'llvm-nm')), '-D', '--defined-only', str(built)], text=True)
        exported = {line.split()[-1] for line in exported.splitlines() if ' T ' in line}
        if exported != expected:
            raise RuntimeError(f'Unexpected exported functions in {built.name}: {sorted(exported)}')
        execute(tool(llvm, 'llvm-strip'), '--strip-unneeded', built)
        if str(Path.home()).encode() in built.read_bytes() or Path.home().as_posix().encode() in built.read_bytes():
            raise RuntimeError(f'{built.name} still contains paths of this computer')
    needed = sorted(set(needed))

    output = args.output_dir / args.quest if args.output_dir else helper.artifact_directory(ROOT, args.quest, version)
    output.mkdir(parents=True, exist_ok=True)
    package = output / f'QuestWarp-{version}-BS-{args.quest}.qmod'
    notice_file = build / 'THIRD_PARTY_NOTICES.txt'
    notices(notice_file)
    shutil.copy2(library, output / library.name)
    shutil.copy2(core_library, output / core_library.name)
    (output / 'mod.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('mod.json', json.dumps(manifest, indent=2))
        z.write(library, library.name)
        z.write(core_library, core_library.name)
        z.write(notice_file, 'THIRD_PARTY_NOTICES.txt')
        z.write(ROOT / 'README.md', 'README.md')
    with zipfile.ZipFile(package) as z:
        assert z.testzip() is None
        helper.validate_elf(z.read(library.name))
        helper.validate_elf(z.read(core_library.name))
    evidence = {'package': str(package), 'sha256': hashlib.sha256(package.read_bytes()).hexdigest(),
                'game': target.package_version, 'native_dependencies': needed, 'bytes': package.stat().st_size}
    (output / 'verification.json').write_text(json.dumps(evidence, indent=2), encoding='utf-8')
    print(json.dumps(evidence, indent=2))


if __name__ == '__main__':
    main()
