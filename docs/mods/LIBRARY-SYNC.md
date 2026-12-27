# Quest Library Sync

[Home](../../README.md) · [Install](../INSTALL.md) · [Verification and limits](../../quest-library-sync/VERIFICATION.md)

Keeps playlists and maps up to date in the background, for 1.40.8_7379 and 1.45.3_30054. **It never blocks Play or reloads the library on its own**: new maps appear after reloading songs or restarting.

## Settings (Library Sync panel)

- **Sync automatically** (on): every N hours (12 by default; 0 = at every launch).
- **Playlists and their new maps:** refreshes title, cover, order and maps from the playlist's sync URL.
- **Update installed maps:** looks for newer published versions and exact duplicates. Removed (404/410) and WIP maps are kept.
- **Notify in the menu when done:** a panel with **Reload songs** and **Later**, only in the main menu.
- **Sync now**, **Check** (changes nothing) and **Cancel**.

## How it changes the library

Each map is downloaded to memory, verified (CRC, paths and BeatSaver hash), extracted outside `CustomLevels` and then published by moving its files, `Info.dat` last. A new version goes to its own folder; the old one is deleted at the next launch, and only if the new one is complete. Scores are not migrated between hashes.

The work pauses during a song, while SongCore loads and when the game is not in front. A closed game downloads nothing: the task continues at the next launch.

## Space

Old versions waiting for the next launch are capped at 256 MiB, and 128 MiB of free space is never used. A map that does not fit is skipped and reported ("No space: N"). ZIP limits: 512 MiB per file, 1 GiB expanded, 4096 entries.

## Interruptions

An interrupted change is finished or discarded at the next launch. After three crashes on the same map or playlist it is skipped. Without a connection it retries later (30 s to 10 min). A playlist you edited in the meantime keeps your edit.

## Uninstalling

Everything installed is a normal map or playlist and keeps working. State lives in `Mods/QuestLibrarySync/`, including `playlist-backups/` with the previous version of each changed playlist.

The optional helper app that keeps the CPU awake for **Sync now** with the headset asleep is not included in the releases; its source is in `quest-library-sync/companion`.
