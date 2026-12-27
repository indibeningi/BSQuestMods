# Quest Map Compressor

Shrinks Beat Saber maps on Quest: re-encodes songs or streams them from BeatSaver, and compresses notes, lights and covers.

- [Manual](../docs/mods/MAP-COMPRESSOR.md)
- [Backup, removal and rescue](../docs/BACKUP-AND-ROLLBACK.md)

> **Before uninstalling, updating the game or changing SongCore, press "Restore originals".** If it is too late, [`scripts/rescue_maps.py`](scripts/rescue_maps.py) recovers the maps from a PC without the mod.

## How files are replaced

Every change writes `<file>.qmc-tmp` in the same folder, syncs it, checks it, verifies the original has not changed and renames over it. An interruption leaves the old file or the new one.

## Build and test

```powershell
python scripts/build.py
python scripts/build.py --quest --game-version 1.45.3
python scripts/build.py --quest --game-version 1.40.8
```

The first command builds the PC tool and runs the native test suites.

## Dependencies

libogg, libvorbis, libopus, libopusenc, libopusfile, nlohmann/json and miniz. Their licences are in `THIRD_PARTY_NOTICES.txt` inside the qmod.
