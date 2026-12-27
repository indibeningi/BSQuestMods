"""Build tested Quest releases for the selected Beat Saber dependency profile."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
sys.dont_write_bytecode = True
import tempfile
from urllib.parse import urlsplit
import zipfile

ROOT = Path(__file__).resolve().parents[1]

from common import android_build as android_tools
Target = android_tools.Target
validate_elf = android_tools.validate_elf
ndk_compatible = android_tools.ndk_compatible


def target_config(project_root=None):
    return android_tools.target_config(project_root or ROOT)


def load_target(game_version=None, project_root=None):
    return android_tools.load_target(game_version, project_root or ROOT)


def qpm_executable():
    return android_tools.qpm_executable(ROOT)


def resolve_ndk(target, explicit=None):
    return android_tools.resolve_ndk(target, explicit)


def execute(*command, cwd=None):
    subprocess.run([str(arg) for arg in command], cwd=cwd or ROOT, check=True)


def project_version(project_root=None):
    text = ((project_root or ROOT) / "CMakeLists.txt").read_text(encoding="utf-8-sig")
    match = re.search(r"project\(QuestMapCompressor\s+VERSION\s+(\d+\.\d+\.\d+)\b", text)
    if not match:
        raise RuntimeError("CMakeLists.txt does not declare the mod version")
    return match.group(1)


def cached_dependencies():
    """Reuse sources only; keep native and different Android build caches apart."""
    found = {}
    for source in sorted((android_tools.cache_root() / 'deps' / ROOT.name).glob('*-src')):
        if source.is_dir():found[source.name[:-4]]=source
    return [f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={source}"
            for name, source in sorted(found.items())]


def read_cache(build):
    path = build / "CMakeCache.txt"
    if not path.is_file():
        raise FileNotFoundError(f"Missing build cache: {path}")
    result = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if line.startswith(("#", "//")) or ":" not in line or "=" not in line:
            continue
        key, value = line.split("=", 1)
        result[key.split(":", 1)[0]] = value
    return result


def validate_release_cache(build, target):
    cache = read_cache(build)
    required = {"QMC_DEVICE_VALIDATION": "OFF", "QMC_QUEST_MOD": "ON",
                "QMC_GAME_VERSION": target.package_version,
                "QMC_GAME_GENERATION": str(target.game_generation),
                "QMC_MOD_CPP_STANDARD": str(target.cpp_standard),
                "CMAKE_BUILD_TYPE": "Release"}
    for key, value in required.items():
        if cache.get(key) != value:
            raise RuntimeError(f"Build is not a production {target.game_version} build: {key} must be {value}")
    if cache.get("ANDROID_ABI", cache.get("CMAKE_ANDROID_ARCH_ABI")) != "arm64-v8a":
        raise RuntimeError("Build ABI is not arm64-v8a")
    dependency_root = cache.get("QMC_DEPENDENCY_ROOT")
    if not dependency_root or Path(dependency_root).resolve() != target.qpm_root.resolve():
        raise RuntimeError("Build uses a different dependency profile")
    return cache


def output_directory(target, project_root=None):
    root = project_root or ROOT
    return android_tools.artifact_directory(root, target.game_version, project_version(root))


def install_instructions(target, name):
    return (f"QUEST MAP COMPRESSOR FOR BEAT SABER {target.game_version}\n\n"
            f"File to share: {name}\n"
            f"Only for Beat Saber {target.package_version} on Meta Quest.\n\n"
            "1. Check your Beat Saber version before installing.\n"
            "2. Open a mod manager that supports your game (ModsBeforeFriday or QuestPatcher).\n"
            "3. Use its import/upload option and pick the .qmod file in this folder.\n"
            "4. Let it install the dependencies and restart Beat Saber.\n"
            "5. Open Map Compressor in the game's main menu.\n\n"
            "Do not copy the .qmod into a song folder.\n"
            "Compressing audio loses quality. Opus maps need this mod enabled.\n"
            "Before removing the mod, restore the originals from its menu; it needs Internet and free space.\n"
            "The .sha256 file verifies the download. The JSON files are release data.\n")


def pin_runtime_dependencies(manifest, profile_root):
    shared_path = profile_root / "qpm.shared.json"
    if not shared_path.is_file():
        raise FileNotFoundError("Missing resolved QPM dependency metadata")
    shared = json.loads(shared_path.read_text(encoding="utf-8-sig"))
    resolved = {row["dependency"]["id"]: row for row in shared.get("restoredDependencies", [])}
    seen = set()
    for dependency in manifest.get("dependencies", []):
        identity = dependency["id"]
        if identity in seen:
            raise RuntimeError(f"Duplicate runtime dependency: {identity}")
        seen.add(identity)
        if identity in resolved:
            row = resolved[identity]
            version = row["version"]
            if not re.fullmatch(r"\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?", version):
                raise RuntimeError(f"Invalid resolved runtime version: {identity}")
            # The code was linked against this runtime. An older compatible
            # range may lack a newly used export, so require the actual build.
            dependency["version"] = version
            link = row["dependency"].get("additionalData", {}).get("modLink")
            if link:
                dependency["downloadIfMissing"] = link


def package(build, target, output_dir=None, *, generate_manifest=True, project_root=None):
    root = (project_root or ROOT).resolve()
    build = Path(build).resolve()
    cache = validate_release_cache(build, target)
    version = project_version(root)
    if cache.get("CMAKE_PROJECT_VERSION") != version:
        raise RuntimeError("Build cache has a different mod version; rebuild before packaging")
    profile_config = json.loads((target.qpm_root / "qpm.json").read_text(encoding="utf-8-sig"))
    if profile_config["info"]["version"] != version:
        raise RuntimeError("CMake project and QPM profile versions differ")
    if generate_manifest:
        execute(qpm_executable(), "qmod", "manifest", cwd=target.qpm_root)
    manifest_path = target.qpm_root / "mod.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    if manifest.get("version") != version or manifest.get("id") != "quest-map-compressor":
        raise RuntimeError("Generated manifest has the wrong mod identity or version")
    if manifest.get("packageId") != "com.beatgames.beatsaber" or manifest.get("packageVersion") != target.package_version:
        raise RuntimeError("Generated manifest targets a different Beat Saber version")
    if manifest.get("modloader", "").lower() != "scotland2":
        raise RuntimeError("Generated manifest must use Scotland2")
    if manifest.get("fileCopies") or manifest.get("copyExtensions"):
        raise RuntimeError("Release packager does not support unlisted file-copy assets")
    pin_runtime_dependencies(manifest, target.qpm_root)
    files = {"mod.json": (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode("utf-8")}
    notices = build / "THIRD_PARTY_NOTICES.txt"
    if not notices.is_file() or not notices.stat().st_size:
        raise FileNotFoundError(f"Missing third-party notices: {notices}")
    files["THIRD_PARTY_NOTICES.txt"] = notices.read_bytes()
    binary_names = manifest.get("modFiles", []) + manifest.get("lateModFiles", []) + manifest.get("libraryFiles", [])
    if "libquest-map-compressor.so" not in binary_names:
        raise RuntimeError("Manifest does not include the mod library")
    for name in binary_names:
        if not isinstance(name, str) or not name.endswith(".so") or Path(name).name != name or "\\" in name or name in files:
            raise RuntimeError(f"Invalid or duplicate library filename: {name}")
        # The main mod must come from this exact build; never fall back to a
        # stale copy in another dependency profile.
        folders = (build,) if name == "libquest-map-compressor.so" else (build, target.qpm_root / "extern/libs")
        source = next((folder / name for folder in folders if (folder / name).is_file()), None)
        if source is None:
            raise FileNotFoundError(f"Missing release library: {name}")
        data = source.read_bytes()
        validate_elf(data, name)
        files[name] = data
    folder = Path(output_dir) if output_dir is not None else output_directory(target, root)
    folder.mkdir(parents=True, exist_ok=True)
    output = folder / f"QuestMapCompressor-{version}-BS-{target.game_version}.qmod"
    temporary = output.with_suffix(".qmod.partial")
    try:
        with zipfile.ZipFile(temporary, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for name, data in sorted(files.items()):
                entry = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
                entry.compress_type = zipfile.ZIP_DEFLATED
                entry.create_system = 3
                entry.external_attr = 0o100644 << 16
                archive.writestr(entry, data)
        with zipfile.ZipFile(temporary) as archive:
            if archive.testzip() or set(archive.namelist()) != set(files):
                raise RuntimeError("Qmod ZIP verification failed")
        temporary.replace(output)
    finally:
        temporary.unlink(missing_ok=True)
    for name, data in files.items():
        if name.endswith(".so"):(folder / name).write_bytes(data)
    digest = hashlib.sha256(output.read_bytes()).hexdigest()
    output.with_suffix(".qmod.sha256").write_text(f"{digest}  {output.name}\n", encoding="ascii")
    (folder / "mod.json").write_bytes(files["mod.json"])
    summary = {"name": manifest["name"], "mod_version": version, "game_version": target.game_version,
               "package_version": target.package_version, "filename": output.name, "sha256": digest,
               "bytes": output.stat().st_size, "abi": "arm64-v8a", "device_validation": False,
               "cpp_standard": target.cpp_standard, "game_generation": target.game_generation,
               "dependencies": manifest.get("dependencies", []),
               "files": {name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()} for name, data in sorted(files.items())}}
    (folder / "release.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (folder / "INSTALL.txt").write_text(install_instructions(target, output.name), encoding="utf-8")
    print(f"\nPackage ready: {output}\nSHA-256: {digest}", flush=True)
    return output


def atomic_write(path, text):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                         prefix=path.name + ".", suffix=".tmp", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(text)
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def require_disk_space(path, minimum_bytes=256 * 1024 * 1024, operation="build"):
    probe = Path(path).resolve()
    while not probe.exists():
        probe = probe.parent
    free = shutil.disk_usage(probe).free
    if free < minimum_bytes:
        raise RuntimeError(f"Not enough space to {operation}: {free // (1024 * 1024)} MiB free; "
                           f"at least {minimum_bytes // (1024 * 1024)} MiB are needed. "
                           "Free some space and run PACKAGE-COMPRESSOR.cmd again.")


def dependency_configuration(config):
    """Compare declarations while ignoring release labels and QPM defaults."""
    result = json.loads(json.dumps(config))
    result.setdefault("info", {}).pop("version", None)
    workspace = result.setdefault("workspace", {})
    workspace.pop("qmodOutput", None)
    workspace.setdefault("scripts", {})
    for dependency in result.get("dependencies", []):
        additional = dependency.setdefault("additionalData", {})
        # QPM omits this legacy generation hint from shared.config after every
        # restore. Ignoring its dropped true value prevents endless recopies;
        # ranges, IDs, includeQmod and every other declaration are compared.
        if additional.get("cmake") is True:
            additional.pop("cmake")
    return result


def sync_profile_version(target, shared, version, output_name):
    restored = shared["config"]
    if restored.get("info", {}).get("version") != version or restored.get("workspace", {}).get("qmodOutput") != output_name:
        restored.setdefault("info", {})["version"] = version
        restored.setdefault("workspace", {})["qmodOutput"] = output_name
        atomic_write(target.qpm_root / "qpm.shared.json", json.dumps(shared, ensure_ascii=False, indent=2) + "\n")
    defines = target.qpm_root / "qpm_defines.cmake"
    if defines.is_file():
        before = defines.read_text(encoding="utf-8-sig")
        after = re.sub(r'(?m)^(\s*set\(\s*MOD_VERSION\s+)(?:"[^"]*"|[^\s)]+)(\s*\))',
                       lambda match: match.group(1) + f'"{version}"' + match.group(2), before)
        if after != before:
            atomic_write(defines, after)


def missing_profile_files(target, config, shared):
    """Check a few required files instead of trusting an interrupted restore."""
    missing = []
    includes = target.qpm_root / "extern/includes"
    libraries = target.qpm_root / "extern/libs"
    resolved = {row["dependency"]["id"]: row for row in shared.get("restoredDependencies", [])}
    headers = {
        "beatsaber-hook": "shared/api.hpp" if target.game_generation >= 4503 else "shared/utils/il2cpp-functions.hpp",
        "bs-cordl": "include/GlobalNamespace/MediaAsyncLoader.hpp",
        "bsml": "shared/BSML.hpp",
    }
    for declaration in config.get("dependencies", []):
        identity = declaration["id"]
        folder = includes / identity
        if not folder.is_dir():
            missing.append(str(folder))
        elif identity in headers:
            header = folder / headers[identity]
            if not header.is_file() or not header.stat().st_size:
                missing.append(str(header))
        row = resolved.get(identity)
        if row is None:
            missing.append(f"QPM metadata: {identity}")
            continue
        additional = row["dependency"].get("additionalData", {})
        link = additional.get("soLink")
        override = additional.get("overrideSoName")
        if not additional.get("headersOnly") and (link or override):
            name = override or Path(urlsplit(link).path).name
            if not name or Path(name).name != name or "\\" in name:
                missing.append(f"QPM library metadata: {identity}")
                continue
            library = libraries / name
            if not library.is_file() or not library.stat().st_size:
                missing.append(str(library))
    return missing


def prepare_profile(target):
    config = json.loads((target.qpm_root / "qpm.json").read_text(encoding="utf-8-sig"))
    version = project_version()
    output_name = f"QuestMapCompressor-{version}-BS-{target.game_version}.qmod"
    changed = config["info"]["version"] != version or config.get("workspace", {}).get("qmodOutput") != output_name
    config["info"]["version"] = version
    config.setdefault("workspace", {})["qmodOutput"] = output_name
    if changed:
        path = target.qpm_root / "qpm.json"
        atomic_write(path, json.dumps(config, ensure_ascii=False, indent=2) + "\n")
    shared_path = target.qpm_root / "qpm.shared.json"
    if not (target.qpm_root / "extern.cmake").is_file() or not shared_path.is_file():
        require_disk_space(android_tools.cache_root(), operation="restore dependencies")
        with android_tools.restore_stage(ROOT, target.qpm_root) as stage:
            execute(qpm_executable(), "restore", cwd=stage)
    else:
        shared = json.loads(shared_path.read_text(encoding="utf-8-sig"))
        restored = shared.get("config", {})
        missing = missing_profile_files(target, config, shared)
        if dependency_configuration(restored) != dependency_configuration(config) or missing:
            require_disk_space(android_tools.cache_root(), operation="restore dependencies")
            if missing:
                print(f"Repairing incomplete dependencies ({len(missing)} files or folders)...", flush=True)
            with android_tools.restore_stage(ROOT, target.qpm_root) as stage:
                execute(qpm_executable(), "restore", "--offline", cwd=stage)
        else:
            # A release label change does not require copying hundreds of MB
            # of unchanged headers. Keep all resolved dependency records intact.
            sync_profile_version(target, shared, version, output_name)
    shared = json.loads(shared_path.read_text(encoding="utf-8-sig"))
    missing = missing_profile_files(target, config, shared)
    if missing:
        raise RuntimeError("Dependency restore is incomplete: " + "; ".join(missing[:3]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quest", action="store_true")
    parser.add_argument("--game-version", choices=tuple(target_config()["profiles"]))
    parser.add_argument("--ndk", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--output-dir", type=Path, help="Candidate folder; keep published packages unchanged")
    parser.add_argument("--parallel", type=int, default=6)
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error("--parallel must be positive")
    target = load_target(args.game_version)
    default_build = "host"
    if args.quest:
        default_build = target.game_version
    build = (args.build_dir or android_tools.build_directory(ROOT, default_build)).resolve()
    if (build / "CMakeCache.txt").is_file():
        previous = read_cache(build).get("CMAKE_HOME_DIRECTORY")
        if previous and Path(previous).resolve() != ROOT:
            parser.error(f"{build} belongs to a moved project; choose a fresh --build-dir")
    options = cached_dependencies() + ["-DCMAKE_BUILD_TYPE=Release", "-DQMC_DEVICE_VALIDATION=OFF"]
    if args.quest:
        android_tools.link_extern(ROOT, target.qpm_root)
        prepare_profile(target)
        ndk = resolve_ndk(target, args.ndk)
        import ninja
        ninja_exe = Path(ninja.BIN_DIR) / ("ninja.exe" if os.name == "nt" else "ninja")
        options += ["-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                    f"-DCMAKE_ANDROID_NDK={ndk}", f"-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake",
                    "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-26", "-DANDROID_STL=c++_static",
                    "-DQMC_QUEST_MOD=ON", "-DQMC_TESTS=OFF", f"-DQMC_DEPENDENCY_ROOT={target.qpm_root}",
                    f"-DQMC_GAME_VERSION={target.package_version}", f"-DQMC_GAME_GENERATION={target.game_generation}",
                    f"-DQMC_MOD_CPP_STANDARD={target.cpp_standard}"]
    else:
        options += ["-DQMC_QUEST_MOD=OFF", "-DQMC_TESTS=ON", "-DQMC_MOD_CPP_STANDARD=20"]
    require_disk_space(build)
    execute(sys.executable, "-m", "cmake", "-S", ROOT, "-B", build, *options)
    execute(sys.executable, "-m", "cmake", "--build", build, "--config", "Release", "--parallel", args.parallel)
    if args.quest:
        package(build, target, output_dir=args.output_dir)
    else:
        import cmake
        ctest = Path(cmake.CMAKE_BIN_DIR) / ("ctest.exe" if os.name == "nt" else "ctest")
        execute(ctest, "--test-dir", build, "-C", "Release", "--output-on-failure")
        executable = build / ('Release/map-compressor.exe' if os.name == 'nt' else 'map-compressor')
        if os.name == 'nt' and not executable.is_file():
            executable = build / 'map-compressor.exe'  # single-config generators such as Ninja
        output = android_tools.artifact_directory(ROOT, 'pc', project_version())
        output.mkdir(parents=True, exist_ok=True)
        shutil.copy2(executable, output / executable.name)


if __name__ == "__main__":
    main()
