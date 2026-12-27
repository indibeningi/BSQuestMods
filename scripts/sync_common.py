"""Synchronize the small shared sources vendored by standalone mod checkouts."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DESTINATIONS = {
    "quest-map-compressor/scripts/common": ["android_build.py"],
    "quest-library-sync/scripts/common": ["android_build.py"],
    "quest-warp/scripts/common": ["android_build.py"],
    "quest-warp/vendor/bsquest-common": ["update_policy.hpp", "update_notice.hpp", "update_notice.cpp"],
    "quest-map-compressor/vendor/bsquest-common": ["storage.cpp", "storage.hpp", "library_lock.cpp", "library_lock.hpp", "update_policy.hpp", "update_notice.hpp", "update_notice.cpp"],
    "quest-library-sync/vendor/bsquest-common": ["storage.cpp", "storage.hpp", "library_lock.cpp", "library_lock.hpp", "And64InlineHook.cpp", "update_policy.hpp", "update_notice.hpp", "update_notice.cpp"],
    "songcore-fast/vendor/bsquest-common": ["And64InlineHook.cpp", "hook_compatibility_arm64.cpp", "update_policy.hpp", "update_notice.hpp", "update_notice.cpp"],
    "playlistcore-fast/vendor/bsquest-common": ["And64InlineHook.cpp", "hook_compatibility_arm64.cpp", "update_policy.hpp", "update_notice.hpp", "update_notice.cpp"],
    "songcore-fast/scripts/common": ["fast_build.py", "android_build.py"],
    "playlistcore-fast/scripts/common": ["fast_build.py", "android_build.py"],
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Fail on drift; write nothing")
    args = parser.parse_args()
    stale = []
    for directory, names in DESTINATIONS.items():
        target = ROOT / directory
        payloads = {name: (ROOT / "common" / name).read_bytes() for name in names}
        manifest = {"source": "BSQuestMods/common", "sha256": {
            name: hashlib.sha256(data).hexdigest() for name, data in payloads.items()}}
        payloads["sources.json"] = (json.dumps(manifest, indent=2) + "\n").encode()
        for name, data in payloads.items():
            path = target / name
            if not path.is_file() or path.read_bytes() != data:
                stale.append(str(path.relative_to(ROOT)))
                if not args.check:
                    target.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(data)
    if args.check and stale:
        raise SystemExit("Run python scripts/sync_common.py:\n" + "\n".join(stale))
    print("Common sources match" if args.check else f"Updated {len(stale)} vendored files")


if __name__ == "__main__":
    main()
