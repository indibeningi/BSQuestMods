"""Train the Zstandard dictionary for map data files. Needs Python 3.14+.

  python train_dictionary.py <folder or .tar>... --evaluate
  python train_dictionary.py <folder or .tar>... --output ../assets/dictionaries/0001.zdict

Only beatmap, lightshow and audio-data .dat files are used (never Info.dat).
Do not feed it private or WIP maps: fragments of the samples end up inside the
dictionary, which ships with the mod.

A published dictionary is permanent. Add a new numbered file instead of
replacing one, or maps already compressed on headsets become unreadable.
"""
import argparse
import hashlib
import random
import sys
import tarfile
import time
from pathlib import Path

from compression import zstd

CHUNK = 16 * 1024


def map_files(inputs):
    """Yield (map folder name, file name, bytes)."""
    for source in map(Path, inputs):
        tars = [source] if source.is_file() else sorted(source.rglob("*.tar"))
        for tar_path in tars:
            with tarfile.open(tar_path) as tar:
                for member in tar:
                    parts = [p for p in member.name.split("/") if p != "."]
                    if member.isfile() and len(parts) >= 2:
                        yield parts[-2], parts[-1], tar.extractfile(member).read()
        if source.is_dir():
            for path in source.rglob("*.dat"):
                yield path.parent.name, path.name, path.read_bytes()


def wanted(name, data):
    lower = name.lower()
    if not lower.endswith(".dat") or lower in ("info.dat", "bpminfo.dat"):
        return False
    return data.lstrip(b"\xef\xbb\xbf \r\n\t")[:1] == b"{"


def held_out(map_name):
    return hashlib.sha256(map_name.encode("utf-8", "surrogateescape")).digest()[0] < 26  # ~10 %


def collect(inputs, budget, evaluate):
    """Start and one random chunk of every file, so each map contributes."""
    rng = random.Random(1)
    samples, test, total, files, raw = [], [], 0, 0, 0
    for map_name, name, data in map_files(inputs):
        if not wanted(name, data):
            continue
        files += 1
        raw += len(data)
        if evaluate and held_out(map_name):
            # Reservoir sample of whole files for measuring.
            test.append(data) if len(test) < 500 else None
            if len(test) == 500 and rng.random() < 0.05:
                test[rng.randrange(500)] = data
            continue
        pieces = [data[:CHUNK]]
        if len(data) > 2 * CHUNK:
            at = rng.randrange(CHUNK, len(data) - CHUNK)
            pieces.append(data[at:at + CHUNK])
        samples += pieces
        total += sum(map(len, pieces))
    if total > budget:
        rng.shuffle(samples)
        kept, size = [], 0
        for piece in samples:
            if size + len(piece) > budget:
                break
            kept.append(piece)
            size += len(piece)
        samples, total = kept, size
    print(f"{files} map data files, {raw / 1e9:.2f} GB; training on {len(samples)} samples, {total / 1e6:.0f} MB")
    return samples, test


def train(samples, size, level):
    dictionary = zstd.train_dict(samples, size)
    return zstd.finalize_dict(dictionary, samples, size, level)


def measure(test, level, dictionary):
    start = time.perf_counter()
    packed = [zstd.compress(data, level=level, zstd_dict=dictionary) for data in test]
    seconds = time.perf_counter() - start
    start = time.perf_counter()
    for blob in packed:
        zstd.decompress(blob, zstd_dict=dictionary)
    back = time.perf_counter() - start
    raw = sum(map(len, test))
    return sum(map(len, packed)), raw / seconds / 1e6, raw / back / 1e6


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("inputs", nargs="+")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--size", type=int, default=112 * 1024)
    parser.add_argument("--level", type=int, default=12)
    parser.add_argument("--budget", type=int, default=600 * 1024 * 1024)
    parser.add_argument("--evaluate", action="store_true", help="compare sizes and levels on maps left out of training")
    args = parser.parse_args()
    if args.output and args.output.exists():
        sys.exit(f"{args.output} exists; published dictionaries are never overwritten")
    samples, test = collect(args.inputs, args.budget, args.evaluate)
    if args.evaluate:
        raw = sum(map(len, test))
        print(f"measuring on {len(test)} unseen files, {raw / 1e6:.0f} MB")
        print("level  dictionary   size %   ratio   compress MB/s   decompress MB/s")
        for level in (3, 9, 12, 15, 19):
            packed, fast, back = measure(test, level, None)
            print(f"{level:5}  none        {packed / raw * 100:7.2f}  {raw / packed:6.1f}  {fast:10.0f}  {back:12.0f}", flush=True)
            for size in (112, 512) if level in (12, 19) else (112,):
                dictionary = train(samples, size * 1024, level)
                packed, fast, back = measure(test, level, dictionary)
                print(f"{level:5}  {size:4} KiB    {packed / raw * 100:7.2f}  {raw / packed:6.1f}  {fast:10.0f}  {back:12.0f}", flush=True)
    if args.output:
        dictionary = train(samples, args.size, args.level)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(dictionary.dict_content)
        print(f"wrote {args.output}: {len(dictionary.dict_content)} bytes, id {dictionary.dict_id}, "
              f"sha256 {hashlib.sha256(dictionary.dict_content).hexdigest()}")


if __name__ == "__main__":
    main()
