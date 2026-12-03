# The pair's floor: one binary against itself on a busy machine (T253, 2026-12-02 to 03)

A frame budget over its limit on a busy machine has been refused a verdict (exit 4), and the
remedy, a quiet machine, is one nobody can promise on a box shared by a dozen agents and the
owner's own sessions. Roadmap T253 judges such a flight by a **pair** instead: the previous gated
binary flown beside the tip in the order previous, tip, tip, previous, and each budgeted line the
tip is over its limit on compared side with side ([bench](../subsystems/bench.md#a-busy-flight-judged-by-a-pair)
has the rule). A pair says "no dearer than the previous binary" only within the difference two
flights of **one** binary show on the same machine in the same minutes: the floor. This page
measures it, before anything is judged by it, and says which statistics a pair can hold at all.

## What was flown

- **The binary**: batch 82's gated `msvc-release` `engine-view` (main's code at `0f277c29`, copied
  out by `tools/after-gate.ps1`; SHA-256 `818ec833ccd5fc89…`), copied once into the row's scratch.
  Both sides of every pair are that one file.
- **The runs**: every run of `content/budgets/frame-budgets.json` but `overlook-1080p`, through the
  base tree's own `tools/frame-budget.ps1` (`-Run <id> -Exe <copy> -WaitQuiet 0`), so each flight
  is exactly a gate flight: the frame thread pinned (`-FrameCpu auto`, logical CPU 4), the GPU lock
  taken a flight, no material pack, the budget's own arguments, plus `--ddc <one scratch root>`
  for both sides (a copied-out binary finds no root and would decode its textures, which on the erg
  is 0.09 ms of resolve: [bench](../subsystems/bench.md), "a pairing that lied"). The overlook draws
  the Khronos glTF samples, which this worktree had not fetched and the row downloaded nothing;
  its floor is owed, and until it is measured the overlook's lines are held by the same floor as
  the rest (a 0.15 ms run whose lines are tens of microseconds, so the floor's absolute part
  governs them).
- **The order**: for each run in turn, A B B A (four flights of the same file), two minutes between
  flights as the night's rules ask of a hand flight; the gate's own pair flies its four back to back
  under one lock each, so the floor here, with its gaps, is the wider of the two.
- **The watts**: `ENGINE_BOARD_POWER=1`, the card's board power sampled at 4 Hz through every flight
  and reduced over its measured frames (the gate flies without the sampler; both sides here carry it).
- **Twice, hours apart**: once from 23:15 on 2026-12-02 and once after 03:00 on 2026-12-03, each
  beside the night's other rows (agents' builds, the coordinators' flights, the owner's sessions).
