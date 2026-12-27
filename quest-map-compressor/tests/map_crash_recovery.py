"""Hard-kill conversions and restores at every file replacement, then resume them."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--worker", type=Path, required=True)
WORKER = parser.parse_args().worker.resolve()


def invoke(*values):
    outcome = subprocess.run([str(WORKER), *map(str, values)], capture_output=True, text=True, timeout=60)
    assert outcome.returncode == 0, (values, outcome.returncode, outcome.stdout, outcome.stderr)
    return json.loads(outcome.stdout) if outcome.stdout.strip() else None


def killed(operation, root, original, count):
    """Runs the operation and kills it at its count-th checkpoint; False if it ended first."""
    signal = root.parent / f"{root.name}.signal"
    signal.unlink(missing_ok=True)
    child = subprocess.Popen(
        [str(WORKER), operation, str(root), "--server", str(original), "--kill-at", str(count), "--signal", str(signal)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    deadline = time.monotonic() + 45
    while not signal.exists() and child.poll() is None:
        assert time.monotonic() < deadline, f"{operation} stalled"
        time.sleep(0.01)
    if child.poll() is not None:
        assert child.returncode == 0, child.communicate()
        return False
    child.kill()
    child.communicate(timeout=10)
    return True


with tempfile.TemporaryDirectory(prefix="qmc-map-kill-") as temporary:
    work = Path(temporary)
    original = work / "original"
    invoke("--map-fixture", original)
    plain = work / "plain"
    shutil.copytree(original, plain / "map")
    streamed = work / "streamed"
    shutil.copytree(plain, streamed)
    invoke("--convert-streaming", streamed, "--server", original)
    local = work / "local"
    shutil.copytree(plain, local)
    invoke("--convert-local", local, "--server", original)

    summary = {}
    for name, operation, start in (("streaming", "--convert-streaming", plain), ("local", "--convert-local", plain),
                                   ("local from streaming", "--convert-local", streamed),
                                   ("restore from streaming", "--restore", streamed)):
        reference = work / "reference"
        shutil.copytree(start, reference)
        invoke(operation, reference, "--server", original)
        expected = invoke("--state", reference / "map", original)
        shutil.rmtree(reference)
        kills = 0
        while True:
            root = work / "interrupted"
            shutil.copytree(start, root)
            if not killed(operation, root, original, kills + 1):
                shutil.rmtree(root)
                break
            kills += 1
            # Right after the kill the map is still playable: nothing half written.
            after = invoke("--state", root / "map", original)
            assert after["hash_ok"] and after["data_ok"], (name, kills, after)
            assert after["audio"] in ("original", "marker", "opus") and after["cover"] in ("original", "jpg"), (name, kills, after)
            # Running it again finishes the job, exactly as if it had never stopped.
            invoke(operation, root, "--server", original)
            resumed = invoke("--state", root / "map", original)
            assert resumed == expected, (name, kills, resumed, expected)
            shutil.rmtree(root)
        assert kills >= 2, (name, "no checkpoints reached")
        summary[name] = {"kill_points": kills, "final": expected}
    assert summary["restore from streaming"]["final"]["audio"] == "original"
    assert summary["restore from streaming"]["final"]["compressed"] is False
    print(json.dumps(summary, indent=1))
