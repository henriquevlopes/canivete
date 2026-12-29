# Contributing to Canivete

Thanks for wanting to help. Canivete is a small personal tool that others are welcome to use and
improve. This page says how to build it, test it, and send a change.

## The idea, in one paragraph

One light, native Windows 11 tray app: a single `Canivete.exe`, no runtimes, Windows built-ins
only (GDI/Direct2D, WIC, Windows.Graphics.Capture, Media Foundation, WASAPI). It must stay small
(under a few MB), start fast and use almost no memory while idle. Every window follows the
Windows 11 (Fluent) look, in light and dark theme. [PLAN.md](PLAN.md) has the design and the goals.
**Please ask in an issue before adding a dependency, a DLL or a new runtime.**

## Before you start

- **One issue per change.** Pick an open issue or open one first (use the templates), so we can agree
  on the change before you spend time on it. Issues labelled `good first issue` are a good start.
- Issues and pull requests are in **English**.
- Labels: priority `Low` / `Medium` / `High`, type `Bug` / `Enhancement` / `Idea`, and one area:
  `Screenshot`, `Editor`, `GIF/Video`, `OCR`, `Image`, `Uploads`, `Maintenance`, `General`.
- Work in progress is tracked on the
  [project board](https://github.com/users/henriquevlopes/projects/2)
  (Inbox, To do, In progress, Ready for release, Done). A merged pull request puts its issue in
  Ready for release; it moves to Done when a release that contains it ships.

## Build

You need Windows 10/11 x64 and:

- **Visual Studio 2026** with the *Desktop development with C++* workload (MSVC v145 and a Windows
  11 SDK).
- **CMake 3.25+** (the one that comes with Visual Studio is fine, or `winget install Kitware.CMake`).

From a Developer PowerShell (or any shell where `cmake` is on the PATH), in the repo folder:

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
```

The app is `build\Release\Canivete.exe`. You can also open the solution in `build\` (`Canivete.slnx`) in Visual Studio.

Nothing else is needed to build. In particular, **ONNX Runtime needs no setup**: only its C header is
in the repo (`third_party/onnxruntime/include`). The DLL, DirectML and the BiRefNet model are
downloaded by the app itself the first time someone uses *Remove background*, checked against
fixed SHA-256 hashes, and kept in `%APPDATA%\Canivete\ai` (see `src/rmbg.cpp`).

To build and install your build over the normal per-user install
(`%LOCALAPPDATA%\Programs\Canivete`) and start it:

```powershell
powershell -ExecutionPolicy Bypass -File tools\deploy.ps1
```

This stops a running Canivete first. Settings live in `%APPDATA%\Canivete\settings.ini`, the log in
`%APPDATA%\Canivete\logs\canivete.log`.

## Test

Canivete's UI tests drive real windows, so they **always run on a hidden desktop** through
`tools\hidden_test.ps1`. That way no test window pops up on your screen while you work, and your
own running Canivete is never touched:

```powershell
powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_editor.ps1"
```

Copies started there run in **test mode** (`CANIVETE_TEST` = `%TEMP%\CaniveteTest`): their own
settings and log (`%TEMP%\CaniveteTest\logs\canivete.log`), no tray icon, no hotkeys, no Explorer
entries. Tests print `ok` / `FAIL` (or `PASS` / `FAIL`) lines and exit with the number of failures.
Test files go to `test_out\` (ignored by git). Never start a test script directly.

| Script | What it checks | Needs |
|---|---|---|
| `test_editor.ps1` | Editor crop, blur, frames | |
| `test_square_select.ps1` | Shift for a square selection | |
| `test_multimon_dpi.ps1` | Selection across monitors with different scaling | |
| `test_window_capture.ps1` | Window capture | |
| `test_gif_setup.ps1` | GIF area setup bar | |
| `test_record.ps1` | GIF/video pause, trim, keys overlay | ffmpeg/ffprobe on PATH, Python with numpy and Pillow |
| `test_convert.ps1` | Converting a saved video, original untouched | ffmpeg/ffprobe on PATH |
| `test_upload.ps1` | Google Drive and S3 uploads, against `upload_mock.py` | Python |
| `test_maint_progress.ps1` | Maintenance window with simulated jobs | |
| `test_clean_walk.ps1` | Cleanup never follows links out of a folder | |
| `shot_ui.ps1` | Grabs every window as PNG, to look at the design | |

Run the tests for the area you changed. If you change a window, run `shot_ui.ps1` in both themes and
put the before/after pictures in the pull request:

```powershell
powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\shot_ui.ps1 -Theme dark -Out test_out\ui\after"
```

Test hooks you may meet in the code: `CANIVETE_TEST` (test mode), `CANIVETE_MAINT_FAKE`,
`CANIVETE_GIF_FAKE`, `CANIVETE_GRAB_FAKE`, `CANIVETE_AUDIO_FAKE`, `CANIVETE_RMBG_FAKE`,
`CANIVETE_UPLOAD_MOCK`. They only work in test copies.

## Code style

- C++20, plain Win32, `/W4`. No new warnings.
- Keep it light: load DLLs that only some features need on first use (see the `/DELAYLOAD` list in
  `CMakeLists.txt`), create windows when used and free them afterwards.
- Comments say *why*, in plain English. Each file starts with a short comment on what it does.
- UI text is short and plain.

## Commits and pull requests

- Commit messages: `Area: what changed`, for example `GIF save: GIFs made about 10x faster`.
  Version bumps are `x.y.z: short summary` (maintainer only).
- One change per pull request, linked to its issue (`Closes #12`). Fill in the template.
- The **Build** check (GitHub Actions) must pass. It only builds; say in the pull request which tests
  you ran.

## Maintainer-only scripts

These need things only the maintainer has, so you do not need them:

| Script | Why |
|---|---|
| `tools/release.ps1` | Publishes a GitHub release that installed copies update to |
| `tools/sign_update.ps1`, `tools/make_update_key.ps1` | Sign updates with the offline private key (never in the repo) |
| `tools/test_update_sig.ps1` | Needs that private key |
| `tools/make_setup.ps1` | Builds the Inno Setup installer (works for you too if you install Inno Setup 6, but you do not need it) |

Other helpers: `tools/make_icons.py` redraws the icons, `tools/ai/fixdeform.py` was used once to make
the background-removal model run fast on DirectML.

## AI assistants

The `.claude/` folder holds notes for AI coding assistants (how to run tests, how the board is kept).
You can ignore it, or use it if you work with one.

## Code of conduct

Be kind and constructive. See [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## License

Canivete is under the [MIT license](LICENSE). By sending a pull request you agree that your
contribution is licensed the same way.
