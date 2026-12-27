"""Kill an encoder process at every step of replacing a song, then run it again."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--worker", type=Path, required=True)
args = parser.parse_args()
WORKER = args.worker.resolve()


def invoke(*values, code=0):
    outcome = subprocess.run([str(WORKER), *map(str, values)], capture_output=True, text=True, timeout=60)
    assert outcome.returncode == code, (outcome.returncode, outcome.stdout, outcome.stderr)
    return json.loads(outcome.stdout) if outcome.stdout.strip() else None


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def map_json(directory):
    return {name: (directory / name).read_bytes() for name in ("Info.dat", "Expert.dat")}


def leftovers(directory):
    return [path.name for path in directory.iterdir() if ".qmc-" in path.name and path.name != ".qmc-originals.json"]


def kill_at(directory, phase, codec="opus"):
    signal = directory.parent / f"{directory.name}-signal"
    signal.unlink(missing_ok=True)
    child = subprocess.Popen(
        [str(WORKER), "--run", str(directory), "--codec", codec, "--phase", phase, "--signal", str(signal)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    try:
        deadline = time.monotonic() + 45
        while not signal.exists():
            assert child.poll() is None, child.communicate()
            assert time.monotonic() < deadline, f"Timed out waiting for {phase}"
            time.sleep(0.01)
        child.kill()  # SIGKILL on POSIX; TerminateProcess on Windows.
        child.communicate(timeout=10)
        assert child.returncode != 0
    finally:
        if child.poll() is None:
            child.kill()
            child.communicate(timeout=10)


with tempfile.TemporaryDirectory(prefix="qmc-process-kill-") as temporary:
    root = Path(temporary)
    original = root / "original"
    invoke("--fixture", original)
    original_hash = digest(original / "song.egg")
    original_bytes = (original / "song.egg").stat().st_size
    original_json = map_json(original)
    summary = []
    for codec in ("opus", "vorbis"):
        for phase in ("created", "encoding", "validated", "renamed"):
            directory = root / f"{codec}-{phase}"
            shutil.copytree(original, directory)
            audio = directory / "song.egg"
            # Killed again and again: what is left never piles up.
            for _ in range(3 if phase == "encoding" else 1):
                kill_at(directory, phase, codec)
                assert len(leftovers(directory)) <= 1, leftovers(directory)
            assert map_json(directory) == original_json
            if phase == "renamed":
                complete = invoke("--verify", audio)
                assert complete["codec"] == codec and complete["target"] == 128
                committed = digest(audio)
            else:
                assert digest(audio) == original_hash, "An interrupted run touched the song"
            if phase in ("validated", "renamed"):
                note = json.loads((directory / ".qmc-originals.json").read_text())["files"]["song.egg"]
                assert note["original_sha256"] == original_hash and note["original_bytes"] == original_bytes
            report = invoke("--run", directory, "--codec", codec)
            complete = invoke("--verify", audio)
            assert complete["codec"] == codec and complete["target"] == 128
            assert not leftovers(directory), leftovers(directory)
            assert audio.stat().st_size <= original_bytes * .95 and map_json(directory) == original_json
            if phase == "renamed":
                assert digest(audio) == committed and report["saved_bytes"] == 0, "Finished audio was encoded again"
            else:
                assert report["saved_bytes"] == original_bytes - audio.stat().st_size > 0
            final = digest(audio)
            assert invoke("--run", directory, "--codec", codec)["saved_bytes"] == 0 and digest(audio) == final
            summary.append(f"{codec}:{phase}")

    # What older versions left cannot stop the song from being compressed.
    old = root / "old-version"
    shutil.copytree(original, old)
    (old / "song.egg.qmc-tmp").write_bytes(b"half a song")
    (old / "song.egg.qmc-0123456789abcdef0123456789abcdef.qmc-tmp").write_bytes(b"half a song")
    (old / "song.egg.qmc-txn.json").write_text('{"temporary": "../outside"}')
    assert invoke("--run", old)["converted_audio"] == 1 and not leftovers(old)

    # A link with our name is removed; what it points to is not ours.
    link = root / "symlink"
    shutil.copytree(original, link)
    target = root / "unrelated-target"
    target.write_bytes(b"never follow this link")
    try:
        (link / "song.egg.qmc-tmp").symlink_to(target)
    except (OSError, NotImplementedError) as error:
        summary.append(f"symlink skipped: {error}")
    else:
        assert invoke("--run", link)["converted_audio"] == 1
        assert target.read_bytes() == b"never follow this link" and not leftovers(link)

print(json.dumps(summary, indent=1))
