# Backup and rollback

[Home](../README.md) · [Install](INSTALL.md) · [Troubleshooting](TROUBLESHOOTING.md)

## What to keep

- The original SongCore and PlaylistCore packages for your game version.
- The `ModData/com.beatgames.beatsaber` folder: libraries, playlists, settings and mod state.
- Your game data (`PlayerData.dat`, `settings.cfg`, `AvatarData.dat`).
- Any maps or songs that exist only in your headset, before compressing them.

## Backup over USB

```powershell
adb shell am force-stop com.beatgames.beatsaber
adb pull /sdcard/ModData/com.beatgames.beatsaber ./backup/ModData
adb pull /sdcard/Android/data/com.beatgames.beatsaber/files ./backup/game
```

Check that both folders contain files of a reasonable size. If the second command fails for permissions, use your mod manager's file tools. Do not uninstall the game or reset the headset to fix a failed copy.

## Removing Quest Map Compressor

1. With Internet, open **Map Compressor**, press **Restore originals…** and **Confirm**. It tells you beforehand how much space is needed.
2. Wait for the green message **it is safe to uninstall**. You can stop and continue another day.
3. Close the game and remove the mod in **Your Mods**.

If a map is no longer on BeatSaver, its compressed song is kept at the current quality. **If it was streamed, that song is lost.**

Already removed it and some maps do not load? Their files are still in the headset. Install SongCore Fast and the Compressor again and press **Restore originals**, or recover them from a PC with the game closed (Python 3.14 and `adb`):

```powershell
python quest-map-compressor/scripts/rescue_maps.py --adb
```

That only looks. Add `--apply` to do it.

## Going back to the original SongCore and PlaylistCore

If you use the Compressor, restore your maps first. Then upload the originals with **Add Mods → Upload Files**, PlaylistCore first and SongCore second, **without removing the Fast mods first**:

| Beat Saber | PlaylistCore | SongCore |
| --- | --- | --- |
| 1.40.8 | [1.5.5](https://github.com/Metalit/PlaylistCore/releases/download/v1.5.5/PlaylistCore.qmod) | [1.1.26](https://github.com/raineaeternal/Quest-SongCore/releases/download/v1.1.26/SongCore.qmod) |
| 1.45.3 | [1.7.3](https://github.com/Metalit/PlaylistCore/releases/download/v1.7.3/PlaylistCore.qmod) | [1.3.7](https://github.com/raineaeternal/Quest-SongCore/releases/download/v1.3.7/SongCore.qmod) |

Songs, playlists, scores and favourites are not touched. **Reinstall only core mods** removes every other mod: do not use it for this.

## Removing Quest Library Sync

Remove it in **Your Mods**. The maps and playlists it downloaded are normal ones and keep working.
