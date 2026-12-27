# BSQuestMods

Mods for **Beat Saber running natively on Meta Quest**.

> **Status: release candidates.** They build and are tested on PC, but none is certified for production use in the headset. Make a [backup](docs/BACKUP-AND-ROLLBACK.md) before installing.

## Download

- **[Beat Saber 1.40.8](https://github.com/indibeningi/BSQuestMods/releases/tag/bs-1.40.8)**
- **[Beat Saber 1.45.3](https://github.com/indibeningi/BSQuestMods/releases/tag/bs-1.45.3)**

Step by step, with direct links: **[install guide](docs/INSTALL.md)**.

## The mods

| Mod | What it does | Manual |
| --- | --- | --- |
| **SongCore Fast** | Replaces SongCore: keeps a map index so songs are not all read again on every launch | [Manual](docs/mods/SONGCORE-FAST.md) |
| **PlaylistCore Fast** | Replaces PlaylistCore: does not process unchanged playlists again | [Manual](docs/mods/PLAYLISTCORE-FAST.md) |
| **Quest Map Compressor** | Frees storage: recompresses audio to Opus, compresses notes and lights, shrinks large covers, and has a streaming mode that downloads songs from BeatSaver when played. Originals can be restored | [Manual](docs/mods/MAP-COMPRESSOR.md) |
| **Quest Library Sync** | Syncs playlists, downloads missing maps and updates published versions | [Manual](docs/mods/LIBRARY-SYNC.md) |
| **Quest WARP** | Sends the game's connections through Cloudflare WARP, from inside the game, for networks that block addresses, with an optional kill switch. TCP only: multiplayer goes direct, or is blocked by the kill switch | [Manual](quest-warp/README.md) |
| **Quest Broadcast** (early build, 1.40.8 only) | Streams the game live to YouTube or any RTMP(S) server from the headset, with chat and map requests | [Manual](quest-broadcast/README.md) |

Each package works **only on its exact game version**. The Fast mods use the `songcore` and `playlistcore` identifiers: they **replace** the originals, they are not installed next to them.

## Temporary JDFixer fix (unofficial)

For 1.40.8 only: an [unofficial temporary build of JDFixer](https://github.com/indibeningi/BSQuestMods/releases/tag/jdfixer-3.4.0-tempfix.pr11) with a crash fix that is [waiting for review](https://github.com/Metalit/QuestJDFixer/pull/11) by its author. Go back to the [official JDFixer](https://github.com/Metalit/QuestJDFixer/releases) once it includes the fix.

## Update notice

On reaching the main menu, the mods read the public [`updates.txt`](updates.txt) once. If a newer version of an installed mod exists, a single dialog lists them all:

- **OK** (or tapping outside): not shown again until the next day.
- **Don't show again for this update:** not shown until a later version exists.

Nothing is downloaded or installed. The request reaches GitHub, which sees your IP address; no identifiers or mod list are sent. To turn it off, create an empty file named `disable-update-check` in `/sdcard/ModData/com.beatgames.beatsaber/Mods/BSQuestMods/`.

## Versions

<!-- MOD-INVENTORY:START -->
| Mod | Source 1.40.8 | Source 1.45.3 | Local packages 1.40.8 / 1.45.3 |
| --- | --- | --- | --- |
| Quest Map Compressor | 0.9.1 | 0.9.1 | 0.9.1 / 0.9.1 |
| SongCore Fast | 1.1.41 | 1.3.14 | 1.1.41 / 1.3.14 |
| PlaylistCore Fast | 1.6.3 | 1.8.3 | 1.6.3 / 1.8.3 |
| Quest Library Sync | 0.6.0 | 0.6.0 | 0.6.0 / 0.6.0 |
| Quest WARP | 0.2.0 | 0.2.0 | 0.2.0 / 0.2.0 |
<!-- MOD-INVENTORY:END -->

Numbers come from the project files and do not certify headset testing.

## Building

```powershell
python scripts/build_all.py
```

See the [build guide](docs/BUILDING.md).

## Layout

| Folder | Contents |
| --- | --- |
| `quest-map-compressor`, `songcore-fast`, `playlistcore-fast`, `quest-library-sync`, `quest-warp`, `quest-broadcast` | One project per mod |
| `common` | Shared code; `python scripts/sync_common.py` copies it into each project |
| `scripts` | Build, USB install, inventory and update manifest |
| `tests`, `docs` | Shared tests and documentation |

## Licences and credits

- **SongCore Fast** derives from [SongCore](https://github.com/raineaeternal/Quest-SongCore) by Raine and RedBrumbler (MIT).
- **PlaylistCore Fast** derives from [PlaylistCore](https://github.com/Metalit/PlaylistCore) by Metalit and darknight1050 (GPL-3.0).
- Quest Map Compressor, Quest Library Sync, Quest WARP and Quest Broadcast are by indibeningi and do **not declare a licence** yet.
- The starting commit of each fork is recorded in its `UPSTREAM.json`.
- Libraries included in each package keep their own notices.

A fan project, not affiliated with Beat Games or Meta.
