# Quest WARP

Sends **every TCP connection of Beat Saber and its mods** through Cloudflare WARP, from inside the game itself. It is for networks that block the IP addresses of BeatSaver, leaderboards and other services (for example, ISPs blocking Cloudflare addresses during football matches).

No separate app, no VPN and no changes to the headset's network. The whole WARP client is written in Rust and linked into the mod's `.so`.

## Install

1. Install `QuestWarp-<version>-BS-<game>.qmod` like any other mod.
2. Start the game, open **Options → Mod Settings → Quest WARP** and press **Accept and register**. This creates an anonymous device with Cloudflare and [accepts its terms](https://www.cloudflare.com/application/terms/).
3. Press **Test connection**: it should say `warp=on`.
4. Optional: turn on the **kill switch** if nothing may ever leave through your own network.

**Install and register before match day.** Mod installers and `api.cloudflareclient.com`, which registration uses, are behind Cloudflare too. If the usual address of that API is cut off, the mod tries other Cloudflare addresses for it, but that has not been tried during a real block. Registration is only needed once. The device is saved as `/sdcard/ModData/com.beatgames.beatsaber/Mods/quest-warp/device.json`. It holds a private key: do not share it.

## What goes through WARP

| Traffic | Through WARP? |
| --- | --- |
| HTTP, HTTPS and any other TCP of the game and its mods (Unity, curl, .NET, Java) | Yes |
| UDP: multiplayer and voice | **No**: it goes direct, and the kill switch blocks it |
| Name resolution (DNS) | No, Android does it |
| Local network and the headset itself | No, on purpose |
| Other apps on the headset | No |

HTTPS is still encrypted end to end between the game and each server. Cloudflare sees which addresses you connect to, as with the 1.1.1.1 app.

## Kill switch

Turn on **Kill switch: no internet without WARP** and the game reaches the internet through WARP or not at all. It is off by default, and once on it stays on, restarts included, until you turn it off yourself.

- If WARP stops working, or there is no registered device, the game has **no internet**. The settings page says why.
- All UDP to the internet is refused, because the mod does not carry UDP: **multiplayer and voice do not work** while it is on.
- It overrides the two settings below, and turning it on cuts the connections that were already open.
- It starts before the loader runs any mod, so a mod that connects as soon as it loads is covered too.
- The local network still works. So do name lookups, which Android does outside the game, and registering the device, which is the mod's own connection.
- It covers the game's process only: not other apps, and not Meta's system services.

To turn it off, use the same toggle. If the menu cannot be opened, delete `/sdcard/ModData/com.beatgames.beatsaber/Mods/quest-warp/kill-switch`. Disabling or uninstalling the mod removes it as well.

## Settings

- **Use WARP in the game:** turning it off leaves new connections direct, without restarting.
- **If WARP fails, connect directly** (on by default): the game keeps working where nothing is blocked. Turn it off if nothing must leave through your network.

Settings are saved next to `device.json`. The log is in logcat under the tag `QuestWARP`.

## How it works

1. The network part, `libquest-warp-core.so`, is installed as a library, so the mod loader opens it before it runs any mod. It swaps the pointers through which Android's `libc` routes `connect()`, `sendto()`, `sendmsg()` and `sendmmsg()`. No code is patched, and libraries loaded later are covered too.
2. Each TCP connection to the Internet is redirected to a port on `127.0.0.1` inside the same process, which only serves the connections announced by that redirection.
3. All of them travel over a single QUIC connection to WARP (MASQUE proxy mode), each in an HTTP/3 `CONNECT`.

## Limits

- WARP uses UDP towards `162.159.198.x`. If the network blocks that too, the mod cannot help.
- It is a third-party, undocumented service: Cloudflare can change it without notice.
- A connection that fails appears to succeed and is then cut.
- Redirection and kill switch work at the `libc` level. A mod that called the kernel directly would get past them.
- When WARP stops answering, the first connection waits up to 8 seconds. With direct fallback on, the ones after it do not wait while the mod retries in the background.
- Some speed test servers now and then never answer through WARP; a second client built on another QUIC library saw the same. It did not happen with BeatSaver, BeatLeader, ScoreSaber or GitHub.
- Tested on a Quest 2 with 1.40.8: registration from the menu, the game's requests, a Wi-Fi drop and a frozen process; the kill switch with WARP working, cut off and with no device, and the game starting with it on. Not yet tested during a real ISP block, and 1.45.3 has not been tried in a headset.

## Build and test

Needs Rust with `rustup target add aarch64-linux-android`, besides what the [build guide](../docs/BUILDING.md) asks for.

```powershell
python quest-warp/scripts/build.py
```

```powershell
python quest-warp/scripts/build.py --quest 1.40.8 --diagnostic
```

The first command tests the core on the PC. `--diagnostic` also builds `qwcheck`, which checks the tunnel, the relay and the redirection on the headset without starting the game: push it to `/data/local/tmp` next to a `device.json` and pass that folder as the argument.

A fan project, not affiliated with Cloudflare, Beat Games or Meta. WARP is a Cloudflare service and trademark.
