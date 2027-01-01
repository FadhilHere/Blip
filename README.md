<p align="center"><img src="icon/logo.png" width="112" alt="Blip logo"></p>

# Blip

A lightweight game clipper for Windows. Press a key or say **"clip that"**, and the last minute is saved.

**[Download Blip-Setup.exe](https://github.com/FadhilHere/Blip/releases/latest/download/Blip-Setup.exe)** (Windows 11, 64-bit, NVIDIA, AMD or Intel graphics)

## Get started

1. Run the installer. If Windows says **"Windows protected your PC"**, click **More info**, then **Run anyway**. Blip is not code-signed yet.
2. Play. Press **F10** or say **"clip that"** to save a clip.
3. Press **Alt+B** to see your clips.

Blip keeps running near the clock. Right-click its icon to quit. Clips are saved in `Videos\Blip`.

## Features

- **Instant replay**, from 15 seconds to 20 minutes
- **Voice trigger**, processed on your PC, with a phrase you choose
- **Trim** without losing quality
- **Copy for Discord**: fits the file limit, just paste
- **Reframe** for TikTok, Reels, Stories, Shorts, feed posts and more
- **Noise reduction** for your mic
- H.264, HEVC and AV1, up to 144 FPS
- **Updates** in one click, from Settings

## In-game logo

| Logo | Meaning |
| :---: | --- |
| <img src="icon/sign-ready.png" width="48" alt="Dim logo"> | Ready |
| <img src="icon/sign-saving.png" width="48" alt="Logo with a white triangle"> | Saving |
| <img src="icon/sign-saved.png" width="48" alt="Logo with a green check"> | Saved |
| <img src="icon/sign-failed.png" width="48" alt="Logo with an orange cross"> | Failed |

The logo never shows in clips. Exclusive fullscreen games hide it, so Blip plays a soft sound instead: one note for ready, two rising notes for saved, two low notes for failed. The sound is removed from clips.

## Playing stretched 4:3?

Open a clip and set **Shape** to **Original 4:3**. It is instant, loses no quality, and can be undone. To do this for every new clip, use **New clip shape** in Settings.

## Troubleshooting

| Problem | Try this |
| --- | --- |
| No mic, or "clip that" does nothing | In Windows Settings, open **Privacy & security > Microphone** and allow desktop apps. Then check **Voice** in Blip. |
| F10 does nothing | Another app may use it. Pick another key in Settings. |
| Clips won't play | Switch the codec to **H.264** in Settings. It applies to new clips. |
| Anything else | In Settings, click **Copy log** and paste it in an [issue](https://github.com/FadhilHere/Blip/issues). Your user name is removed, but have a look before you share it. |

To uninstall, use **Installed apps** in Windows Settings. Your clips and settings are kept.

## Privacy

Clips and voice stay on your PC. Blip only contacts GitHub to check for updates, and you can turn that off in Settings.

## Build

You need [Blood](https://github.com/anomalyco/blood) 0.0.28, LLVM and Visual Studio Build Tools. In Git Bash:

```sh
./build.sh      # build/blip.exe
./release.sh    # build/Blip-Setup.exe
```

`voice/bloodvoice.lib` is included. To rebuild it, put [TinyASR](https://github.com/dkaraush/tinyasr) in `tinyasr` and run `cargo build --release` in `voice`.

## Credits

Inspired by [Crust](https://github.com/kleo6647/Crust). Speech recognition by [TinyASR](https://github.com/dkaraush/tinyasr) and Silero VAD, see [voice/LICENSES.txt](voice/LICENSES.txt).

[MIT License](LICENSE)
