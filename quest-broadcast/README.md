# Quest Broadcast

Streams Beat Saber **1.40.8** live from a Meta Quest, with the game sound and without a PC. To YouTube with your account, or to any RTMP(S) server with a stream key.

> **Status: early build.** The logic, video format and upload are tested on PC, and capture and streaming were tried on a Quest 2. Signing in from the headset and long sessions have **not** been verified in the game. Start with a private broadcast.
>
> **New in 0.1.0-dev.2, tested on PC only:** the reworked smooth camera, the camera getting lighter instead of turning off when frames drop, the volume settings and lowering the game while you speak. Not yet tried in a real game or with a real microphone.

Home page: <https://indibeningi.github.io/BSQuestMods/> · [Privacy policy](https://indibeningi.github.io/BSQuestMods/privacy.html)

## Install

Download `QuestBroadcast-*.qmod` from the [releases](https://github.com/indibeningi/BSQuestMods/releases) and install it with [ModsBeforeFriday](https://mbf.bsquest.xyz). It needs MetaCore, which the installer fetches. To use your microphone, patch the game once with *Microphone Access* enabled.

## Sign in (no PC)

1. Turn [live streaming](https://support.google.com/youtube/answer/2474026) on for your channel. The first time, YouTube takes up to 24 hours.
2. In the game, open **Quest Broadcast** and press **Sign in**.
3. On your phone, open [google.com/device](https://www.google.com/device) and type the code.
4. Press **Start**.

Google has not reviewed the app: while signing in it warns that the app is not verified (*Advanced* → continue), and only a limited number of accounts can use it. All of them share one daily API quota.

Signing in goes through a small [sign-in server](server/) that adds the application's credentials; it stores nothing. Until it is online, *Sign in* says it is not available yet: use your own project or a stream key.

### Use your own Google project

No shared server and your own quota:

1. In [Google Cloud](https://console.cloud.google.com/) create a project and enable **YouTube Data API v3**.
2. Set up the consent screen (*External*) and publish it *In production*; in *Testing* the session expires after 7 days.
3. Create an OAuth client of type **TVs and Limited Input devices** and download its JSON.
4. Copy it to the headset as `/sdcard/ModData/com.beatgames.beatsaber/Configs/quest-broadcast-import.json`.
5. Open *Quest Broadcast* and press **Sign in**. The mod now talks to Google directly and deletes that file.

### Stream key instead

Nothing to sign in to: connect the headset to a PC and open [Setup.cmd](Setup.cmd). It recognises the stream key and the channel you copy and saves them on the headset. Another server: `Setup.cmd -Server rtmps://server/app`. It needs [ADB](https://developer.android.com/tools/releases/platform-tools).

With a key, title, description and visibility are set in YouTube Studio, and YouTube only opens the broadcast if one is waiting under *Create → Go live*.

## Using it

In the main menu, **Quest Broadcast**: *Start*, or enable *Start by itself when the game opens*, which shows a countdown you can cancel. Broadcasts are **private** until you change the visibility, and nothing starts on its own unless you enable it.

| Page | What you set |
| --- | --- |
| Live | Start, destination, visibility, sign-in, automatic start |
| Video | Preset (480p30, 720p30, 720p60), codec, bitrate. Only hardware encoders are offered |
| Camera | What you see, a smooth first person camera, or a fixed point in the room |
| Chat | Live chat floating in the game; move it with the grip button |
| Voice | Microphone, volumes, lowering the game while you speak, and reading the chat aloud |
| Requests | `!bsr <code>` map requests; nothing downloads until you accept it |
| Title | Title and description. Variables: `{day} {date} {time} {month} {year} {session} {break}` |

While playing there are no downloads or previews: the game comes first.

### Camera

| View | What the audience sees | Cost |
| --- | --- | --- |
| What you see (default) | Your left eye, with field of view, tilt and stabiliser. About 55° vertical at most on Quest 2 | Almost none |
| Smooth camera | A first person like Camera2's on PC: its own field of view (90° vertical by default, up to 150°), with turning and movement smoothed separately, and a tilt | Draws the scene again |
| Fixed camera | A point in the room, set in metres and degrees or placed where you are | Draws the scene again |

The smooth and fixed views are also used while playing; turn off *Use this view while playing too* to stream "What you see" in levels. If frames are missing for three seconds in a row, the mod's camera draws less until the level ends (30 fps first, then a smaller picture without antialiasing) and keeps the same view.

### Volumes

On the *Voice* page. *Game*, *Your voice* and *Lower the game when I speak* only change the stream, not what you hear, and apply right away. *Chat voice* also changes what you hear.

| Setting | Out of the box |
| --- | --- |
| *Game*: music and hits, from 0 to 1.5 | 1 |
| *Your voice*: microphone gain, from 0.2 to 6 | 2.5 |
| *Lower the game when I speak*, and *How much* | On, 0.6 (the game stays at 40 %) |

The microphone starts muted unless you enable *Start with the mic open*.

Things that send data elsewhere: reading the chat aloud sends each message read to Google Translate's voice service; map requests use BeatSaver. The YouTube chat is read through YouTube's web page, which is not a documented API and can change.

## Building

```powershell
python quest-broadcast/build.py --host-tests
```

```powershell
python quest-broadcast/build.py --ndk <path to Android NDK 27>
```

The `.qmod` is written to the build cache outside the project (`BSQM_CACHE` overrides it). If `qpm restore` cannot fetch a dependency, copy a complete `extern` folder from another checkout.

## Licences

The vector icons come from the YouTube chat page and from Material Icons (Apache 2.0). A fan project, not affiliated with Beat Games, Meta, Google or YouTube.
