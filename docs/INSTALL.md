# Download and install

[Home](../README.md) · [Troubleshooting](TROUBLESHOOTING.md) · [Backup and rollback](BACKUP-AND-ROLLBACK.md)

> **Release candidates.** They build and are tested on PC, but these packages are not certified inside the headset. Make a backup before installing.

## Steps

1. **Prepare the game (first time only).** Enable developer mode ([BSMG guide](https://bsmg.wiki/quest-modding)), connect the Quest by cable to a PC or Android phone with Chrome or Edge, open [Mods Before Friday](https://mbf.bsquest.xyz/), press **Connect to Quest** and then **Mod the app**. Skip this if you already use mods.
2. **Download** the `.qmod` files for your game version. Do not unzip them. You do not need all five.
3. Close Beat Saber. In Mods Before Friday open **Add Mods → Upload Files** and upload **one file at a time**, in the table order.
4. Wait for the green **Successfully downloaded and installed** after each one. Missing dependencies download by themselves.
5. In **Your Mods** check they are enabled, then start the game.

## Which Beat Saber version do I have?

Mods Before Friday shows it when you connect an unmodded game. On a modded one, upload an add-on such as Quest Library Sync: if it is for another version it is not enabled and you are told which one you have. **Do not do this test with SongCore or PlaylistCore.**

## Beat Saber 1.40.8

| Order | Mod | What it does | Download |
| --- | --- | --- | --- |
| 1 | **SongCore Fast** 1.1.41 | Loads songs faster. **Replaces** SongCore | [⬇ SongCoreFast-1.1.41-BS1.40.8.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.40.8/SongCoreFast-1.1.41-BS1.40.8.qmod) |
| 2 | **PlaylistCore Fast** 1.6.3 | Loads playlists faster. **Replaces** PlaylistCore | [⬇ PlaylistCoreFast-1.6.3-BS1.40.8.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.40.8/PlaylistCoreFast-1.6.3-BS1.40.8.qmod) |
| 3 | **Quest Map Compressor** 0.9.1 | Frees storage by recompressing maps. Needs SongCore Fast | [⬇ QuestMapCompressor-0.9.1-BS-1.40.8.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.40.8/QuestMapCompressor-0.9.1-BS-1.40.8.qmod) |
| 4 | **Quest Library Sync** 0.6.0 | Updates playlists and downloads new maps | [⬇ QuestLibrarySync-0.6.0-BS-1.40.8.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.40.8/QuestLibrarySync-0.6.0-BS-1.40.8.qmod) |
| 5 | **Quest WARP** 0.2.0 | Goes through Cloudflare WARP on networks that block addresses. [Register once](../quest-warp/README.md) | [⬇ QuestWarp-0.2.0-BS-1.40.8.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.40.8/QuestWarp-0.2.0-BS-1.40.8.qmod) |

Originals for going back: [PlaylistCore 1.5.5](https://github.com/Metalit/PlaylistCore/releases/download/v1.5.5/PlaylistCore.qmod) and then [SongCore 1.1.26](https://github.com/raineaeternal/Quest-SongCore/releases/download/v1.1.26/SongCore.qmod).

## Beat Saber 1.45.3

| Order | Mod | What it does | Download |
| --- | --- | --- | --- |
| 1 | **SongCore Fast** 1.3.14 | Loads songs faster. **Replaces** SongCore | [⬇ SongCoreFast-1.3.14-BS1.45.3.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.45.3/SongCoreFast-1.3.14-BS1.45.3.qmod) |
| 2 | **PlaylistCore Fast** 1.8.3 | Loads playlists faster. **Replaces** PlaylistCore | [⬇ PlaylistCoreFast-1.8.3-BS1.45.3.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.45.3/PlaylistCoreFast-1.8.3-BS1.45.3.qmod) |
| 3 | **Quest Map Compressor** 0.9.1 | Frees storage by recompressing maps. Needs SongCore Fast | [⬇ QuestMapCompressor-0.9.1-BS-1.45.3.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.45.3/QuestMapCompressor-0.9.1-BS-1.45.3.qmod) |
| 4 | **Quest Library Sync** 0.6.0 | Updates playlists and downloads new maps | [⬇ QuestLibrarySync-0.6.0-BS-1.45.3.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.45.3/QuestLibrarySync-0.6.0-BS-1.45.3.qmod) |
| 5 | **Quest WARP** 0.2.0 | Goes through Cloudflare WARP on networks that block addresses. [Register once](../quest-warp/README.md) | [⬇ QuestWarp-0.2.0-BS-1.45.3.qmod](https://github.com/indibeningi/BSQuestMods/releases/download/bs-1.45.3/QuestWarp-0.2.0-BS-1.45.3.qmod) |

Originals for going back: [PlaylistCore 1.7.3](https://github.com/Metalit/PlaylistCore/releases/download/v1.7.3/PlaylistCore.qmod) and then [SongCore 1.3.7](https://github.com/raineaeternal/Quest-SongCore/releases/download/v1.3.7/SongCore.qmod).

## Before you install

- **Do not remove SongCore or PlaylistCore first.** Upload the Fast mod over it: it takes its place, and your songs and playlists are untouched.
- **Do not use "Reinstall only core mods"** or press "Fix issues" without checking: they can put the originals back.
- **Map Compressor:** recompressed audio loses quality. Press **Restore originals** before uninstalling it, going back to the original SongCore or updating the game.
- Back up any maps that exist only in your headset before compressing.
