---
name: github-board-status
description: Henri wants the GitHub project board Status kept up to date while working; gh on the PC lacked the project scope on 2026-12-17
metadata:
  type: feedback
---

Henri wants each task's issue moved on the board (github.com/users/henriquevlopes/projects/2, Status: Inbox, To do, In progress, Done) as work goes: In progress when starting, Done when finished.

**Why:** he follows the work from the board.

**How to apply:** use `gh project item-edit`. On 2026-12-17 the PC's gh token had no `project` scope; Henri must run `gh auth refresh -s project` himself (browser sign-in). If it still fails, tell him instead of skipping silently. Issues are in English, labels Low/Medium/High + Bug/Enhancement/Idea + area (e.g. GIF/Video).
