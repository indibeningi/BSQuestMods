# Building from source

[Home](../README.md)

## Requirements

- Windows, Python 3, [QPM](https://github.com/QuestPackageManager/QPM.CLI) and Git.
- `python -m pip install cmake ninja`
- Android NDK r27 (Beat Saber 1.40.8) and r29 (1.45.3).
- Visual Studio C++ tools for the PC tests.
- Rust with `rustup target add aarch64-linux-android`, only for Quest WARP.
- Android SDK build-tools 36.0.0, platform 36 and a JDK, only for the optional companion APKs.

## Build everything

```powershell
python scripts/build_all.py
```

Deliverables go to `dist/<game>/<project>/<version>`. Dependencies, caches and logs go to `%TEMP%\BSQuestMods`, or to the folder in the `BSQM_CACHE` variable. Always build with the scripts: a manual `qpm restore` writes dependencies inside the project.

## One mod at a time

```powershell
python songcore-fast/scripts/build_fast.py --game-version 1.40.8
```

```powershell
python playlistcore-fast/scripts/build_fast.py --game-version 1.45.3 --ndk-new <path-to-ndk29>
```

```powershell
python quest-map-compressor/scripts/build.py --quest --game-version 1.40.8
```

```powershell
python quest-library-sync/scripts/build.py --quest 1.40.8
```

```powershell
python quest-warp/scripts/build.py --quest 1.40.8
```

QPM checks `ANDROID_NDK_HOME` against the profile: point it at r29 when building 1.45.3.

## Installing a local build over USB

```powershell
python scripts/install_all.py --serial <serial>
```

It checks the game version and hashes, backs up the replaced libraries and needs the companion APKs unless you pass `--skip-helpers`.

## Publishing a version

1. Raise the mod version and build it.
2. Test the package in the headset.
3. Attach the `.qmod` to a release.
4. **Then** run `python scripts/update_manifest.py` and push the resulting `updates.txt`. That step triggers the notice in headsets.

If the repository moves, change `BSQM_UPDATE_URL` and `BSQM_RELEASES_URL` in `common/update_notice.cpp`, run `python scripts/sync_common.py` and rebuild.
