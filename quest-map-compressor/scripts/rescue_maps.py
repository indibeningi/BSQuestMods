"""Recover maps converted by Quest Map Compressor without the mod, from a PC.

For a headset where the mod no longer loads or was removed before pressing
"Restore originals". Expands notes and lights, and downloads the original songs
from BeatSaver. Only looks unless --apply is given.

    python rescue_maps.py --adb              what would be done, on a USB headset
    python rescue_maps.py --adb --apply      do it
    python rescue_maps.py C:\\copy --apply    the same on a folder of maps

Every file is replaced on its own once it is complete: it can be stopped and run
again. Needs Python 3.14, or an earlier one with `pip install backports.zstd`.
A song BeatSaver no longer has is converted to Vorbis if ffmpeg is installed.
"""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import urllib.error
import urllib.request
import zipfile

try:
    from compression import zstd
except ImportError:
    try:
        from backports import zstd
    except ImportError:
        sys.exit("Needs Python 3.14 or newer, or: pip install backports.zstd")

MAPS = "/sdcard/ModData/com.beatgames.beatsaber/Mods/SongCore"
GAME = "com.beatgames.beatsaber"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
MARKER = b"QMC-VIRTUAL-SONG\n"
MAX_DOWNLOAD = 256 << 20
MAX_DATA = 256 << 20
NOTES = (".qmc-originals.json", ".qmc-results.json")


def is_leftover(name):
    return (name.endswith((".qmc-tmp", ".qmc-new.tmp", ".qmc-txn.json")) or name == ".qmc-restore.json"
            or name.startswith(".qmc-restore-") or (name.startswith(".qmc-write-") and name.endswith(".tmp")))


class Folder:
    """Maps in a folder of this computer."""
    def __init__(self, root):
        self.root = Path(root).resolve(strict=True)

    def scan(self):
        found = {}
        for path in self.root.rglob("*"):
            if path.is_file() and not path.is_symlink():
                with path.open("rb") as stream:
                    found[str(path)] = (path.stat().st_size, stream.read(36))
        return found

    @staticmethod
    def split(path):
        return str(Path(path).parent), Path(path).name

    @staticmethod
    def join(folder, name):
        return str(Path(folder) / name)

    def read(self, path):
        return Path(path).read_bytes()

    def write(self, path, data):
        temporary = Path(path + ".qmc-tmp")
        try:
            with temporary.open("wb") as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)

    def remove(self, path):
        Path(path).unlink(missing_ok=True)

    def free(self):
        return shutil.disk_usage(self.root).free


class Headset:
    """Maps on a headset, through adb."""
    def __init__(self, adb, serial, root):
        self.command = [adb, *(["-s", serial] if serial else [])]
        self.root = root

    def run(self, *arguments, data=None):
        result = subprocess.run([*self.command, *arguments], input=data, capture_output=True, timeout=300)
        if result.returncode:
            raise RuntimeError((result.stderr or result.stdout).decode(errors="replace").strip() or "adb failed")
        return result.stdout

    def shell(self, command):
        return self.run("exec-out", command)

    def game_running(self):
        return subprocess.run([*self.command, "shell", "pidof", GAME], capture_output=True, timeout=30).returncode == 0

    def scan(self):
        # The size of everything, then the first bytes of what this mod changes.
        listing = self.shell(f"find {shlex.quote(self.root)} -type f -printf '%s %p\\n'")
        found = {}
        for line in listing.decode("utf-8", "surrogateescape").split("\n"):
            size, _, path = line.partition(" ")
            if size.isdecimal():
                found[path] = (int(size), b"")
        if not found:
            raise RuntimeError(f"No files in {self.root} on the headset")
        wanted = [path for path, (size, _) in found.items() if size >= 36 and path.endswith((".dat", ".egg", ".ogg"))]
        script = "while IFS= read -r f; do set -- \"$@\" \"$f\"; done; head -q -c 36 \"$@\" | base64"

        def heads(batch):
            # As text: adb on Windows rewrites line ends in what it reads.
            data = base64.b64decode(self.run("shell", "-T", script, data=("\n".join(batch) + "\n").encode("utf-8", "surrogateescape")))
            if len(data) != 36 * len(batch):
                raise RuntimeError("The headset did not return every file; is something else changing the maps?")
            for index, path in enumerate(batch):
                found[path] = (found[path][0], data[index * 36:index * 36 + 36])

        with ThreadPoolExecutor(6) as pool:
            list(pool.map(heads, [wanted[start:start + 300] for start in range(0, len(wanted), 300)]))
        return found

    @staticmethod
    def split(path):
        return str(PurePosixPath(path).parent), PurePosixPath(path).name

    @staticmethod
    def join(folder, name):
        return folder + "/" + name

    def read(self, path):
        return self.shell("cat " + shlex.quote(path))

    def write(self, path, data):
        temporary = path + ".qmc-tmp"
        quoted = shlex.quote(temporary)
        with tempfile.TemporaryDirectory(prefix="qmc-rescue-") as folder:
            local = Path(folder) / "file"
            local.write_bytes(data)
            try:
                self.run("push", str(local), temporary)
                digest = self.shell("sha256sum " + quoted).split()[0].decode()
                if digest != hashlib.sha256(data).hexdigest():
                    raise RuntimeError("The copy on the headset differs")
                self.run("shell", f"sync {quoted}; mv -f {quoted} {shlex.quote(path)}")
            except BaseException:
                subprocess.run([*self.command, "shell", "rm -f " + quoted], capture_output=True, timeout=60)
                raise

    def remove(self, path):
        self.run("shell", "rm -f " + shlex.quote(path))

    def free(self):
        return int(self.shell("df -k " + shlex.quote(self.root)).split(b"\n")[1].split()[3]) * 1024


class Dictionaries:
    def __init__(self, folder):
        self.known = {}
        for path in sorted(Path(folder).glob("*.zdict")):
            data = path.read_bytes()
            self.known[struct.unpack_from("<I", data, 4)[0]] = zstd.ZstdDict(data)
        if not self.known:
            sys.exit(f"No map dictionaries (*.zdict) in {folder}")

    def expand(self, data):
        frame = zstd.get_frame_info(data)
        if frame.decompressed_size is None or frame.decompressed_size > MAX_DATA:
            raise RuntimeError("Invalid compressed file")
        if frame.dictionary_id and frame.dictionary_id not in self.known:
            raise RuntimeError("Compressed by a newer version: its dictionary is missing")
        plain = zstd.decompress(data, zstd_dict=self.known.get(frame.dictionary_id))
        if len(plain) != frame.decompressed_size:
            raise RuntimeError("Truncated compressed file")
        return plain


def hash_names(info, name):
    if "_songFilename" in info:
        return [name, *(level["_beatmapFilename"] for group in info.get("_difficultyBeatmapSets", [])
                        for level in group["_difficultyBeatmaps"])]
    names = [name, info["audio"]["audioDataFilename"]]
    for level in info["difficultyBeatmaps"]:
        names += [level["beatmapDataFilename"], level["lightshowDataFilename"]]
    return names


def map_hash(read, names):
    """The identity of a map in BeatSaver, over its expanded files."""
    name = "info.dat" if "info.dat" in names else "Info.dat"
    first = read(name)
    digest = hashlib.sha1()
    for item in hash_names(json.loads(first.decode("utf-8-sig")), name):
        digest.update(first if item == name else read(item))
    return digest.hexdigest()


class Gone(Exception):
    """BeatSaver does not have this version any more."""


def download(url, limit):
    request = urllib.request.Request(url, headers={"User-Agent": "QuestMapCompressor-rescue"})
    for attempt in range(3):
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                data = response.read(limit + 1)
            if len(data) > limit:
                raise RuntimeError("Download too large")
            return data
        except urllib.error.HTTPError as error:
            if error.code in (404, 410):
                raise Gone from None
            if attempt == 2 or error.code not in (429, 500, 502, 503, 504):
                raise
        except (urllib.error.URLError, TimeoutError, ConnectionError):
            if attempt == 2:
                raise
        threading.Event().wait(2 << attempt)


def original_files(identity, server=download):
    """Yields the ZIP of this version, then of newer ones: (is it this one, ZIP)."""
    def opened(url):
        archive = zipfile.ZipFile(io.BytesIO(server(url, MAX_DOWNLOAD)))
        return map_hash(archive.read, archive.namelist()) == identity, archive

    tried = f"https://r2cdn.beatsaver.com/{identity}.zip"
    try:
        yield opened(tried)
    except Gone:
        pass
    try:
        found = json.loads(server(f"https://api.beatsaver.com/maps/hash/{identity}", 4 << 20))
    except Gone:
        return
    for version in found.get("versions", []):
        url = version["downloadURL"]
        if url != tried and url.startswith(("https://r2cdn.beatsaver.com/", "https://cdn.beatsaver.com/")):
            try:
                yield opened(url)
            except Gone:
                pass


def find_original(identity, name, note, server=download):
    """The song: named the same in the same version, or with the noted contents
    in any. BeatSaver keeps only the latest version, often with the same song."""
    digest = note.get("original_sha256")
    for exact, archive in original_files(identity, server):
        if not digest:
            if exact and name in archive.namelist():
                return archive.read(name)
            continue
        for entry in archive.infolist():
            if entry.file_size == note["original_bytes"]:
                data = archive.read(entry)
                if hashlib.sha256(data).hexdigest() == digest:
                    return data
    return None


def marker_of(data):
    at = data.find(MARKER)
    return json.loads(data[at + len(MARKER):]) if at >= 0 else None


def to_vorbis(data):
    tool = shutil.which("ffmpeg")
    if not tool:
        return None
    with tempfile.TemporaryDirectory(prefix="qmc-rescue-") as folder:
        source, target = Path(folder) / "in.opus", Path(folder) / "out.ogg"
        source.write_bytes(data)
        subprocess.run([tool, "-v", "error", "-i", str(source), "-map", "0:a", "-c:a", "libvorbis", "-q:a", "6", str(target)],
                       check=True, capture_output=True, timeout=600)
        return target.read_bytes()


class Rescue:
    def __init__(self, storage, dictionaries, server=download):
        self.storage, self.dictionaries, self.server = storage, dictionaries, server

    def look(self):
        """Folder -> files; only the ones that need something."""
        folders = {}
        for path, (size, head) in self.storage.scan().items():
            folder, name = self.storage.split(path)
            folders.setdefault(folder, {})[name] = (size, head)
        work = {}
        for folder, files in folders.items():
            if "Info.dat" not in files and "info.dat" not in files:
                continue  # not a map
            packed = [name for name, (_, head) in files.items() if head.startswith(ZSTD_MAGIC) and name.endswith(".dat")]
            songs = [name for name, (size, head) in files.items()
                     if head.startswith(b"OggS") and not name.startswith("qmc-preview-") and not is_leftover(name)
                     and (head[28:36] == b"OpusHead" or 64 <= size <= 4096)]
            extra = [name for name in files if is_leftover(name)]
            if packed or songs or extra:
                work[folder] = {"packed": packed, "songs": songs, "extra": extra, "files": files}
        return work

    def restore(self, folder, item):
        storage, path = self.storage, lambda name: self.storage.join(folder, name)
        result = {"expanded": 0, "songs": 0, "converted": 0, "problems": []}
        for name in item["extra"]:
            storage.remove(path(name))
        for name in item["packed"]:
            try:
                storage.write(path(name), self.dictionaries.expand(storage.read(path(name))))
                result["expanded"] += 1
            except (RuntimeError, zstd.ZstdError) as error:
                result["problems"].append(f"{name}: {error}")
        songs = {}
        for name in item["songs"]:
            data = storage.read(path(name))
            marker = marker_of(data)
            if marker or data[28:36] == b"OpusHead":
                songs[name] = (data, marker)
        if songs:
            self.restore_songs(folder, item, songs, result)
        if not result["problems"] and not result["converted"]:
            for name in item["files"]:
                if name.startswith("qmc-preview-") or name in NOTES:
                    storage.remove(path(name))
        return result

    def restore_songs(self, folder, item, songs, result):
        storage, path = self.storage, lambda name: self.storage.join(folder, name)
        noted = {}
        if NOTES[0] in item["files"]:
            noted = json.loads(storage.read(path(NOTES[0])))
        identity = next((marker["map_hash"] for _, marker in songs.values() if marker), None) or noted.get("map_hash")
        identity = (identity or map_hash(lambda name: storage.read(path(name)), item["files"])).lower()
        for name, (data, marker) in songs.items():
            original = find_original(identity, name, noted.get("files", {}).get(name, {}), self.server)
            if original:
                storage.write(path(name), original)
                result["songs"] += 1
            elif marker:
                result["problems"].append(f"{name}: BeatSaver no longer has this version; the song is lost")
            elif playable := to_vorbis(data):
                storage.write(path(name), playable)
                result["converted"] += 1
            else:
                result["problems"].append(f"{name}: not on BeatSaver; install ffmpeg to convert it")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", nargs="?", help=f"folder with the maps (default with --adb: {MAPS})")
    parser.add_argument("--adb", action="store_true", help="work on a headset connected by USB")
    parser.add_argument("--adb-path", default=shutil.which("adb") or
                        os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "platform-tools", "adb.exe"))
    parser.add_argument("--serial")
    parser.add_argument("--dictionaries", type=Path,
                        default=Path(__file__).resolve().parents[1] / "assets" / "dictionaries")
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--apply", action="store_true", help="change the maps; otherwise only look")
    args = parser.parse_args()
    if not args.adb and not args.folder:
        parser.error("give a folder, or --adb")
    storage = Headset(args.adb_path, args.serial, args.folder or MAPS) if args.adb else Folder(args.folder)
    if args.adb and args.apply and storage.game_running():
        sys.exit("Close Beat Saber on the headset first.")
    rescue = Rescue(storage, Dictionaries(args.dictionaries))
    print("Looking at the maps...", flush=True)
    work = rescue.look()
    print(f"{len(work)} maps to recover: {sum(len(item['packed']) for item in work.values())} compressed files, "
          f"{sum(len(item['songs']) for item in work.values())} songs. Free: {storage.free() / 2**30:.1f} GiB")
    if not args.apply or not work:
        if work:
            print("Nothing was changed. Add --apply to do it.")
        return 0
    totals = {"expanded": 0, "songs": 0, "converted": 0}
    failed, done, lock = [], 0, threading.Lock()

    def one(entry):
        nonlocal done
        folder, item = entry
        try:
            # Room for a song, so that a full disk stops here.
            if storage.free() < 256 << 20:
                raise RuntimeError("Less than 256 MiB free")
            result = rescue.restore(folder, item)
        except Exception as error:  # one map must not stop the others
            result = {"problems": [f"{type(error).__name__}: {error}"]}
        with lock:
            done += 1
            for key in totals:
                totals[key] += result.get(key, 0)
            failed.extend(f"{storage.split(folder)[1]}: {text}" for text in result["problems"])
            print(f"\r{done}/{len(work)}", end="", flush=True)

    with ThreadPoolExecutor(max(1, args.workers)) as pool:
        list(pool.map(one, work.items()))
    print(f"\nExpanded files: {totals['expanded']}; original songs: {totals['songs']}; converted to Vorbis: {totals['converted']}")
    for line in failed:
        print("  " + line)
    print("Some maps are pending; run it again to retry them." if failed else "Every map plays without the mod now.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
