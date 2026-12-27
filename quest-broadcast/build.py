"""Runs the PC tests or creates the .qmod for Quest 1.40.8."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile
sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent))
from common import android_build

LIBRARY = 'libquest-broadcast.so'

def compiler_environment():
    """Environment of cl.exe on Windows. Ninja needs it."""
    if os.name != 'nt' or shutil.which('cl'):
        return None
    vswhere = Path(os.environ['ProgramFiles(x86)']) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    found = subprocess.check_output([str(vswhere), '-latest', '-prerelease', '-products', '*',
        '-find', 'VC/Auxiliary/Build/vcvars64.bat'], text=True).splitlines()
    if not found:
        raise RuntimeError('Visual Studio with the C++ tools is missing')
    listing = subprocess.check_output(f'cmd /d /c ""{found[0]}" >nul && set"', text=True, errors='replace')
    return {**dict(line.split('=', 1) for line in listing.splitlines() if '=' in line), 'CC': 'cl', 'CXX': 'cl'}

def resolved_versions(lock):
    listing = json.loads(lock.read_text(encoding='utf-8-sig'))['restoredDependencies']
    return {item['dependency']['id']: item['dependency']['versionRange'] for item in listing}

def dependencies():
    """Carpeta extern con las dependencias restauradas.

    Si ya las tiene otro mod de este repositorio con las mismas versiones, se usan esas:
    `qpm restore` falla mientras libil2cpp 0.6.0 no se pueda descargar.
    """
    def complete(extern):
        return (extern / 'libs/libmetacore.so').is_file() and (extern / 'includes/scotland2').is_dir()
    android_build.link_extern(ROOT, ROOT)
    if complete(ROOT / 'extern'):
        return ROOT / 'extern'
    wanted = resolved_versions(ROOT / 'qpm.shared.json')
    for lock in ROOT.parent.glob('*/qpm.shared.json'):
        if lock.parent != ROOT and complete(lock.parent / 'extern') and resolved_versions(lock) == wanted:
            print('Dependencies from', lock.parent.name)
            return lock.parent / 'extern'
    with android_build.restore_stage(ROOT, ROOT) as stage:
        subprocess.run([str(android_build.qpm_executable(ROOT)), 'restore'], cwd=stage, check=True)
    return ROOT / 'extern'

def package(build, version, readelf):
    stripped = build / 'stripped' / LIBRARY
    stripped.parent.mkdir(exist_ok=True)
    subprocess.run([str(readelf.with_name(readelf.name.replace('readelf', 'strip'))), '--strip-unneeded', '-o', str(stripped), str(build / LIBRARY)], check=True)
    needed = subprocess.check_output([str(readelf), '-d', str(build / LIBRARY)], text=True)
    if 'libc++_shared.so' in needed:
        raise RuntimeError('The headset does not include libc++_shared.so; use ANDROID_STL=c++_static')
    manifest = json.loads((ROOT / 'mod.template.json').read_text(encoding='utf-8'))
    manifest['version'] = version
    output = build / f'QuestBroadcast-{version}.qmod'
    with zipfile.ZipFile(output, 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('mod.json', json.dumps(manifest, indent=2, ensure_ascii=False))
        archive.write(stripped, LIBRARY)
    return output

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host-tests', action='store_true')
    parser.add_argument('--ndk', type=Path)
    args = parser.parse_args()
    import cmake
    import ninja
    suffix = '.exe' if os.name == 'nt' else ''
    cmake_exe = Path(cmake.CMAKE_BIN_DIR) / ('cmake' + suffix)
    ninja_exe = Path(ninja.BIN_DIR) / ('ninja' + suffix)
    configure = [cmake_exe, '-S', ROOT, '-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={ninja_exe}', '-DCMAKE_BUILD_TYPE=Release',
        f'-DEXTERN_DIR={dependencies().as_posix()}']
    environment = None
    if args.host_tests:
        build = android_build.build_directory(ROOT, 'host-ninja')
        environment = compiler_environment()
        commands = [[*configure, '-B', build, '-DBROADCAST_HOST_TESTS=ON'],
                    [cmake_exe, '--build', build],
                    [Path(cmake.CMAKE_BIN_DIR) / ('ctest' + suffix), '--test-dir', build, '--output-on-failure', '--parallel', '4']]
    else:
        ndk = (args.ndk or Path(os.environ.get('ANDROID_NDK_HOME', ''))).resolve()
        toolchain = ndk / 'build/cmake/android.toolchain.cmake'
        if not toolchain.is_file():
            parser.error('Provide --ndk <Android NDK> or ANDROID_NDK_HOME')
        build = android_build.build_directory(ROOT, '1.40.8')
        commands = [[*configure, '-B', build, f'-DCMAKE_TOOLCHAIN_FILE={toolchain}', '-DANDROID_ABI=arm64-v8a',
                     '-DANDROID_PLATFORM=android-29', '-DANDROID_STL=c++_static'],
                    [cmake_exe, '--build', build, '--parallel', '6']]
    for command in commands:
        subprocess.run([str(x) for x in command], cwd=ROOT, check=True, env=environment)
    if not args.host_tests:
        tools = ndk / 'toolchains/llvm/prebuilt' / ('windows-x86_64' if os.name == 'nt' else 'linux-x86_64') / 'bin'
        version = json.loads((ROOT / 'qpm.json').read_text(encoding='utf-8-sig'))['info']['version']
        print('Package:', package(build, version, tools / ('llvm-readelf' + suffix)))

if __name__ == '__main__':
    main()
