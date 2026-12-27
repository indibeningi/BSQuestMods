"""Generate the source/package inventory from local manifests; no network or builds."""
import argparse
import json
from pathlib import Path
import re
import zipfile

ROOT = Path(__file__).resolve().parents[1]
START = "<!-- MOD-INVENTORY:START -->"
END = "<!-- MOD-INVENTORY:END -->"
MODS = [
    ("Quest Map Compressor", "quest-map-compressor"),
    ("SongCore Fast", "songcore-fast"),
    ("PlaylistCore Fast", "playlistcore-fast"),
    ("Quest Library Sync", "quest-library-sync"),
    ("Quest WARP", "quest-warp"),
]


def source_version(mod, game):
    root = ROOT / mod
    if mod in ("quest-map-compressor", "quest-library-sync", "quest-warp"):
        return re.search(r"project\(\w+ VERSION ([0-9.]+)", (root / "CMakeLists.txt").read_text(encoding="utf-8-sig")).group(1)
    profile = root if game == "1.40.8" else root / "versions" / game
    return json.loads((profile / "qpm.json").read_text(encoding="utf-8-sig"))["info"]["version"]


def packages(mod, game):
    files = (ROOT / "dist" / game / mod).glob("*/*.qmod")
    found = []
    for path in files:
        with zipfile.ZipFile(path) as archive:
            manifest = json.loads(archive.read("mod.json"))
        if manifest.get("packageVersion", "").startswith(game + "_"):
            version = manifest["version"]
            base, _, pre = version.partition('-')
            key = (tuple(map(int, base.split('.'))), not bool(pre), tuple(map(int,re.findall(r'\d+',pre))))
            found.append((key, version, path))
    return max(found, default=None)


def render():
    summary = ["| Mod | Source 1.40.8 | Source 1.45.3 | Local packages 1.40.8 / 1.45.3 |",
               "| --- | --- | --- | --- |"]
    detail = ["# Source and package status", "",
              "Generated with `python scripts/mod_inventory.py --write`. Numbers come from CMake/QPM and the `mod.json` inside each qmod; they do not certify headset testing.", "",
              "Current packages are in `dist/<game>/<project>/<version>`. The same version can have a different hash: evidence must match the exact bytes.", "",
              "| Mod | Game | Source version | Built package |",
              "| --- | --- | --- | --- |"]
    for name, mod in MODS:
        versions, published = [], []
        for game in ("1.40.8", "1.45.3"):
            version = source_version(mod, game)
            package = packages(mod, game)
            versions.append(version)
            published.append(package[1] if package else "—")
            # dist/ is not published, so no links into it.
            detail.append(f"| {name} | {game} | {version} | {package[1] if package else '—'} |")
        summary.append(f"| {name} | {versions[0]} | {versions[1]} | {' / '.join(published)} |")
    return "\n".join(summary), "\n".join(detail) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true")
    args = parser.parse_args()
    table, detail = render()
    readme = ROOT / "README.md"
    text = readme.read_text(encoding="utf-8")
    before, rest = text.split(START, 1)
    _, after = rest.split(END, 1)
    outputs = {readme: before + START + "\n" + table + "\n" + END + after,
               ROOT / "docs/STATUS.md": detail}
    stale = [path for path, content in outputs.items() if not path.exists() or path.read_text(encoding="utf-8") != content]
    if args.write:
        for path, content in outputs.items():
            path.write_text(content, encoding="utf-8")
    elif stale:
        raise SystemExit("Inventory is stale; run python scripts/mod_inventory.py --write")
    print("Source/package inventory matches manifests")


if __name__ == "__main__":
    main()
