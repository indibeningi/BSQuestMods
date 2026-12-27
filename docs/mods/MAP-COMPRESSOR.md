# Quest Map Compressor

[Home](../../README.md) · [Install](../INSTALL.md) · [Removing it](../BACKUP-AND-ROLLBACK.md)

For Beat Saber **1.40.8_7379** and **1.45.3_30054**. Requires SongCore Fast.

> **Before uninstalling the mod, updating the game or going back to the original SongCore, press "Restore originals"** and wait until it says it is safe to uninstall. Until then, converted maps only work with the mod.

## What it does

Makes maps smaller. There are two modes:

| | Local compression | Streaming |
| --- | --- | --- |
| Notes and lights | Zstandard, lossless | Zstandard, lossless |
| Covers over 64 KB | JPG, 512 px at most | JPG, 512 px at most |
| Songs | Re-encoded to Opus (**loses audio quality**) | Deleted and downloaded from BeatSaver when played |
| Without Internet | Everything plays | Only previews |

The map hash does not change. WIP maps are not touched. In streaming mode a song is only deleted if BeatSaver offers **exactly the same version** at that moment. The preview stays on the headset. The downloaded song is checked against its hash and kept in memory only (128 MB, most recently used).

## Using it

| Button | What it does |
| --- | --- |
| **Free up space** | Says how many maps would change, how much would be downloaded and freed. Nothing starts until **Confirm** |
| **Stop** | Needs two presses. What is done stays and does not resume on its own |
| **Apply to new maps** | Also converts maps you add later |
| **Restore originals…** | Says how many maps would return, the download size and the free space needed |
| **Discard pending** | Shown when something is waiting to resume; drops it |
| **Settings… → Analyze** | Only calculates |

While playing it works at a reduced rate (turn off **Compress while playing** if you notice stutters) and it pauses during loading. Restoring only advances in menus.

A compressed copy is never re-encoded: to change bitrate or codec, the original is downloaded and encoded from there. If it is not available, the song stays as it is.

## If something is interrupted

| What happens | Result |
| --- | --- |
| The game closes or the headset turns off | Every file is whole, old or new. Work continues when you return to the menu |
| No Internet | After three failures it stops trying and retries later |
| Not enough space | Does what fits and retries. A song is never deleted before the new one is complete |
| A map crashes the game | After three crashes on the same map it is left as it is |
| A map is damaged | It is logged and does not stop the others |

## Restoring

| Situation on BeatSaver | Result |
| --- | --- |
| Same map version available | The exact original |
| Only a newer version, same song | The exact original, verified by SHA-256 |
| No longer there, song compressed locally | Converted to Vorbis so it works without the mod, at compressed quality |
| No longer there, map was streamed | **The song is lost** and you are told. Notes and lights come back |

## Working while asleep and charging

Optional. It needs the **Map Compressor Helper** app (source in `quest-map-compressor/companion`, not included in the releases). The work pauses on severe thermal state or at 45 °C battery temperature.

## Files

In `/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressor/`: `config.json`, `last-conversion-report.json`, `last-restore-report.json` (`safe_to_uninstall`, `needs_mod`), `streaming-state.json`, `pending-compression.json`. Do not delete `.qmc-originals.json` inside map folders: it is what allows recovering the original.

## Known limits

Restoring from the menu and long sessions have not been tested in the headset. No version has been tested on 1.45.3. Keep your own copy of private maps or maps that are not on BeatSaver.
