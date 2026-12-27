"""Regression checks for standalone build entry points and source fingerprints."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from common.android_build import build_directory


class SharedBuildTests(unittest.TestCase):
    def test_update_notice_policy(self):
        import cmake
        directory = build_directory(ROOT, "host-common")
        tools = Path(cmake.CMAKE_BIN_DIR)
        suffix = ".exe" if sys.platform == "win32" else ""
        for command in ([sys.executable, "-m", "cmake", "-S", str(ROOT / "tests"), "-B", str(directory)],
                        [sys.executable, "-m", "cmake", "--build", str(directory), "--config", "Release"],
                        [str(tools / ("ctest" + suffix)), "--test-dir", str(directory), "-C", "Release",
                         "--output-on-failure", "--no-tests=error"]):
            result = subprocess.run(command, capture_output=True, text=True, timeout=600)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_update_manifest_picks_the_newest_release(self):
        from scripts.update_manifest import order, releases
        ascending = ['1.2.0-dev.9', '1.2.0-dev.11', '1.2.0', '1.2.1', '1.10.0']
        self.assertEqual(sorted(reversed(ascending), key=order), ascending)
        with tempfile.TemporaryDirectory() as directory:
            for version in ascending:
                folder = Path(directory) / '1.40.8' / 'songcore-fast' / version
                folder.mkdir(parents=True)
                (folder / 'mod.qmod').write_bytes(b'')
            (Path(directory) / '1.40.8' / 'songcore-fast' / '2.0.0').mkdir()  # not packaged
            self.assertEqual(list(releases(Path(directory))), [('songcore-fast', '1.40.8', '1.10.0')])

    def test_two_mods_share_the_same_lock_protocol(self):
        workers = [build_directory(ROOT / mod, "host") / "Release/library-lock-worker.exe"
                   for mod in ("quest-map-compressor", "quest-library-sync")]
        if not all(path.exists() for path in workers):
            self.skipTest("Build both native suites before testing cross-mod locking")
        with tempfile.TemporaryDirectory() as temporary:
            lock = str(Path(temporary) / "mutation.lock")
            for owner, contender in (workers, workers[::-1]):
                for crash in (False, True):
                    process = subprocess.Popen([str(owner), "hold", lock], stdin=subprocess.PIPE,
                                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                    try:
                        self.assertEqual(process.stdout.readline().strip(), "HELD")
                        blocked = subprocess.run([str(contender), "probe", lock], capture_output=True, timeout=10)
                        self.assertEqual(blocked.returncode, 42, blocked.stderr)
                        if crash:
                            process.kill()
                            process.communicate(timeout=10)
                        else:
                            process.communicate("\n", timeout=10)
                        released = subprocess.run([str(contender), "probe", lock], capture_output=True, timeout=10)
                        self.assertEqual(released.returncode, 0, released.stderr)
                    finally:
                        if process.poll() is None:
                            process.kill()
                        process.communicate(timeout=10)

    def test_standalone_entry_points_from_another_directory(self):
        for mod in ("songcore-fast", "playlistcore-fast", "quest-map-compressor", "quest-library-sync"):
            with self.subTest(mod=mod), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary) / mod
                shutil.copytree(ROOT / mod / "scripts", root / "scripts", ignore=shutil.ignore_patterns("__pycache__"))
                if (ROOT / mod / "targets.json").exists():
                    shutil.copyfile(ROOT / mod / "targets.json", root / "targets.json")
                name = "build_fast.py" if mod.endswith("-fast") else "build.py"
                result = subprocess.run([sys.executable, str(root / "scripts" / name), "--help"],
                                        cwd=temporary, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("--output-dir", result.stdout)

    def test_common_sources_participate_in_modern_fingerprint(self):
        # Load the real bundled packager, including its relative imports.
        sys.path.insert(0, str(ROOT / "songcore-fast/scripts"))
        try:
            from common import fast_build
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                profile = root / "versions/1.45.3"
                profile.mkdir(parents=True)
                for name in ("CMakeLists.txt", "qpm.json", "qpm.shared.json", "mod.template.json"):
                    (profile / name).write_text("{}", encoding="utf-8")
                for name in ("scripts/build_fast.py", "scripts/common/fast_build.py", "scripts/common/android_build.py", "include/shared.hpp"):
                    path = root / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text("original", encoding="utf-8")
                (root / "common-sources.json").write_text(json.dumps(["include/shared.hpp"]))
                fast_build.ROOT = root
                original = fast_build.source_hash(profile)
                (root / "include/shared.hpp").write_text("changed", encoding="utf-8")
                self.assertNotEqual(original, fast_build.source_hash(profile))
                changed = fast_build.source_hash(profile)
                (root / "scripts/common/fast_build.py").write_text("changed", encoding="utf-8")
                self.assertNotEqual(changed, fast_build.source_hash(profile))
        finally:
            sys.path.pop(0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
