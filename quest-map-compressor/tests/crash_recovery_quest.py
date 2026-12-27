"""Run isolated ARM native suites and real SIGKILL recovery on Quest FUSE storage.

The game is never started/stopped or modified. Executables and disposable map
fixtures live in UUID-owned directories outside all SongCore song libraries.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time
import traceback
import uuid

ROOT = Path(__file__).resolve().parents[1]
SUITES = ("compressor-tests", "opus-tests", "audio-access-tests", "restore-tests", "storage-tests", "jobs-tests",
          "retarget-tests", "virtual-map-tests", "library-tests")
BINARIES = (*SUITES, "crash-worker")
DATA_PARENT = "/sdcard/ModData/com.beatgames.beatsaber/Mods"
EXEC_PARENT = "/data/local/tmp"


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def quote(value):
    return shlex.quote(str(value))


class QuestValidation:
    def __init__(self, args, report):
        self.args = args
        self.report = report
        token = uuid.uuid4().hex
        self.exec_dir = f"{EXEC_PARENT}/qmc-worker-validation-{token}"
        self.data_dir = f"{DATA_PARENT}/QuestMapCompressorWorkerValidation-{token}"
        self.tmp_dir = f"{self.data_dir}/tmp"
        self.created = []
        self.pid_files = []
        self.clients = []
        self.invocations = 0
        self.report.update(token=token, executable_directory=self.exec_dir, fixture_directory=self.data_dir)

    def adb(self, *arguments, timeout=20, check_result=True):
        result = subprocess.run(
            [str(self.args.adb), "-s", self.args.serial, *map(str, arguments)],
            capture_output=True, text=True, timeout=timeout,
        )
        if check_result and result.returncode:
            raise RuntimeError(f"adb {arguments[0]} failed ({result.returncode}): {result.stderr.strip()} {result.stdout.strip()}")
        return result

    def shell(self, command, timeout=20, check_result=True):
        return self.adb("shell", command, timeout=timeout, check_result=check_result)

    def text(self, path):
        return self.shell(f"cat {quote(path)}").stdout.strip()

    def exists(self, path):
        result = self.shell(f"test -e {quote(path)}", check_result=False)
        check(result.returncode in (0, 1), f"Cannot check remote path: {path}")
        return result.returncode == 0

    def canonical(self, path):
        result = self.shell(f"readlink -f {quote(path)}").stdout.strip()
        check(result.startswith("/") and "\n" not in result, f"Invalid canonical remote path: {path}")
        return result

    def digest(self, path):
        output = self.shell(f"sha256sum {quote(path)}").stdout
        digest = output.split()[0] if output.split() else ""
        check(re.fullmatch(r"[0-9a-fA-F]{64}", digest) is not None, f"Invalid SHA-256 output: {path}")
        return digest.lower()

    def size(self, path):
        result = self.shell(f"stat -c %s {quote(path)}").stdout.strip()
        check(result.isdecimal(), f"Invalid file size: {path}")
        return int(result)

    def map_hashes(self, directory):
        return {name: self.digest(f"{directory}/{name}") for name in ("Info.dat", "Expert.dat")}

    def prepare(self):
        for name in BINARIES:
            check((self.args.build_dir / name).is_file(), f"Missing ARM executable: {self.args.build_dir / name}")
        check(self.adb("get-state").stdout.strip() == "device", "Quest is not available as an authorized adb device")
        parents = {EXEC_PARENT: self.canonical(EXEC_PARENT), DATA_PARENT: self.canonical(DATA_PARENT)}
        for path, parent in ((self.exec_dir, EXEC_PARENT), (self.data_dir, DATA_PARENT)):
            # No -p: an existing entry is never adopted as our directory.
            self.shell(f"mkdir {quote(path)}")
            expected = parents[parent] + "/" + path.rsplit("/", 1)[1]
            self.created.append((path, expected))
            check(self.canonical(path) == expected, f"New validation directory escaped its parent: {path}")
        self.shell(f"mkdir {quote(self.tmp_dir)}")
        for name in BINARIES:
            self.adb("push", self.args.build_dir / name, f"{self.exec_dir}/{name}", timeout=60)
        self.shell("chmod 700 " + " ".join(quote(f"{self.exec_dir}/{name}") for name in BINARIES))
        probe = self.shell(f"stat -f -c %T {quote(self.data_dir)}", check_result=False)
        self.report["filesystem"] = {"canonical_fixture_directory": self.canonical(self.data_dir),
                                     "stat_type": probe.stdout.strip(), "probe_error": probe.stderr.strip()}

    def command(self, binary, arguments):
        check(binary in BINARIES, "Only pushed validation executables may be launched")
        self.invocations += 1
        pid_file = f"{self.data_dir}/invoke-{self.invocations}.pid"
        executable = f"{self.exec_dir}/{binary}"
        self.pid_files.append(pid_file)
        # $$ becomes the actual worker/test PID because the shell is replaced.
        command = (f"echo $$ > {quote(pid_file)}; exec env TMPDIR={quote(self.tmp_dir)} "
                   f"{quote(executable)} " + " ".join(quote(value) for value in arguments))
        return command, pid_file

    def run_binary(self, binary, *arguments, parse_json=False, timeout=60):
        command, _ = self.command(binary, arguments)
        result = self.shell(command, timeout=timeout, check_result=False)
        if result.returncode:
            raise RuntimeError(f"{binary} exited {result.returncode}: {result.stdout}\n{result.stderr}")
        return json.loads(result.stdout) if parse_json else result

    def owned_pid(self, pid_file):
        if not self.exists(pid_file):
            return None
        value = self.text(pid_file)
        check(re.fullmatch(r"[0-9]+", value) is not None and int(value) > 1, "Invalid validation worker PID")
        result = self.shell(f"cat /proc/{value}/cmdline", check_result=False)
        if result.returncode:
            # A completed worker need not retain a /proc entry.
            return None
        executable = result.stdout.split("\x00", 1)[0]
        if executable not in {f"{self.exec_dir}/{name}" for name in BINARIES}:
            # The recorded PID may have been recycled; never signal its new owner.
            return None
        return int(value)

    def kill_owned(self, pid_file):
        pid = self.owned_pid(pid_file)
        if pid is not None:
            self.shell(f"kill -9 {pid}")
        return pid

    def kill_at(self, directory, codec, phase):
        signal = f"{directory}/phase-signal"
        command, pid_file = self.command("crash-worker", ("--run", directory, "--codec", codec,
                                                          "--phase", phase, "--signal", signal))
        child = subprocess.Popen([str(self.args.adb), "-s", self.args.serial, "shell", command],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.clients.append(child)
        deadline = time.monotonic() + 45
        while not self.exists(signal):
            if child.poll() is not None:
                raise RuntimeError(f"Worker exited before {phase}: {child.communicate(timeout=20)}")
            check(time.monotonic() < deadline, f"Timed out waiting for worker phase: {phase}")
            time.sleep(0.1)
        check(self.text(signal) == phase, f"Wrong worker phase signal: {phase}")
        pid = self.kill_owned(pid_file)
        check(pid is not None, "Could not establish ownership of the actual Quest worker process")
        stdout, stderr = child.communicate(timeout=20)
        check(child.returncode != 0, "SIGKILL worker unexpectedly exited successfully")
        check(self.owned_pid(pid_file) is None, "Quest worker survived SIGKILL")
        return {"pid": pid, "signal": "SIGKILL", "adb_returncode": child.returncode,
                "stdout": stdout, "stderr": stderr}

    def validate(self):
        self.prepare()
        self.report["native_suites"] = []
        prepared = [(name, self.command(name, ())[0]) for name in SUITES]

        def suite(item):
            name, command = item
            began = time.monotonic()
            result = self.shell(command, timeout=240, check_result=False)
            return {"name": name, "stdout": result.stdout, "stderr": result.stderr, "returncode": result.returncode,
                    "passed": result.returncode == 0, "seconds": round(time.monotonic() - began, 1)}

        # Every suite works in its own temporary folder.
        with ThreadPoolExecutor(3) as pool:
            self.report["native_suites"] = list(pool.map(suite, prepared))
        for entry in self.report["native_suites"]:
            if entry["name"] == "storage-tests":
                match = re.search(r"directory_sync_supported=([01])", entry["stdout"])
                self.report["directory_sync_supported"] = None if not match else match.group(1) == "1"
        failed = [f"{entry['name']}: {entry['stdout']}{entry['stderr']}" for entry in self.report["native_suites"] if not entry["passed"]]
        check(not failed, f"Quest native suites failed: {failed}")
        original = f"{self.data_dir}/original"
        self.run_binary("crash-worker", "--fixture", original)
        original_sha = self.digest(f"{original}/song.egg")
        original_size = self.size(f"{original}/song.egg")
        json_hashes = self.map_hashes(original)
        self.report["fixture"] = {"original_audio_sha256": original_sha, "original_audio_bytes": original_size,
                                  "map_json_sha256": json_hashes}
        self.report["process_kill_cases"] = []
        for codec in ("opus", "vorbis"):
            for phase in ("created", "encoding", "validated", "renamed"):
                directory = f"{self.data_dir}/{codec}-{phase}"
                self.shell(f"cp -R {quote(original)} {quote(directory)}")
                audio = f"{directory}/song.egg"
                candidate = f"{audio}.qmc-tmp"
                entry = {"codec": codec, "phase": phase, "passed": False}
                self.report["process_kill_cases"].append(entry)
                entry["kill"] = self.kill_at(directory, codec, phase)
                check(self.map_hashes(directory) == json_hashes, "Hard kill modified map JSON")
                if phase == "renamed":
                    check(not self.exists(candidate), "Rename left the encoding temporary behind")
                    info = self.run_binary("crash-worker", "--verify", audio, parse_json=True)
                    check(info["codec"] == codec and info["target"] == 128, "Committed audio cannot fully decode")
                    check(self.exists(f"{directory}/.qmc-originals.json"), "Original metadata was not durable before rename")
                    committed_sha = self.digest(audio)
                else:
                    check(self.digest(audio) == original_sha, "Source changed before the atomic rename")
                    check(self.exists(candidate) or phase == "created", "Interrupted encoding temporary is absent")
                    if phase == "validated":
                        self.run_binary("crash-worker", "--verify", candidate, parse_json=True)
                report = self.run_binary("crash-worker", "--run", directory, "--codec", codec, parse_json=True)
                info = self.run_binary("crash-worker", "--verify", audio, parse_json=True)
                after = self.size(audio)
                check(report["saved_bytes"] == (0 if phase == "renamed" else original_size - after), "Resumed operation has incorrect storage accounting")
                check(info["codec"] == codec and info["target"] == 128, "Resumed audio did not fully validate")
                check(after <= original_size * .95, "Resumed conversion did not save at least 5%")
                check(not self.exists(candidate), "Unfinished audio survived the next run")
                if phase == "renamed":
                    check(self.digest(audio) == committed_sha, "Post-rename recovery recoded committed audio")
                check(self.map_hashes(directory) == json_hashes, "Resumed operation changed map JSON")
                final_sha = self.digest(audio)
                repeated = self.run_binary("crash-worker", "--run", directory, "--codec", codec, parse_json=True)
                check(repeated["saved_bytes"] == 0 and self.digest(audio) == final_sha, "Repeat operation changed completed audio")
                check(self.map_hashes(directory) == json_hashes, "Repeat operation changed map JSON")
                entry.update(passed=True, original_or_fully_validated_after_kill=True, resumed_once=True,
                             output_audio_sha256=final_sha, output_bytes=after, saved_bytes=report["saved_bytes"],
                             full_decode=info, unchanged_json=True, repeat_saved_bytes=0)
        check(len(self.report["process_kill_cases"]) == 8, "Expected eight Quest SIGKILL cases")

    def cleanup(self):
        result = {"own_processes_stopped": False, "directories": [], "errors": []}
        processes_safe = True
        for pid_file in self.pid_files:
            try:
                self.kill_owned(pid_file)
                deadline = time.monotonic() + 5
                while self.owned_pid(pid_file) is not None and time.monotonic() < deadline:
                    time.sleep(0.1)
                check(self.owned_pid(pid_file) is None, "A validation process is still alive")
            except Exception as error:
                processes_safe = False
                result["errors"].append(str(error))
        for child in self.clients:
            if child.poll() is None:
                try:
                    child.communicate(timeout=20)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.communicate(timeout=20)
        result["own_processes_stopped"] = processes_safe
        if processes_safe:
            for path, expected in reversed(self.created):
                try:
                    check(self.canonical(path) == expected, "Cleanup canonical path differs from the exact owned directory")
                    # Recheck inside the same remote shell immediately before rm.
                    self.shell(f"test ! -L {quote(path)} && test \"$(readlink -f {quote(path)})\" = {quote(expected)} && rm -rf -- {quote(path)}")
                    check(not self.exists(path), "Owned validation directory was not removed")
                    result["directories"].append({"path": path, "canonical": expected, "removed": True})
                except Exception as error:
                    result["errors"].append(str(error))
        self.report["cleanup"] = result
        return processes_safe and not result["errors"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--adb", type=Path, default=Path(os.environ.get("LOCALAPPDATA", "")) / "Android/Sdk/platform-tools/adb.exe")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-release-quest-1.40.8")
    parser.add_argument("--report", type=Path, default=Path(tempfile.gettempdir()) / "BSQuestMods/evidence/quest-map-compressor/worker-quest.json")
    args = parser.parse_args()
    args.adb = args.adb.resolve()
    args.build_dir = args.build_dir.resolve()
    args.report = args.report.resolve()
    report = {"version": "0.9.1", "serial": args.serial, "started_utc": datetime.now(timezone.utc).isoformat(),
              "build_directory": str(args.build_dir), "status": "running", "game_actions": []}
    validation = QuestValidation(args, report)
    succeeded = False
    try:
        validation.validate()
        succeeded = True
    except BaseException as error:
        report.update(error=str(error), traceback=traceback.format_exc())
    finally:
        try:
            cleanup_ok = validation.cleanup()
        except BaseException as error:
            cleanup_ok = False
            report["cleanup"] = {"errors": [str(error)]}
        report.update(status="passed" if succeeded and cleanup_ok else "failed",
                      finished_utc=datetime.now(timezone.utc).isoformat())
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(json.dumps({"status": report["status"], "report": str(args.report),
                          "native_suites": len(report.get("native_suites", [])),
                          "sigkill_cases": len(report.get("process_kill_cases", []))}))
    return 0 if report["status"] == "passed" else 1


if __name__ == "__main__":
    sys.exit(main())
