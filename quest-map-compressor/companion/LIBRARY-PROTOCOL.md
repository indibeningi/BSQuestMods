# Library mutation protocol v1

Shared by Quest Map Compressor and Quest Library Sync so both never change the library at once.

- Single path: `/data/user/0/com.beatgames.beatsaber/files/LibraryMaintenance/mutation.lock`. Shared storage is not usable: `flock` on the emulated FUSE storage returns `ENOSYS`.
- Regular file, no symlinks, `O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW`, one descriptor per contender.
- `flock(fd, LOCK_EX|LOCK_NB)`: retry `EINTR`; `EWOULDBLOCK` means busy; any other error forbids changing the library.
- Release by closing the descriptor; the kernel releases it if the process dies. **Never delete, rename, truncate or replace the file.**
- The file content does not indicate ownership; no PID files or TTLs.
- The Compressor exports `int QMC_LibraryMutationProtocol()` returning `1`.
- Holding the lock does not make it safe to replace files during gameplay; each mod keeps its own scene rules.

Tests: `tests/library_lock_test.py`.
