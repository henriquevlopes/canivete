---
name: github-board-status
description: Henri follows work on GitHub board 2; Status flow Inbox > Todo > In progress > Ready for release > Done, Done only once released
metadata:
  type: feedback
---

Henri wants each task's issue moved on the board (github.com/users/henriquevlopes/projects/2) as work goes.
Status flow (since 2026-12-17): Inbox, Todo, **In progress** when starting, **Ready for release** when its PR
is merged into main, **Done** only when a release containing it ships. `tools/release.ps1` moves every
Ready for release item to Done at the end of a release.

**Why:** "Done" right after the merge confused him: he looked at his installed copy and saw nothing new. He
chose the extra column (2026-12-17) so the board shows what's merged but not yet out.

**How to apply:** `gh project item-edit --project-id PVT_kwHOAGtyG84BwNaJ --id <item> --field-id
PVTSSF_lAHOAGtyG84BwNaJzhuKnNQ --single-select-option-id <opt>`; options: In progress `8f6c9188`, Ready for
release `8a6b6b2e`, Done `bb40dc8f` (or look them up with `gh project field-list 2 --owner henriquevlopes`).
The board's built-in workflow sets Done when an issue closes (a merged PR with "Closes #n" closes it), so
**after every merge set the issue back to Ready for release**. gh needs the `project` scope (it has it since
2026-12-17; if it's lost, Henri runs `gh auth refresh -s project`). To let Henri try merged work before a
release, install main on the PC with `tools\deploy.ps1` (not a release). Issues are in English, labels
Low/Medium/High + Bug/Enhancement/Idea + area (e.g. GIF/Video).
