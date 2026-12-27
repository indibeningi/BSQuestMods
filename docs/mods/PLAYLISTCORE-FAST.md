# PlaylistCore Fast

[Home](../../README.md) · [Install](../INSTALL.md) · [Rollback](../BACKUP-AND-ROLLBACK.md)

A fork of [PlaylistCore](https://github.com/Metalit/PlaylistCore) that **replaces** it (`playlistcore`), for 1.40.8_7379 and 1.45.3_30054. It needs a compatible SongCore and keeps the public API.

## What changes

- Only parses new or modified playlists; if just the song catalogue changes, it relinks songs without parsing everything again.
- Reuses packs, arrays and covers.
- Keeps extra fields, order and songs that are not downloaded.
- Saves only real corrections, through a temporary file and an atomic replace.

## Files

| Headset path | Contents |
| --- | --- |
| `Mods/PlaylistManager/Playlists` | Playlist files |
| `Mods/PlaylistManager/Covers` | Covers |
| `Configs/PlaylistCore.json` | `Playlist Scroll Speed` (default 2) and `order` |

Paths are relative to `/sdcard/ModData/com.beatgames.beatsaber`. Do not rename these folders.

## Menu controls

**Reload New Playlists** (incremental), **Reload All Playlists** (full), **Playlist Scroll Speed**, and **Reload Playlists** in the main menu. Reloading does not download songs.

Playlists are read up to 32 MiB; cover images up to 16 MiB and 2048 px per side.

## Licence

GPL-3.0, like the original. See [LICENSE](../../playlistcore-fast/LICENSE).
