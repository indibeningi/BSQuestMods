# SongCore Fast

[Home](../../README.md) · [Install](../INSTALL.md) · [Rollback](../BACKUP-AND-ROLLBACK.md)

A fork of [SongCore](https://github.com/raineaeternal/Quest-SongCore) that **replaces** it (`songcore`), for 1.40.8_7379 and 1.45.3_30054. It keeps the API of each generation.

## What changes

- Stores persistent indexes of directories and metadata.
- With a cache, the launch catalogue does not open audio or notes of unchanged maps.
- Computes real hashes for new or changed maps, and verifies identity again before playing.
- Resolves a missing duration when selected, so a map may first show `0:00`.
- Batches reloads and publishes the catalogue on the main thread.

The first launch without a cache can take longer. No fixed speed-up or FPS gain is promised.

## Settings

`/sdcard/ModData/com.beatgames.beatsaber/Configs/SongCore.json`

| Key | Default | Effect |
| --- | --- | --- |
| `customSongNoteColors` | `true` | Custom note colours |
| `customSongObstacleColors` | `true` | Custom obstacle colours |
| `customSongEnvironmentColors` | `true` | Custom environment colours |
| `disableOneSaberOverride` | `false` | Disables the map's saber count override |
| `dontShowSongloaderWarningAgain` | `false` | Hides the song loader warning |
| `RootCustomLevelPaths` | list of paths | Song folders to scan |
| `RootCustomWIPLevelPaths` | list of paths | WIP folders to scan |

The cache is `CachedSongData.json` and `FastCache/` under `Mods/SongCore`. `CustomLevels` is your content, not cache.

## Going back

Upload the original SongCore for your game version over it. No songs, playlists or scores need deleting. See [rollback](../BACKUP-AND-ROLLBACK.md).
