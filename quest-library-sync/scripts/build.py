"""Build/test native core and package separate Quest ABIs. Does not install on a device."""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
sys.dont_write_bytecode = True
import zipfile

ROOT = Path(__file__).resolve().parents[1]
from common import android_build as helper


def execute(*args):
    subprocess.run([str(x) for x in args], cwd=ROOT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--quest', choices=['1.40.8', '1.45.3'])
    parser.add_argument('--ndk', type=Path)
    parser.add_argument('--output-dir', type=Path, help='Override the versioned dist output')
    parser.add_argument('--parallel', default=4, type=int)
    parser.add_argument('--device-validation', action='store_true')
    parser.add_argument('--dependency-sources', type=Path, default=helper.cache_root() / 'deps' / ROOT.name)
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error("--parallel must be positive")
    build = helper.build_directory(ROOT, ('device-' if args.device_validation else '') + args.quest if args.quest else 'host')
    version = re.search(r'project\(QuestLibrarySync VERSION ([0-9.]+)', (ROOT / 'CMakeLists.txt').read_text()).group(1)
    flags = ['-DCMAKE_BUILD_TYPE=Release', '-DQLS_DEVICE_VALIDATION=' + ('ON' if args.device_validation else 'OFF')]
    for name in ['json', 'miniz']:
        source = args.dependency_sources / (name + '-src')
        # Clear obsolete overrides even when reusing an older CMake cache.
        flags.append('-UFETCHCONTENT_SOURCE_DIR_' + name.upper())
        if source.is_dir():
            flags.append(f'-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={source.resolve()}')
    if args.quest:
        target = helper.load_target(args.quest, ROOT)
        ndk = helper.resolve_ndk(target, args.ndk)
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
        flags += ['-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={Path(ninja.BIN_DIR) / ("ninja.exe" if os.name == "nt" else "ninja")}',
                  f'-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake',
                  f'-DCMAKE_ANDROID_NDK={ndk}', '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-26',
                  '-DANDROID_STL=c++_static', '-DQLS_QUEST=ON', '-DQLS_TESTS=OFF',
                  f'-DQLS_DEPENDENCY_ROOT={dep}', f'-DQLS_CPP_STANDARD={target.cpp_standard}',
                  f'-DQLS_GAME_GENERATION={target.game_generation}', f'-DQLS_GAME_VERSION={target.package_version}']
    execute(sys.executable, '-m', 'cmake', '-S', ROOT, '-B', build, *flags)
    execute(sys.executable, '-m', 'cmake', '--build', build, '--config', 'Release', '--parallel', args.parallel)
    if not args.quest:
        import cmake
        execute(Path(cmake.CMAKE_BIN_DIR) / ('ctest.exe' if os.name == 'nt' else 'ctest'), '--test-dir', build, '-C', 'Release', '--output-on-failure', '--no-tests=error')
        return
    manifest = json.loads((target.qpm_root / 'mod.template.json').read_text(encoding='utf-8-sig'))
    manifest.update(name='Quest Library Sync', id='quest-library-sync', version=version,
                    description='Keeps synced playlists, their missing maps and published map updates current in the background, one map at a time. Resumes after closing the game, never disables Play and never reloads songs by itself. Runtime validation scope is documented in VERIFICATION.md.',
                    lateModFiles=['libquest-library-sync.so'])
    # PlaylistCore is optional at runtime; its standard event path also reloads after SongCore refresh.
    library = build / 'libquest-library-sync.so'
    helper.validate_elf(library.read_bytes())
    llvm_bin = ndk / 'toolchains/llvm/prebuilt' / ('windows-x86_64' if os.name == 'nt' else 'linux-x86_64') / 'bin'
    readelf = llvm_bin / ('llvm-readelf.exe' if os.name == 'nt' else 'llvm-readelf')
    dynamic = subprocess.check_output([str(readelf), '-d', str(library)], text=True)
    needed = re.findall(r'NEEDED.*Shared library: \[([^]]+)\]', dynamic)
    system_libraries = {'libc.so', 'libm.so', 'libdl.so', 'liblog.so', 'libandroid.so', 'libsl2.so'}
    declared = {d['id'] for d in manifest['dependencies']}
    for library_name in needed:
        if library_name in system_libraries:
            continue
        dependency_id = library_name.removeprefix('lib').removesuffix('.so')
        if dependency_id not in declared:
            raise RuntimeError(f'No declared QMod dependency for {library_name}; update this profile template')
    strip = ndk / 'toolchains/llvm/prebuilt' / ('windows-x86_64' if os.name == 'nt' else 'linux-x86_64') / 'bin' / ('llvm-strip.exe' if os.name == 'nt' else 'llvm-strip')
    execute(strip, '--strip-unneeded', library)
    output = args.output_dir / args.quest if args.output_dir else helper.artifact_directory(ROOT, args.quest, version + ('-diagnostic' if args.device_validation else ''))
    output.mkdir(parents=True, exist_ok=True)
    package = output / f'QuestLibrarySync-{version}-BS-{args.quest}.qmod'
    import shutil
    shutil.copy2(library, output / library.name)
    (output / 'mod.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('mod.json', json.dumps(manifest, indent=2))
        z.write(library, library.name)
        z.write(build / 'THIRD_PARTY_NOTICES.txt', 'THIRD_PARTY_NOTICES.txt')
        z.write(ROOT / 'README.md', 'README.md')
        z.write(ROOT / 'VERIFICATION.md', 'VERIFICATION.md')
    with zipfile.ZipFile(package) as z:
        assert z.testzip() is None
        helper.validate_elf(z.read(library.name))
    evidence = {'package': str(package), 'sha256': hashlib.sha256(package.read_bytes()).hexdigest(),
                'game': target.package_version, 'elf': 'AArch64', 'zip_crc': 'passed', 'native_dependencies': needed,
                'dependency_manifest_checked': True, 'headset_tested': False}
    (output / 'verification.json').write_text(json.dumps(evidence, indent=2), encoding='utf-8')
    print(json.dumps(evidence, indent=2))


if __name__ == '__main__':
    main()
