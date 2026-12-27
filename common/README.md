# Shared sources

Edit the files here, then run:

```powershell
python scripts/sync_common.py
python scripts/sync_common.py --check
```

Each mod carries versioned copies in `vendor/bsquest-common` or `scripts/common`, with hashes in `sources.json`, so it can be built on its own. Do not edit the copies.

`And64InlineHook.cpp` is the compatibility hook for the 1.40.8 profiles; its MIT licence is in the file and packaged with the mods.
