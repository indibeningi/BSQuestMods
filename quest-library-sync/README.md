# Quest Library Sync

Keeps playlists and maps up to date in the background on Beat Saber for Quest (1.40.8_7379 and 1.45.3_30054, separate packages).

- [Manual](https://github.com/indibeningi/BSQuestMods/blob/main/docs/mods/LIBRARY-SYNC.md)
- [Verification and limits](VERIFICATION.md)

It never blocks Play or reloads songs on its own. Removing the mod leaves every downloaded map and playlist working.

## Build

```powershell
python quest-library-sync/scripts/build.py
python quest-library-sync/scripts/build.py --quest 1.40.8
python quest-library-sync/scripts/build.py --quest 1.45.3
```
