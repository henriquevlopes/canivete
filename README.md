# Canivete

[![Build](https://github.com/henriquevlopes/canivete/actions/workflows/build.yml/badge.svg)](https://github.com/henriquevlopes/canivete/actions/workflows/build.yml)

A small toolbox for Windows that lives in the tray (Portuguese *canivete* = pocket knife). One light
native app, no runtimes: press a hotkey, get the job done, back to work.

## Install

Open PowerShell (no admin needed) and run:

```powershell
irm https://henriquevlopes.github.io/canivete/get.txt | iex
```

Or download `Canivete-Setup-<version>.exe` from the
[releases page](https://github.com/henriquevlopes/canivete/releases/latest).

Updates: a green dot appears on the tray icon when a new version is ready. Right-click the icon,
**Update to X and restart**. Only releases signed by the author are installed.

## What it does

- **Screenshots**: region, window, monitor or all screens. A preview appears in the corner; drag it
  straight into a chat.
- **Editor**: arrows, shapes, text, numbered steps, blur, transparent background.
- **Screen recording**: GIF and MP4, with sound and a keys-and-clicks overlay. A saved video can be converted later
  (e.g. for Discord) from Recent captures or the tray menu.
- **Extract text** (OCR): select an area, the text is copied.
- **Color picker** with a magnifier.
- **Image tools**: resize, combine side by side or stacked, remove background (offline), bulk rename.
- **Uploads** to Google Drive or Amazon S3, link copied.
- **Computer maintenance**: updates, cleanup, startup apps, installed apps, health.

## Hotkeys (changeable in Settings)

| Hotkey | Action |
|---|---|
| Ctrl+PrtSc | Region, window or monitor screenshot |
| PrtSc | All monitors |
| Win+C | Color picker |
| Win+Shift+T | Extract text |
| Ctrl+Shift+PrtSc | Record a GIF (press again to stop) |
| Shift+PrtSc | Record a video (press again to stop) |
| Ctrl+Alt+PrtSc | Pause / resume the recording |

## Build from source

Windows 10/11 x64 with **Visual Studio 2026** (*Desktop development with C++*) and **CMake 3.25+**:

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
```

The result is one file, `build\Release\Canivete.exe`. No other setup is needed: Remove background
downloads ONNX Runtime and its model on first use (checked by SHA-256). Details, tests and how to
send a change are in [CONTRIBUTING.md](CONTRIBUTING.md).

## Contributing

Bug reports, ideas and pull requests are welcome. Please open an issue first (one per change) and
read [CONTRIBUTING.md](CONTRIBUTING.md). The design and goals are in [PLAN.md](PLAN.md).

## License

[MIT](LICENSE). Contributions are accepted under the same license.

Third-party: the ONNX Runtime C header in `third_party/onnxruntime` (MIT, see its LICENSE). Remove
background downloads ONNX Runtime, DirectML and the BiRefNet model on first use; each comes under its
own license.
