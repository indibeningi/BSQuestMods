"""Release safety checks using disposable fixtures, without compilers or devices."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import build
import install_quest


def elf(machine=183, elf_class=2, elf_type=3):
    data = bytearray(128)
    data[:7] = b"\x7fELF" + bytes((elf_class, 1, 1))
    struct.pack_into("<HHI", data, 16, elf_type, machine, 1)
    struct.pack_into("<H", data, 52, 64)
    return bytes(data)


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="qmc-release-tests-")
        self.addCleanup(self.temporary.cleanup)
        self.workspace = Path(self.temporary.name)
        # No test may read or replace the real dependency cache.
        cache = mock.patch.dict(os.environ, {"BSQM_CACHE": str(self.workspace / "cache")})
        cache.start()
        self.addCleanup(cache.stop)
        self.root = self.workspace / "quest-map-compressor"
        self.root.mkdir()
        (self.root / "CMakeLists.txt").write_text("project(QuestMapCompressor VERSION 0.4.0 LANGUAGES C CXX)\n")
        profiles = {
            "1.40.8": {"qpm_root": ".", "ndk": "27.2.12479018", "cpp_standard": 20,
                       "game_generation": 4008, "package_version": "1.40.8_7379"},
            "1.45.3": {"qpm_root": "targets/1.45.3", "ndk": "29.0.14206865", "cpp_standard": 26,
                       "game_generation": 4503, "package_version": "1.45.3_30054"},
        }
        (self.root / "targets.json").write_text(json.dumps({"default": "1.45.3", "profiles": profiles}))
        self.target = build.load_target(project_root=self.root)
        self.target.qpm_root.mkdir(parents=True)
        self.config = {"info": {"id": "quest-map-compressor", "version": "0.4.0"},
                       "workspace": {"qmodOutput": "old.qmod"},
                       "dependencies": [{"id": "beatsaber-hook", "versionRange": "^9.3.0"}]}
        self.write_json(self.target.qpm_root / "qpm.json", self.config)
        self.manifest = {"name": "Quest Map Compressor", "id": "quest-map-compressor", "version": "0.4.0",
                         "packageId": "com.beatgames.beatsaber", "packageVersion": "1.45.3_30054",
                         "modloader": "Scotland2", "modFiles": [], "lateModFiles": ["libquest-map-compressor.so"],
                         "libraryFiles": [], "fileCopies": [], "copyExtensions": [],
                         "dependencies": [{"id": "songcore", "version": ">=1.3.5 <1.4.0"},
                                          {"id": "beatsaber-hook", "version": "^9.3.0"}]}
        self.write_manifest()
        self.shared = {"config": self.config, "restoredDependencies": [
            {"dependency": {"id": "beatsaber-hook", "additionalData": {
                "modLink": "https://example.com/hook-9.4.3.qmod", "soLink": "https://example.com/libbeatsaber-hook.so",
                "overrideSoName": "libbeatsaber-hook.so"}}, "version": "9.4.3"}]}
        self.write_json(self.target.qpm_root / "qpm.shared.json", self.shared)
        (self.target.qpm_root / "extern.cmake").write_text("# fixture\n")
        required_header = self.target.qpm_root / "extern/includes/beatsaber-hook/shared/api.hpp"
        required_header.parent.mkdir(parents=True)
        required_header.write_text("// Fixture API\n")
        runtime = self.target.qpm_root / "extern/libs/libbeatsaber-hook.so"
        runtime.parent.mkdir(parents=True)
        runtime.write_bytes(elf())
        self.directory = self.root / "build-release-quest-1.45.3"
        self.directory.mkdir()
        self.cache = {"QMC_DEVICE_VALIDATION": "OFF", "QMC_QUEST_MOD": "ON",
                      "QMC_GAME_VERSION": "1.45.3_30054", "QMC_GAME_GENERATION": "4503",
                      "QMC_MOD_CPP_STANDARD": "26", "CMAKE_BUILD_TYPE": "Release",
                      "ANDROID_ABI": "arm64-v8a", "QMC_DEPENDENCY_ROOT": str(self.target.qpm_root),
                      "CMAKE_PROJECT_VERSION": "0.4.0"}
        self.write_cache()
        self.binary = self.directory / "libquest-map-compressor.so"
        self.binary.write_bytes(elf())
        (self.directory / "THIRD_PARTY_NOTICES.txt").write_text("Fixture third-party license\n")

    @staticmethod
    def write_json(path, data):
        path.write_text(json.dumps(data), encoding="utf-8")

    def write_manifest(self):
        self.write_json(self.target.qpm_root / "mod.json", self.manifest)

    def write_cache(self):
        (self.directory / "CMakeCache.txt").write_text("\n".join(f"{key}:STRING={value}" for key, value in self.cache.items()) + "\n")

    def package(self):
        with contextlib.redirect_stdout(io.StringIO()):
            return build.package(self.directory, self.target, generate_manifest=False, project_root=self.root)

    def test_deterministic_package_and_exact_runtime_dependencies(self):
        output = self.package()
        first = output.read_bytes()
        os.utime(self.binary, (1000, 1000))
        self.assertEqual(self.package().read_bytes(), first)
        self.assertEqual(output.parent, self.workspace / "dist/1.45.3/quest-map-compressor/0.4.0")
        self.assertEqual(output.name, "QuestMapCompressor-0.4.0-BS-1.45.3.qmod")
        with zipfile.ZipFile(output) as archive:
            self.assertIsNone(archive.testzip())
            self.assertEqual(archive.namelist(), sorted(archive.namelist()))
            self.assertEqual(set(archive.namelist()), {"mod.json", "libquest-map-compressor.so", "THIRD_PARTY_NOTICES.txt"})
            self.assertTrue(all(info.date_time == (1980, 1, 1, 0, 0, 0) for info in archive.infolist()))
            dependencies = {row["id"]: row for row in json.loads(archive.read("mod.json"))["dependencies"]}
            self.assertEqual(dependencies["beatsaber-hook"]["version"], "9.4.3")
            self.assertEqual(dependencies["beatsaber-hook"]["downloadIfMissing"], "https://example.com/hook-9.4.3.qmod")
            self.assertEqual(dependencies["songcore"]["version"], ">=1.3.5 <1.4.0")
        digest = hashlib.sha256(first).hexdigest()
        self.assertTrue(output.with_suffix(".qmod.sha256").read_text().startswith(digest + "  "))
        summary = json.loads((output.parent / "release.json").read_text())
        self.assertEqual(summary["sha256"], digest)
        self.assertEqual(summary["package_version"], "1.45.3_30054")
        self.assertFalse(summary["device_validation"])
        self.assertIn(output.name, (output.parent / "INSTALL.txt").read_text())

    def test_reject_wrong_abi_and_preserve_previous_package(self):
        output = self.package()
        previous = output.read_bytes()
        self.binary.write_bytes(elf(machine=62))
        with self.assertRaisesRegex(ValueError, "AArch64"):
            self.package()
        self.assertEqual(output.read_bytes(), previous)
        self.assertFalse(output.with_suffix(".qmod.partial").exists())

    def test_reject_non_shared_and_truncated_elf(self):
        for data in (b"MZ" + bytes(100), elf(elf_class=1), elf(elf_type=2), b"\x7fELF"):
            with self.subTest(data=data[:8]), self.assertRaises(ValueError):
                build.validate_elf(data)

    def test_reject_missing_main_even_if_dependency_copy_exists(self):
        dependency = self.target.qpm_root / "extern/libs"
        dependency.mkdir(parents=True, exist_ok=True)
        (dependency / self.binary.name).write_bytes(elf())
        self.binary.unlink()
        with self.assertRaisesRegex(FileNotFoundError, "Missing release library"):
            self.package()
        self.assertFalse(build.output_directory(self.target, self.root).exists())

    def test_reject_missing_notices(self):
        (self.directory / "THIRD_PARTY_NOTICES.txt").unlink()
        with self.assertRaisesRegex(FileNotFoundError, "notices"):
            self.package()

    def test_reject_wrong_game_or_mod_version(self):
        for key, value in (("packageVersion", "1.40.8_7379"), ("version", "0.3.0"), ("id", "other-mod")):
            with self.subTest(key=key):
                original = self.manifest[key]
                self.manifest[key] = value
                self.write_manifest()
                with self.assertRaises(RuntimeError):
                    self.package()
                self.manifest[key] = original

    def test_reject_validation_build_and_mixed_profile(self):
        for key, value in (("QMC_DEVICE_VALIDATION", "ON"), ("QMC_GAME_GENERATION", "4008"),
                           ("QMC_GAME_VERSION", "1.40.8_7379"), ("QMC_MOD_CPP_STANDARD", "20"),
                           ("QMC_DEPENDENCY_ROOT", str(self.root)), ("CMAKE_PROJECT_VERSION", "0.3.0")):
            with self.subTest(key=key):
                original = self.cache[key]
                self.cache[key] = value
                self.write_cache()
                with self.assertRaises(RuntimeError):
                    self.package()
                self.cache[key] = original

    def test_reject_duplicate_dependency_and_unsafe_binary_paths(self):
        self.manifest["dependencies"].append(dict(self.manifest["dependencies"][0]))
        self.write_manifest()
        with self.assertRaisesRegex(RuntimeError, "Duplicate runtime"):
            self.package()
        self.manifest["dependencies"].pop()
        self.manifest["libraryFiles"] = ["../escape.so"]
        self.write_manifest()
        with self.assertRaisesRegex(RuntimeError, "Invalid or duplicate"):
            self.package()

    def test_profile_selection_and_escape_rejected(self):
        legacy = build.load_target("1.40.8", self.root)
        self.assertEqual(legacy.package_version, "1.40.8_7379")
        self.assertEqual(legacy.qpm_root, self.root)
        self.assertNotEqual(build.output_directory(legacy, self.root), build.output_directory(self.target, self.root))
        with self.assertRaises(ValueError):
            build.load_target("1.99.0", self.root)
        config = build.target_config(self.root)
        config["profiles"]["1.45.3"]["qpm_root"] = "../outside"
        self.write_json(self.root / "targets.json", config)
        with self.assertRaisesRegex(ValueError, "escapes"):
            build.load_target(project_root=self.root)

    def test_ndk_metadata_directory_and_old_explicit_rejection(self):
        roaming = self.workspace / "roaming"
        ndk = roaming / "QPM-RS/ndk/29.0.14206865+preview-0"
        (ndk / "build/cmake").mkdir(parents=True)
        (ndk / "build/cmake/android.toolchain.cmake").write_text("# fixture\n")
        (ndk / "source.properties").write_text("Pkg.Revision = 29.0.14206865\n")
        with mock.patch.dict(os.environ, {"APPDATA": str(roaming)}, clear=True):
            self.assertEqual(build.resolve_ndk(self.target), ndk)
        (ndk / "source.properties").write_text("Pkg.Revision = 27.2.12479018\n")
        with self.assertRaisesRegex(RuntimeError, "older"):
            build.resolve_ndk(self.target, ndk)

    def test_cmake_version_syncs_profile_without_recopying_dependencies(self):
        self.config["info"]["version"] = "0.3.0"
        self.config["dependencies"][0]["additionalData"] = {"cmake": True}
        self.write_json(self.target.qpm_root / "qpm.json", self.config)
        self.shared["config"] = json.loads(json.dumps(self.config))
        self.shared["config"]["dependencies"][0]["additionalData"] = {}
        self.shared["config"]["workspace"]["scripts"] = {}
        self.write_json(self.target.qpm_root / "qpm.shared.json", self.shared)
        resolved_before = self.shared["restoredDependencies"]
        defines = self.target.qpm_root / "qpm_defines.cmake"
        defines.write_text('set(MOD_VERSION "0.3.0")\nset(MOD_ID "QuestMapCompressor")\n')
        with mock.patch.object(build, "ROOT", self.root), mock.patch.object(build, "qpm_executable", return_value="qpm"), mock.patch.object(build, "execute") as execute:
            build.prepare_profile(self.target)
        config = json.loads((self.target.qpm_root / "qpm.json").read_text())
        self.assertEqual(config["info"]["version"], "0.4.0")
        self.assertEqual(config["workspace"]["qmodOutput"], "QuestMapCompressor-0.4.0-BS-1.45.3.qmod")
        shared = json.loads((self.target.qpm_root / "qpm.shared.json").read_text())
        self.assertEqual(shared["config"]["info"]["version"], "0.4.0")
        self.assertEqual(shared["config"]["workspace"]["qmodOutput"], config["workspace"]["qmodOutput"])
        self.assertEqual(shared["restoredDependencies"], resolved_before)
        self.assertIn('set(MOD_VERSION "0.4.0")', defines.read_text())
        self.assertIn('set(MOD_ID "QuestMapCompressor")', defines.read_text())
        execute.assert_not_called()

    def test_actual_dependency_change_restores(self):
        self.config["dependencies"][0]["versionRange"] = "^9.4.3"
        self.write_json(self.target.qpm_root / "qpm.json", self.config)
        with mock.patch.object(build, "ROOT", self.root), mock.patch.object(build, "qpm_executable", return_value="qpm"), \
             mock.patch.object(build, "require_disk_space") as space, mock.patch.object(build, "execute") as execute:
            build.prepare_profile(self.target)
        stage = build.android_tools.stage_directory(self.root, self.target.qpm_root)
        execute.assert_called_once_with("qpm", "restore", "--offline", cwd=stage)
        space.assert_called_once_with(build.android_tools.cache_root(), operation="restore dependencies")

    def test_structural_change_restores(self):
        self.config["info"]["id"] = "changed-mod-id"
        self.write_json(self.target.qpm_root / "qpm.json", self.config)
        with mock.patch.object(build, "ROOT", self.root), mock.patch.object(build, "qpm_executable", return_value="qpm"), \
             mock.patch.object(build, "require_disk_space"), mock.patch.object(build, "execute") as execute:
            build.prepare_profile(self.target)
        stage = build.android_tools.stage_directory(self.root, self.target.qpm_root)
        execute.assert_called_once_with("qpm", "restore", "--offline", cwd=stage)

    def test_disk_preflight_reports_space_before_heavy_work(self):
        usage = mock.Mock(free=91 * 1024 * 1024)
        with mock.patch.object(build.shutil, "disk_usage", return_value=usage):
            with self.assertRaisesRegex(RuntimeError, "91 MiB free.*256 MiB"):
                build.require_disk_space(self.root / "not-created-build")

    def test_interrupted_restore_repairs_missing_header_or_runtime(self):
        paths = (self.target.qpm_root / "extern/includes/beatsaber-hook/shared/api.hpp",
                 self.target.qpm_root / "extern/libs/libbeatsaber-hook.so")
        for path in paths:
            with self.subTest(path=path.name):
                original = path.read_bytes()
                path.unlink()
                def repair(*arguments, **keywords):
                    path.write_bytes(original)
                with mock.patch.object(build, "ROOT", self.root), mock.patch.object(build, "qpm_executable", return_value="qpm"), \
                     mock.patch.object(build, "require_disk_space"), mock.patch.object(build, "execute", side_effect=repair) as execute, \
                     contextlib.redirect_stdout(io.StringIO()):
                    build.prepare_profile(self.target)
                stage = build.android_tools.stage_directory(self.root, self.target.qpm_root)
                execute.assert_called_once_with("qpm", "restore", "--offline", cwd=stage)
                self.assertEqual(path.read_bytes(), original)

    def test_installer_rejects_different_game_before_any_device_write(self):
        output = self.package()
        response = subprocess.CompletedProcess([], 0, "versionName=1.40.8_7379\n", "")
        arguments = ["install_quest.py", "--serial", "FAKE-SERIAL", "--qmod", str(output)]
        with mock.patch.object(sys, "argv", arguments), \
             mock.patch.object(install_quest, "ROOT", self.root), \
             mock.patch.object(install_quest, "load_target", side_effect=lambda version=None: build.load_target(version, self.root)), \
             mock.patch.object(install_quest, "target_config", side_effect=lambda: build.target_config(self.root)), \
             mock.patch.object(install_quest, "project_version", side_effect=lambda: build.project_version(self.root)), \
             mock.patch.object(install_quest.subprocess, "run", return_value=response) as adb:
            with self.assertRaisesRegex(RuntimeError, "requires exactly 1.45.3_30054"):
                install_quest.main()
        self.assertEqual(adb.call_count, 1)
        self.assertEqual(adb.call_args.args[0][-4:], ["shell", "dumpsys", "package", "com.beatgames.beatsaber"])
        self.assertFalse((self.root / ".tools").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
