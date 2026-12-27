"""Install this mod only, backing up any previous copy; never upgrades the game/dependencies."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time
import zipfile
import sys
sys.dont_write_bytecode = True
from common.android_build import cache_root

ROOT = Path(__file__).resolve().parents[1]
BASE = '/sdcard/ModData/com.beatgames.beatsaber'
PACKAGE = 'com.beatgames.beatsaber'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--qmod', type=Path, required=True)
    parser.add_argument('--adb', type=Path, default=Path(os.environ['LOCALAPPDATA']) / 'Android/Sdk/platform-tools/adb.exe')
    parser.add_argument('--backup-library-metadata', action='store_true')
    parser.add_argument('--helper', type=Path, help='Companion APK for CPU wake protection')
    args = parser.parse_args()
    def adb(*command, check=True):
        result = subprocess.run([str(args.adb), '-s', args.serial, *map(str, command)], capture_output=True, encoding='utf-8', errors='replace', timeout=60)
        if check and result.returncode:
            raise RuntimeError(result.stderr or result.stdout)
        return result.stdout.strip()
    with zipfile.ZipFile(args.qmod) as z:
        assert z.testzip() is None
        manifest = json.loads(z.read('mod.json'))
        assert manifest['id'] == 'quest-library-sync' and manifest['packageId'] == PACKAGE
        contents = {name: z.read(name) for name in z.namelist()}
    actual = re.search(r'\bversionName=(\S+)', adb('shell', 'dumpsys', 'package', PACKAGE)).group(1)
    if actual != manifest['packageVersion']:
        raise RuntimeError(f'Game {actual} differs from package {manifest["packageVersion"]}')
    for dependency in manifest['dependencies']:
        name = 'lib' + dependency['id'] + '.so'
        found = adb('shell', 'find', BASE + '/Modloader', '-name', name)
        if not found:
            raise RuntimeError('Missing dependency ' + name)
    report = cache_root() / 'evidence/quest-library-sync' / ('install-' + time.strftime('%Y%m%d-%H%M%S'))
    report.mkdir(parents=True)
    destination = BASE + '/Modloader/mods/libquest-library-sync.so'
    if adb('shell', 'ls', destination, check=False):
        adb('pull', destination, report / 'previous.so')
    if args.backup_library_metadata:
        adb('pull', BASE + '/Configs', report / 'Configs')
        adb('pull', BASE + '/Mods/PlaylistManager/Playlists', report / 'Playlists')
    (report / 'package-before.txt').write_text(adb('shell', 'dumpsys', 'package', PACKAGE), encoding='utf-8')
    for name, data in contents.items():
        (report / name).write_bytes(data)
    remote_package = BASE + f'/Packages/{actual}/quest-library-sync_v{manifest["version"]}'
    adb('shell', 'mkdir', '-p', remote_package)
    for name in contents:
        adb('push', report / name, remote_package + '/' + name)
    adb('push', args.qmod, '/sdcard/Download/' + args.qmod.name)
    binary = report / 'libquest-library-sync.so'
    sha = hashlib.sha256(binary.read_bytes()).hexdigest()
    adb('push', binary, destination + '.uploading')
    assert adb('shell', 'sha256sum', destination + '.uploading').split()[0] == sha
    adb('shell', 'am', 'force-stop', PACKAGE)
    if args.helper:
        print(adb('install', '-r', args.helper))
        print(adb('shell', 'am', 'start', '-W', '-n', 'com.indibeningi.questlibrarysync/.SetupActivity'))
    adb('shell', 'mv', destination + '.uploading', destination)
    assert adb('shell', 'sha256sum', destination).split()[0] == sha
    activity = adb('shell', 'cmd', 'package', 'resolve-activity', '--brief', PACKAGE).splitlines()[-1]
    print(adb('shell', 'am', 'start', '-n', activity))
    result = {'game_version': actual, 'mod_version': manifest['version'], 'binary_sha256': sha, 'backup': str(report), 'installed': True}
    (report / 'install-result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
