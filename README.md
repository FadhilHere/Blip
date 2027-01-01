<p align="center"><img src="icon/logo.png" width="112" alt="Blip logo"></p>

<h1 align="center">Blip</h1>

<p align="center">
A very light instant-replay clipper for Windows 11.<br>
Press a key or say <b>"clip that"</b>, and the last minute is saved.<br>
Or record the whole match, then turn the best moments into a video.
</p>

<p align="center">
<a href="https://github.com/FadhilHere/Blip/releases/latest/download/Blip-Setup.exe"><img src="icon/download.svg" alt="Download Blip for Windows" height="64"></a><br>
Windows 11, 64-bit. NVIDIA, AMD or Intel graphics. 39 MB.
</p>

<p align="center">Free and open source. No account, no ads, no watermark.</p>

## Get started

1. Run the installer. If Windows says **"Windows protected your PC"**, click **More info**, then **Run anyway**.
2. Play. Press **F10** or say **"clip that"** to save a clip. Press **F9** to record everything, and **F9** again to stop.
3. Watch it. **Left-click the Blip icon** near the clock for a small panel with your latest clips, or press **Alt+B** for the full window.

Blip keeps running near the clock. Right-click its icon to quit. You can change every key under **Hotkeys**.

Your clips and recordings are in `Videos\Blip`, with one folder per game. Everything you edit goes to `Videos\Blip\Edited`, and the originals stay as they are. You can choose another place in Settings.

**Older versions** are on the [releases page](https://github.com/FadhilHere/Blip/releases). To go back, run the older installer over the current one.

## What you can do

- **Save what just happened**, from the last 15 seconds to the last 20 minutes
- **Record whole matches** with one key, and still save clips while it runs
- **Make a video** from several clips, with slow motion, zoom and your own music
- **Clip with your voice.** It works offline, with a phrase you choose
- **Fix the sound later.** Game, voice chat and mic each have their own volume
- **Watch in full screen**, and **trim** without losing quality
- **Copy for Discord.** The clip fits the file limit, just paste
- **Reframe** for TikTok, Reels, Stories, Shorts, feed posts and more
- **Undo stretched 4:3** in one click
- **Reduce noise** from your mic
- Record in H.264, HEVC or AV1, up to 144 FPS
- **Update** in one click, from Settings

### How light is it?

On our test PC, with an NVIDIA card:

- About 4% of one CPU core while recording at 60 FPS
- About 220 to 280 MB of memory with a 2 minute replay
- Less than a second to save a clip
- No FPS difference we could notice in VALORANT

Your PC may give other numbers. Blip does not inject anything into your games.

## Record the whole match

Press **F9** to start and **F9** to stop. A red dot on the logo shows that Blip is recording.

- It stops by itself when you close the game.
- **F10** and "clip that" keep working, so you get your highlights and the full match.
- If your PC crashes or loses power, the recording is still there when Blip starts again.

## Turn clips into a video

1. In **Clips**, click **Select**, pick your best ones and click **Make a video**.
2. Drag clips to change the order. Drag their ends to trim.
3. Add **slow motion**, **zoom** or **music** where you want it.
4. Click **Save video** and choose Wide, TikTok or Square. It can also fit the Discord limit.

Only joining clips? That takes seconds and loses no quality.

**Cleaning up?** Click **Select**, pick what you no longer need and click **Delete**. It all goes to the Recycle Bin.

**Long recording?** Press **F10** or say "clip that" when something good happens. Blip marks the moment, so later you can jump to it or make a video from all your moments in one click.

## Game, chat and mic, each with its own volume

Friend too loud? Mic too quiet? Open the clip and move the **Game**, **Chat** and **Mic** sliders. No need to record again, and the video quality stays the same.

- **Chat** works with the Discord desktop app, TeamSpeak, Mumble and Vesktop.
- You can turn this off in Settings. New clips then have one mixed sound.
- **Only want the game?** In **Settings > Audio**, choose **Everything**, **Game + chat** or **Game only**.
- **More than one mic or headset?** Pick the one Blip records in the same place.

## In-game logo

| Logo | Meaning |
| :---: | --- |
| <img src="icon/sign-ready.png" width="48" alt="Dim logo"> | Ready |
| <img src="icon/sign-recording.png" width="48" alt="Logo with a red dot"> | Recording |
| <img src="icon/sign-saving.png" width="48" alt="Logo with a white triangle"> | Saving |
| <img src="icon/sign-saved.png" width="48" alt="Logo with a green check"> | Saved |
| <img src="icon/sign-failed.png" width="48" alt="Logo with an orange cross"> | Failed |

The logo never shows in clips.

Exclusive fullscreen games hide the logo, so Blip plays a soft sound instead: one note for ready, two rising notes for saved, two low notes for failed. The sound is removed from clips. Set its volume in Settings.

## Playing stretched 4:3?

Open a clip and set **Shape** to **Original 4:3**. It is instant, loses no quality, and can be undone. To do this for every new clip, use **New clip shape** in Settings.

## How Blip compares

Blip keeps it light: it saves the moment that just happened, or the whole match.

| | Blip | NVIDIA App | OBS Studio | Medal | Outplayed |
| --- | --- | --- | --- | --- | --- |
| **Price** | **Free** | Free | Free | Free with ads, or paid | Free with ads, or paid |
| **Account** | **Not needed** | Only for rewards | Not needed | Needed | Needed |
| **Open source** | **Yes** | No | Yes | No | No |
| **Graphics card** | **NVIDIA, AMD, Intel** | NVIDIA only | Any with DirectX 10.1 | NVIDIA, AMD, Intel | NVIDIA, AMD, Intel |
| **Record the whole match** | **Yes** | Yes | Yes | Yes | Yes |
| **Clip with your voice** | **Your own phrase, offline** | – | – | Needs Windows in English (US) | – |
| **Game, chat and mic volume after recording** | **Yes** | Mic only | You set it up yourself | Yes | – |

<sub>Checked January 2027. "–" means we found nothing about it on their official pages. Apps change, so look there too: [NVIDIA App](https://www.nvidia.com/en-us/software/nvidia-app/), [OBS Studio](https://obsproject.com/), [Medal](https://medal.tv/features), [Outplayed](https://outplayed.tv/premium).</sub>

## Troubleshooting

| Problem | Try this |
| --- | --- |
| No mic, or "clip that" does nothing | In Windows Settings, open **Privacy & security > Microphone** and allow desktop apps. Then check **Voice** in Blip. More than one mic? Pick yours in **Settings > Audio**. |
| F9 or F10 does nothing | Another app may use it. Pick another key under **Hotkeys**. |
| A recording is in two files | The game changed its resolution while recording. Both files are complete. |
| No **Moments** in a recording | They are marked from version 0.5 on, when you press F10 or say "clip that" while recording. |
| Clips won't play | Switch the codec to **H.264** in Settings. It applies to new clips. |
| No **Chat** slider | Use the Discord desktop app. Discord in a browser, a game's own voice chat, and chat through VoiceMeeter or Sonar are in the **Game** sound. |
| Anything else | In Settings, click **Copy log** and paste it in an [issue](https://github.com/FadhilHere/Blip/issues). Your user name is removed, but have a look before you share it. |

To uninstall, use **Installed apps** in Windows Settings. Your clips and settings are kept.

## Privacy

Clips and voice stay on your PC. Blip only contacts GitHub to check for updates, and you can turn that off in Settings.

## Credits

Made by [FadhilHere](https://github.com/FadhilHere). Speech recognition by [TinyASR](https://github.com/dkaraush/tinyasr) and Silero VAD, see [voice/LICENSES.txt](voice/LICENSES.txt).

[MIT License](LICENSE)

<details>
<summary>For programmers: build Blip yourself</summary>

You need [Blood](https://github.com/anomalyco/blood) 0.0.28, LLVM and Visual Studio Build Tools. In Git Bash:

```sh
./build.sh      # build/blip.exe
./release.sh    # build/Blip-Setup.exe
```

`voice/bloodvoice.lib` is included. To rebuild it, put [TinyASR](https://github.com/dkaraush/tinyasr) (commit c2e03f2) in `tinyasr`, apply `voice/tinyasr.patch` there and run `cargo build --release` in `voice`.

</details>
