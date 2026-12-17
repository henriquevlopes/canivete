# Reference projects

Open-source projects worth studying when building or changing a Canivete tool. The point is to
learn from their behaviour, flows and architecture, not to copy code. Stars and licenses as seen
on 2026-11-10 (they change). Moved here from Henri's Notion notes on 2026-12-17.

**Licenses:** Canivete is MIT. PowerToys, WinUtil, Rectangle and BiRefNet's code are MIT; ShareX,
AltTab and Mole are GPL-3.0; OBS Studio is GPL-2.0. Only copy code whose license fits MIT, keep
its copyright notice, and list it in a NOTICES file. Check the license of dependencies, models and
binaries separately (see [CONTRIBUTING.md](../CONTRIBUTING.md)).

## Study order

1. **PowerToys** — closest to the modular-suite idea, per-tool settings, Windows tools that
   overlap with Canivete's.
2. **ShareX** — the widest catalogue of capture, edit, OCR, recording and upload flows. Study the
   flows; mind the GPL before looking at code.
3. **OBS Studio** — recording engineering. Far bigger than Canivete needs; use it for specific
   details of the pipeline and error handling.
4. **BiRefNet** — the background-removal model Canivete already uses.
5. **WinUtil** — how to group and explain maintenance actions. Not a small resident tool.

## Windows projects

| Project | Stars / license | What to study |
|---|---|---|
| [microsoft/PowerToys](https://github.com/microsoft/PowerToys) | ~141k / MIT | Module layout, turning tools on and off, settings, discovery, Windows integration. Color Picker, PowerRename, Image Resizer, Text Extractor. Its full architecture is much heavier than Canivete wants. |
| [ShareX/ShareX](https://github.com/ShareX/ShareX) | ~40.9k / GPL-3.0 | What happens after a capture, hotkeys, region selection, annotation tools, recording presets, automatic tasks, upload destinations. |
| [obsproject/obs-studio](https://github.com/obsproject/obs-studio) | ~79.2k / GPL-2.0 | Capture, video and audio encoding, GPU use, reliable recordings. Canivete already uses some of its ideas (e.g. the silent render stream for loopback audio). |
| [ZhengPeng7/BiRefNet](https://github.com/ZhengPeng7/BiRefNet) | ~4.4k / MIT (code) | High-resolution segmentation. Before shipping, confirm the license of the downloaded weights, the exact version and the runtime separately: the repo license does not cover them. |
| [ChrisTitusTech/winutil](https://github.com/ChrisTitusTech/winutil) | ~65.8k / MIT | Grouping by task, presets, explaining what each action changes. It needs admin rights for system tasks; in Canivete keep actions explicit, narrow and easy to review. |

## Feature map

| Canivete area | Main reference | How it helps |
|---|---|---|
| Modular suite, per-tool settings | PowerToys | Organising and discovering tools |
| Screenshot, editor, blur/pixelate, upload | ShareX | Compare after-capture flows and configurable tasks |
| MP4/GIF recording and sound | ShareX (UX); OBS (engineering) | |
| Color picker | PowerToys; ShareX | Picking, formats, copy to clipboard |
| Region OCR | PowerToys Text Extractor; ShareX OCR | Selection, languages, offline use, clipboard output |
| Resize and rename | PowerToys Image Resizer and PowerRename | Presets, context menu, preview, conflicts |
| Background removal | BiRefNet | Model already built in; review weights and dependencies for distribution |
| PC maintenance | WinUtil | Grouping and explaining actions |

## macOS references (archived)

Kept from when a macOS version was planned (dropped 2026-11-11). Only useful as ideas.

- [lwouis/alt-tab-macos](https://github.com/lwouis/alt-tab-macos) (~16.5k, GPL-3.0): Windows-style
  window switcher; window ordering, previews, Spaces, Accessibility permissions.
- [rxhanson/Rectangle](https://github.com/rxhanson/Rectangle) (~30.3k, MIT): move and resize
  windows with hotkeys and snap areas.
- Maintenance apps, the closest to WinUtil on macOS:
  [tw93/Mole](https://github.com/tw93/Mole) (~74.5k, GPL-3.0; the repo is the `mo` CLI, the GUI
  app is a separate closed download) with dry-run previews, protected paths and moving to Trash;
  [iliyami/MacSai](https://github.com/iliyami/MacSai) (~2.1k, BSD-3-Clause), a native SwiftUI app
  with cleanup, login items, uninstaller, disk analysis and menu-bar monitoring;
  [DodoApps/dodotidy](https://github.com/DodoApps/dodotidy) (~173, MIT), notable for its safety
  and recovery flows (Trash, dry-run, protected paths, history).
