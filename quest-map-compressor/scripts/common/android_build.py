"""Versioned Android profiles and binary/tool checks shared by the packagers.

Nothing heavy is written inside the project, which is usually a synced folder:
build trees, QPM dependencies and tools live under cache_root().
"""
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import tempfile

def cache_root():
    """Local, disposable folder. BSQM_CACHE overrides the system temp folder."""
    override = os.environ.get('BSQM_CACHE')
    return Path(override or Path(tempfile.gettempdir()) / 'BSQuestMods').resolve()

def project_key(project_root):
    """Folder name plus a path hash, so two checkouts never share a cache."""
    path = project_root.resolve()
    return f'{path.name}-{hashlib.sha256(os.path.normcase(str(path)).encode()).hexdigest()[:8]}'

def build_directory(project_root, profile):
    return cache_root() / 'build' / project_key(project_root) / profile

def stage_directory(project_root, qpm_root):
    """Where QPM restores one dependency profile."""
    project, profile = project_root.resolve(), qpm_root.resolve()
    key = profile.relative_to(project).as_posix().replace('/', '__')
    return cache_root() / 'qpm' / project_key(project) / ('root' if key == '.' else key)

def _is_link(path):
    try:
        info = os.lstat(path)
    except FileNotFoundError:
        return False
    reparse = getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0)
    return stat.S_ISLNK(info.st_mode) or bool(getattr(info, 'st_file_attributes', 0) & reparse)

def _remove_tree(path):
    def writable(function, name, _):
        os.chmod(name, stat.S_IWRITE)
        function(name)
    shutil.rmtree(path, onerror=writable)

def link_extern(project_root, qpm_root):
    """Make <qpm_root>/extern a junction (symlink outside Windows) into the cache.

    A real extern folder, e.g. from running `qpm restore` by hand, is moved there.
    Syncthing ignores Windows junctions by default.
    """
    link = qpm_root / 'extern'
    target = stage_directory(project_root, qpm_root) / 'extern'
    if _is_link(link):
        if os.path.realpath(link) == os.path.realpath(target):
            target.mkdir(parents=True, exist_ok=True)
            return
        os.rmdir(link) if os.name == 'nt' else os.unlink(link)
    elif link.is_dir() and not any(link.iterdir()):
        link.rmdir()
    elif link.is_dir():
        if target.exists():
            _remove_tree(target)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(link), str(target))
    target.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt':
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
    else:
        os.symlink(target, link, target_is_directory=True)

@contextmanager
def restore_stage(project_root, qpm_root):
    """Run `qpm restore` in the yielded folder instead of the project.

    QPM replaces a linked extern with a real folder, so restoring in place would
    put hundreds of MB back into the project. Only the small files it generates
    are copied back.
    """
    link_extern(project_root, qpm_root)
    stage = stage_directory(project_root, qpm_root)
    before = {}
    for name in ('qpm.json', 'qpm.shared.json', 'extern.cmake', 'qpm_defines.cmake'):
        source = qpm_root / name
        if source.is_file():
            before[name] = source.read_bytes()
            (stage / name).write_bytes(before[name])
        else:
            (stage / name).unlink(missing_ok=True)
    yield stage
    for name in ('qpm.shared.json', 'extern.cmake', 'qpm_defines.cmake'):
        generated = stage / name
        if generated.is_file() and generated.read_bytes() != before.get(name):
            (qpm_root / name).write_bytes(generated.read_bytes())
    link_extern(project_root, qpm_root)

def artifact_directory(project_root, game, version):
    for value in (game, version, project_root.name):
        if not value or '/' in value or '\\' in value or value in ('.', '..'):
            raise ValueError('Invalid artifact path component')
    return project_root.resolve().parent / 'dist' / game / project_root.name / version

@dataclass(frozen=True)
class Target:
    game_version: str
    package_version: str
    qpm_root: Path
    ndk_version: str
    cpp_standard: int
    game_generation: int

def target_config(project_root):
    return json.loads((project_root / "targets.json").read_text(encoding="utf-8-sig"))

def load_target(game_version, project_root):
    root = project_root.resolve()
    config = target_config(root)
    version = game_version or config["default"]
    if version not in config["profiles"]:
        raise ValueError(f"Unknown Beat Saber version: {version}")
    profile = config["profiles"][version]
    directory = (root / profile["qpm_root"]).resolve()
    if not directory.is_relative_to(root):
        raise ValueError("Dependency profile escapes the project directory")
    package_version = profile["package_version"]
    if not package_version.startswith(version + "_"):
        raise ValueError("Profile package version differs from its Beat Saber version")
    return Target(version, package_version, directory, profile["ndk"],
                  int(profile["cpp_standard"]), int(profile["game_generation"]))

def qpm_executable(project_root):
    installed = shutil.which("qpm")
    if installed:
        return installed
    candidate = cache_root() / "tools/qpm/qpm.exe"
    if candidate.is_file():
        return candidate
    raise FileNotFoundError(f"Install QPM before building the Quest package (in PATH or as {candidate})")

def ndk_compatible(path, target):
    if not (path / "build/cmake/android.toolchain.cmake").is_file():
        return False
    source = path / "source.properties"
    if not source.is_file():
        return False
    match = re.search(r"^Pkg\.Revision\s*=\s*(\d+)", source.read_text(encoding="utf-8-sig"), re.MULTILINE)
    return bool(match and int(match.group(1)) >= int(target.ndk_version.split(".")[0]))

def resolve_ndk(target, explicit=None, qpm=None):
    if explicit:
        path = explicit.expanduser().resolve()
        if not ndk_compatible(path, target):
            raise RuntimeError(f"NDK at {path} is missing or older than required {target.ndk_version}")
        return path
    candidates = []
    for name in ("ANDROID_NDK_HOME", "ANDROID_NDK_NEW_HOME", "ANDROID_NDK_LATEST_HOME"):
        if os.environ.get(name):
            candidates.append(Path(os.environ[name]))
    sdk_roots = [Path(os.environ[name]) for name in ("ANDROID_SDK_ROOT", "ANDROID_HOME") if os.environ.get(name)]
    if os.environ.get("LOCALAPPDATA"):
        sdk_roots.append(Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk")
    repositories = [sdk / "ndk" for sdk in sdk_roots]
    if os.environ.get("APPDATA"):
        repositories.append(Path(os.environ["APPDATA"]) / "QPM-RS/ndk")
    for repository in repositories:
        candidates.append(repository / target.ndk_version)
        # QPM can include build metadata, e.g. 29.0.14206865+preview-0.
        candidates.extend(sorted(repository.glob(target.ndk_version + "*"), reverse=True))
    for repository in repositories:
        candidates.extend(sorted(repository.glob("*"), reverse=True))
    for path in candidates:
        if ndk_compatible(path, target):
            return path.resolve()
    qpm = qpm or qpm_executable(target.qpm_root)
    # Resolve installed QPM requirements only. Never download a multi-GB SDK as
    # a surprise side effect of double-clicking the release command.
    for arguments in (("ndk", "path", "--quiet", target.ndk_version),
                      ("ndk", "resolve", "--ignore-missing", "--quiet")):
        result = subprocess.run([str(qpm), *arguments], cwd=target.qpm_root, capture_output=True, text=True)
        if result.returncode == 0:
            for line in reversed(result.stdout.splitlines()):
                path = Path(line.strip().strip('"'))
                if ndk_compatible(path, target):
                    return path.resolve()
    raise FileNotFoundError(f"Android NDK {target.ndk_version} is required. Install it or pass --ndk <directory>.")

def validate_elf(data, label="library"):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ValueError(f"{label}: not an ELF shared library")
    if data[4:7] != b"\x02\x01\x01":
        raise ValueError(f"{label}: expected little-endian ELF64")
    elf_type, machine, version = struct.unpack_from("<HHI", data, 16)
    if elf_type != 3 or machine != 183 or version != 1:
        raise ValueError(f"{label}: expected an AArch64 Android shared library")
    header_size = struct.unpack_from("<H", data, 52)[0]
    if header_size != 64:
        raise ValueError(f"{label}: invalid ELF64 header")

