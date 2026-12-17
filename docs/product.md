# Product direction

Decisions about what Canivete is and how it grows. Moved here from Henri's Notion notes on
2026-12-17. The current feature list lives in the [README](../README.md); the build plan and
technical choices in [PLAN.md](../PLAN.md); open work and ideas in
[the issues](https://github.com/henriquevlopes/canivete/issues) and on the board.

## One modular suite

**Decision:** keep Canivete as one product made of small tools, instead of splitting each tool
into its own app.

- The pitch stays simple: quick Windows tools, reached by hotkeys, built into the system.
- Each tool can be turned on or off on its own.
- A tool is only worth splitting out if it gains its own audience, needs a clearly different
  experience, or makes the suite hard to explain.

## How new ideas are handled

New proposals start as issues with the **Idea** label (they land in the board's Inbox). An idea
is not a decision. Before building one, check:

- What problem it solves, day to day.
- How it fits next to the tools that already exist.
- Effort and dependencies: does it keep the app small and free of new runtimes?

Example of how this was done for OCR (built in 0.7.0): it fits right after region screenshots,
the magnifier and the hotkeys Canivete already had; PowerToys and ShareX both have it, which is a
sign of interest but not proof it is right for Canivete; it was judged on daily use, accuracy in
the languages that matter, speed, and dependencies (Windows' own OCR, nothing extra).

## Distribution and updates

- One public repository holds the code and the signed releases (since 2026-11-11). The old
  separate builds repo is still to be removed ([#13](https://github.com/henriquevlopes/canivete/issues/13)).
- Install with one command through GitHub Pages, no own domain:
  `irm https://henriquevlopes.github.io/canivete/get.txt | iex`. A short own domain is an open
  idea ([#15](https://github.com/henriquevlopes/canivete/issues/15)).
- Updates in the Discord style: a green dot on the tray icon and one click to update and
  restart. Only releases signed by the author are installed.
- No Windows toast notifications: Canivete shows its own small windows instead.

## macOS

A macOS version (window switcher, Dock minimize) was a goal in 2026-11, then dropped: the macOS
side was retired on 2026-11-11 in favour of DockDoor. Canivete is Windows only. The research
done for it is kept in [research/](research/) and [reference-projects.md](reference-projects.md)
in case parts of it help on Windows.
