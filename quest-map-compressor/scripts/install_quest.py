"""Developer USB installer for an existing, matching Beat Saber installation.

Normal users should import the qmod in their mod manager, which also resolves
runtime dependency versions. This script never installs or upgrades the game.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time
import zipfile

from build import android_tools, ROOT, load_target, output_directory, project_version, target_config, validate_elf

PACKAGE = "com.beatgames.beatsaber"
BASE = f"/sdcard/ModData/{PACKAGE}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", type=Path, default=Path(os.environ.get("LOCALAPPDATA", "")) / "Android/Sdk/platform-tools/adb.exe")
    parser.add_argument("--serial", required=True)
    parser.add_argument("--qmod", type=Path, help="Explicit qmod to install")
    parser.add_argument("--game-version", choices=tuple(target_config()["profiles"]), help="Select the default release file; newest supported version if omitted")
    parser.add_argument("--verify-reference-dependencies", action="store_true", help="Require exact local reference-library hashes")
    parser.add_argument("--settings", type=Path, help="Apply a prepared config.json before restarting the game")
    args = parser.parse_args()
    if args.settings:
        json.loads(args.settings.read_text(encoding="utf-8-sig"))
    selected = load_target(args.game_version)
    default_name = f"QuestMapCompressor-{project_version()}-BS-{selected.game_version}.qmod"
    qmod = (args.qmod or output_directory(selected) / default_name).resolve()
    with zipfile.ZipFile(qmod) as archive:
        if archive.testzip():
            raise RuntimeError("Qmod ZIP integrity check failed")
        manifest = json.loads(archive.read("mod.json"))
        if manifest.get("id") != "quest-map-compressor" or manifest.get("packageId") != PACKAGE:
            raise RuntimeError("Qmod has an unexpected mod identity")
        if not re.fullmatch(r"\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?", manifest["version"]):
            raise RuntimeError("Invalid qmod version")
        targets = [load_target(version) for version in target_config()["profiles"]]
        target = next((candidate for candidate in targets if candidate.package_version == manifest.get("packageVersion")), None)
        if target is None:
            raise RuntimeError("Qmod targets an unsupported Beat Saber version")
        if args.game_version and target.game_version != args.game_version:
            raise RuntimeError("--game-version differs from the supplied qmod")
        contents = {name: archive.read(name) for name in ("mod.json", "libquest-map-compressor.so", "THIRD_PARTY_NOTICES.txt")}
        validate_elf(contents["libquest-map-compressor.so"], qmod.name)

    def adb(*command, check=True):
        result = subprocess.run([str(args.adb), "-s", args.serial, *command], capture_output=True, text=True, timeout=30)
        if check and result.returncode:
            raise RuntimeError(result.stderr or result.stdout)
        return result.stdout.strip()

    installed = adb("shell", "dumpsys", "package", PACKAGE)
    match = re.search(r"\bversionName=([^\s]+)", installed)
    if not match or match.group(1) != target.package_version:
        actual = match.group(1) if match else "unknown"
        raise RuntimeError(f"Installed Beat Saber is {actual}; this qmod requires exactly {target.package_version}. The game was not changed.")
    expected = {
        "Modloader/mods/libsongcore.so": android_tools.cache_root() / f"reference/SongCore-{target.game_version}.so",
        "Modloader/early_mods/libbsml.so": target.qpm_root / "extern/libs/libbsml.so",
        "Modloader/libs/libbeatsaber-hook.so": target.qpm_root / "extern/libs/libbeatsaber-hook.so",
        "Modloader/libs/libcustom-types.so": target.qpm_root / "extern/libs/libcustom-types.so",
        "Modloader/libs/libpaper2_scotland2.so": target.qpm_root / "extern/libs/libpaper2_scotland2.so",
    }
    if any(dependency["id"] == "flamingo" for dependency in manifest.get("dependencies", [])):
        expected["Modloader/libs/libflamingo.so"] = target.qpm_root / "extern/libs/libflamingo.so"
    for remote, local in expected.items():
        output = adb("shell", "sha256sum", f"{BASE}/{remote}")
        digest = output.split()[0] if output.split() else ""
        if not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            raise RuntimeError(f"Required runtime library is missing: {remote}")
        if args.verify_reference_dependencies and (not local.is_file() or digest != hashlib.sha256(local.read_bytes()).hexdigest()):
            raise RuntimeError(f"Installed dependency differs from the local reference: {remote}")
    staging = android_tools.cache_root() / f"evidence/quest-map-compressor/device-install-{time.time_ns()}"
    staging.mkdir(parents=True, exist_ok=False)
    for name, data in contents.items():
        (staging / name).write_bytes(data)
    destination = f"{BASE}/Modloader/mods/libquest-map-compressor.so"
    package_dir = f"{BASE}/Packages/{target.package_version}/quest-map-compressor_v{manifest['version']}"
    if adb("shell", "ls", destination, check=False):
        backup = staging / f"previous-{int(time.time())}.so"
        adb("pull", destination, str(backup))
        print(f"Previous binary backed up: {backup}")
    adb("shell", "mkdir", "-p", package_dir)
    for name in contents:
        adb("push", str(staging / name), f"{package_dir}/{name}")
    adb("push", str(qmod), f"/sdcard/Download/{qmod.name}")
    adb("push", str(staging / "libquest-map-compressor.so"), destination + ".uploading")
    expected_digest = hashlib.sha256(contents["libquest-map-compressor.so"]).hexdigest()
    if adb("shell", "sha256sum", destination + ".uploading").split()[0] != expected_digest:
        raise RuntimeError("Uploaded mod checksum differs; existing mod was not replaced")
    adb("shell", "am", "force-stop", PACKAGE)
    if args.settings:
        settings_dir = f"{BASE}/Mods/QuestMapCompressor"
        adb("shell", "mkdir", "-p", settings_dir)
        adb("push", str(args.settings), f"{settings_dir}/config.json.uploading")
        adb("shell", "mv", f"{settings_dir}/config.json.uploading", f"{settings_dir}/config.json")
    adb("shell", "mv", destination + ".uploading", destination)
    if adb("shell", "sha256sum", destination).split()[0] != expected_digest:
        raise RuntimeError("Installed mod checksum differs")
    activity = adb("shell", "cmd", "package", "resolve-activity", "--brief", PACKAGE).splitlines()[-1]
    if "/" not in activity:
        raise RuntimeError(f"Cannot resolve game activity: {activity}")
    print(adb("shell", "am", "start", "-n", activity))
    print(f"Installed Quest Map Compressor {manifest['version']} for Beat Saber {target.game_version}; binary SHA-256 verified.")


if __name__ == "__main__":
    main()
