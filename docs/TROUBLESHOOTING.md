# Troubleshooting

[Home](../README.md) · [Install](INSTALL.md) · [Backup and rollback](BACKUP-AND-ROLLBACK.md)

| Problem | What to do |
| --- | --- |
| The game does not start or closes | In Mods Before Friday, open **Your Mods**, turn off the last mod you installed and press **Sync Changes**. If it was a Fast mod, do not turn it off: upload the original over it |
| "Not designed for game version" | You uploaded the file for the other game version. Do not enable it; download the right one and upload it |
| "Could not upgrade" | Another mod needs a different version; the message says which. Nothing was changed |
| The Quest is not detected | Check developer mode and that the cable carries data; close SideQuest and reload the page |
| Songs do not appear | Check SongCore is enabled and press **Refresh Songs** |
| Only the compressed songs are missing | You need both Quest Map Compressor and SongCore Fast installed |
| A song has no sound | Streaming mode needs Internet to download it. Try another one to see if it is only that map |
| A playlist is missing songs | Check the maps exist and are loaded by SongCore; a playlist only holds references |

## Disabling a mod by hand

With the game closed and USB debugging enabled, move its library out of the mods folder. Nothing else is deleted:

```powershell
adb shell mkdir -p /sdcard/ModData/com.beatgames.beatsaber/BSQM-disabled
adb shell mv /sdcard/ModData/com.beatgames.beatsaber/Modloader/mods/libquest-library-sync.so /sdcard/ModData/com.beatgames.beatsaber/BSQM-disabled/
```

Library names: `libquest-map-compressor.so`, `libquest-library-sync.so`, `libsongcore.so`, `libplaylistcore.so`. Other mods depend on SongCore and PlaylistCore, so restore their originals instead of just removing them.

## Collecting a log

```powershell
adb logcat -d > beatsaber-log.txt
```
