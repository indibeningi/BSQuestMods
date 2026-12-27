"""Prepare local qmods ready to share; no upload or public release is performed."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
sys.dont_write_bytecode = True

from build import ROOT, load_target, output_directory, target_config


def run(*arguments):
    subprocess.run([str(argument) for argument in arguments], cwd=ROOT, check=True)


def main():
    config = target_config()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-version", choices=tuple(config["profiles"]), default=config["default"])
    parser.add_argument("--all", action="store_true", help="Build all supported Beat Saber versions")
    parser.add_argument("--ndk", type=Path, help="Override the installed NDK for Quest builds")
    parser.add_argument("--parallel", type=int, default=6)
    parser.add_argument("--no-open", action="store_true", help="Do not open the output folder")
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error("--parallel must be positive")
    versions = [args.game_version]
    if args.all:
        versions.extend(version for version in config["profiles"] if version not in versions)
    print("Preparing local files to share. This can take several minutes.", flush=True)
    run(sys.executable, ROOT / "tests/test_release.py")
    run(sys.executable, ROOT / "scripts/build.py", "--parallel", args.parallel)
    for version in versions:
        print(f"\nBuilding for Beat Saber {version}...", flush=True)
        arguments = [sys.executable, ROOT / "scripts/build.py", "--quest", "--game-version", version,
                     "--parallel", args.parallel]
        if args.ndk:
            arguments.extend(("--ndk", args.ndk))
        run(*arguments)
    folder = ROOT.parent / "dist" if args.all else output_directory(load_target(versions[0]))
    print(f"\nDone. Share the .qmod file from your game version folder:\n{folder}", flush=True)
    if not args.no_open and os.name == "nt":
        os.startfile(folder)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        print(f"\nCould not prepare the release: {error}", file=sys.stderr, flush=True)
        sys.exit(1)
