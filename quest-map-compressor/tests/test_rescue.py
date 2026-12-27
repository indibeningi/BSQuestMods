"""The PC rescue tool against maps made by the real compressor code."""
import argparse
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
try:
    import rescue_maps as tool
except SystemExit as reason:  # no Zstandard in this Python
    print(f"SKIPPED: {reason}")
    sys.exit(77)

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--worker", type=Path, required=True)
worker = parser.parse_args().worker.resolve()


def contents(folder):
    return {path.name: path.read_bytes() for path in folder.iterdir()}


def invoke(*values):
    outcome = subprocess.run([str(worker), *map(str, values)], capture_output=True, text=True, timeout=60)
    assert outcome.returncode == 0, (outcome.stdout, outcome.stderr)


with tempfile.TemporaryDirectory(prefix="qmc-rescue-test-") as temporary:
    root = Path(temporary)
    original = root / "original"
    invoke("--fixture", original)
    wanted = contents(original)
    packed = io.BytesIO()
    with zipfile.ZipFile(packed, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in wanted.items():
            archive.writestr(name, data)
    identity = tool.map_hash(lambda name: wanted[name], wanted)
    dictionaries = tool.Dictionaries(ROOT / "assets" / "dictionaries")

    def beatsaver(url, limit):
        if url == f"https://r2cdn.beatsaver.com/{identity}.zip":
            return packed.getvalue()
        raise tool.Gone

    def nothing(url, limit):
        raise tool.Gone

    def rescue(maps, server):
        job = tool.Rescue(tool.Folder(maps), dictionaries, server)
        return [job.restore(folder, item) for folder, item in job.look().items()]

    # Opus, with a compressed difficulty and what an interrupted run leaves.
    maps = root / "maps"
    opus = maps / "it's a (map) ñ"
    shutil.copytree(original, root / "plain")
    invoke("--run", root / "plain", "--codec", "opus")
    maps.mkdir()
    (root / "plain").rename(opus)  # the worker reads its arguments in the Windows code page
    assert (opus / "song.egg").read_bytes()[28:36] == b"OpusHead"
    book = tool.zstd.ZstdDict((ROOT / "assets/dictionaries/0001.zdict").read_bytes())
    (opus / "Expert.dat").write_bytes(tool.zstd.compress(wanted["Expert.dat"], zstd_dict=book))
    (opus / "song.egg.qmc-tmp").write_bytes(b"half")
    # Untouched maps are not even listed.
    shutil.copytree(original, maps / "untouched")
    # A streamed song: only its marker is left.
    streamed = maps / "streamed"
    shutil.copytree(original, streamed)
    details = json.dumps({"map_hash": identity, "rate": 44100, "channels": 2, "samples": 1, "removed_bytes": 1}).encode()
    marker = b"OggS" + bytes(60) + tool.MARKER + details
    (streamed / "song.egg").write_bytes(marker)
    (streamed / f"qmc-preview-{identity}.ogg").write_bytes(b"OggS" + bytes(5000))

    lost = root / "lost"
    shutil.copytree(maps, lost)

    results = rescue(maps, beatsaver)
    assert len(results) == 2 and not any(item["problems"] for item in results), results
    for folder in maps.iterdir():
        assert contents(folder) == wanted, folder
    assert rescue(maps, beatsaver) == [], "Finished maps were listed again"

    # Only a newer version is left, with the same song under another name.
    newer = io.BytesIO()
    with zipfile.ZipFile(newer, "w") as archive:
        archive.writestr("Info.dat", wanted["Info.dat"])
        archive.writestr("Expert.dat", b"changed")
        archive.writestr("renamed.egg", wanted["song.egg"])
    address = "https://r2cdn.beatsaver.com/" + "b" * 40 + ".zip"

    def updated(url, limit):
        if url == address:
            return newer.getvalue()
        if url.endswith("/maps/hash/" + identity):
            return json.dumps({"versions": [{"hash": "b" * 40, "downloadURL": address}]}).encode()
        raise tool.Gone

    behind = root / "behind"
    shutil.copytree(lost / opus.name, behind / "map")
    results = rescue(behind, updated)
    assert contents(behind / "map") == wanted and results[0]["songs"] == 1, results

    # Gone from BeatSaver: data still comes back, and nothing is destroyed.
    before = (lost / opus.name / "song.egg").read_bytes()
    results = rescue(lost, nothing)
    assert (lost / opus.name / "Expert.dat").read_bytes() == wanted["Expert.dat"]
    assert (lost / "streamed" / "song.egg").read_bytes() == marker, "A marker was replaced by nothing"
    after = (lost / opus.name / "song.egg").read_bytes()
    if shutil.which("ffmpeg"):
        assert after[29:35] == b"vorbis" and sum(item["converted"] for item in results) == 1
    else:
        assert after == before
    assert sum(len(item["problems"]) for item in results) == (1 if shutil.which("ffmpeg") else 2), results

print(json.dumps({"rescue": "passed", "map": identity}))
