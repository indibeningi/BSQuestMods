"""Run isolated native fixtures on an explicitly selected Android device; no mod installation."""
from collections import Counter
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
sys.dont_write_bytecode = True
from common.android_build import cache_root

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', type=Path, required=True)
    parser.add_argument('--serial', required=True)
    args = parser.parse_args()
    def adb(*command, check=True):
        return subprocess.run([str(args.adb), '-s', args.serial, *command], capture_output=True, text=True, timeout=60, check=check)
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    remote = f'/data/local/tmp/qls-tests-{stamp}'
    shared = adb('shell', 'realpath', '/sdcard/Download').stdout.strip() + f'/qls-tests-{stamp}'
    adb('shell', 'mkdir', '-p', remote, shared)
    for name in ['sync-tests', 'crash-worker', 'task-crash-worker']:
        adb('push', str(ROOT / 'build-tests-android' / name), f'{remote}/{name}')
        adb('shell', 'chmod', '700', f'{remote}/{name}')
    result = adb('shell', f'TMPDIR={shared} QLS_TEST_LOCK_ROOT={remote} {remote}/sync-tests', check=False)
    report = {'utc': stamp, 'serial': args.serial, 'isolated_root': shared, 'native_exit': result.returncode,
              'native_output': result.stdout + result.stderr, 'crash_recovery': [], 'task_recovery': [], 'lock_root': remote, 'game_mod_installed': False}
    if result.returncode == 0:
        for point in ['journal', 'moving', 'installed', 'playlist', 'done']:
            directory = f'{shared}/crash-{point}'
            stopped = adb('shell', f'{remote}/crash-worker', 'crash', directory, point, check=False)
            recovered = adb('shell', f'{remote}/crash-worker', 'recover', directory, check=False)
            report['crash_recovery'].append({'boundary': point, 'stop_exit': stopped.returncode, 'recover_exit': recovered.returncode,
                                             'output': recovered.stdout + recovered.stderr})
    report['passed'] = result.returncode == 0 and len(report['crash_recovery']) == 5 and all(x['stop_exit'] == 73 and x['recover_exit'] == 0 for x in report['crash_recovery'])
    if report['passed']:
        for point in ['task-created','task-inventory','staged','task-pass','journal','moving','installed','playlist','queued','done','task-item-applied','task-cancelled']:
            directory = f'{shared}/task-{point}'
            stopped = adb('shell', f'{remote}/task-crash-worker', 'crash', directory, point, check=False)
            mode = 'check-cancel' if point == 'task-cancelled' else 'resume'
            resumed = adb('shell', f'{remote}/task-crash-worker', mode, directory, check=False)
            calls = Counter(x for x in adb('shell', 'cat', directory + '/network.log', check=False).stdout.splitlines() if x.endswith('.zip'))
            # Until its map is on disk, a download only exists in memory.
            reused = max(calls.values(), default=0) <= (2 if point in ['task-created', 'task-inventory', 'staged', 'task-cancelled'] else 1)
            report['task_recovery'].append({'boundary':point,'stop_exit':stopped.returncode,'resume_exit':resumed.returncode,'installed_not_downloaded_again':reused,'output':resumed.stdout + resumed.stderr})
        report['passed'] = len(report['task_recovery']) == 12 and all(x['stop_exit'] == 73 and x['resume_exit'] == 0 and x['installed_not_downloaded_again'] for x in report['task_recovery'])
    output = cache_root() / 'evidence/quest-library-sync/device-native.json'; output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps(report, indent=2))
    # Leave failed fixtures and tiny crash archives available for inspection; never touch real libraries.
    raise SystemExit(0 if report['passed'] else 1)


if __name__ == '__main__':
    main()
