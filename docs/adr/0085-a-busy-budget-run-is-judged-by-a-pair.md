# ADR-0085: A busy budget run is judged by a pair against the last gated binary

- **Status:** Proposed
- **Date:** 2026-12-03
- **Plan references:** docs/plan/09-testing-profiling.md, docs/plan/11-performance-principles.md §11.1; ADR-0018 (frame budgets are merge gates), roadmap T253, T252, T277
- **Docs touched:** `docs/subsystems/bench.md` ("A busy flight judged by a pair"), `docs/ci/gate.md` ("A busy end flight judged by a pair"), `docs/experiments/budget-pair-floor-2026-12-03.md`

## Context

ADR-0018 makes the frame budgets a merge gate, and since T161 and T252 a run over its budget on a
busy machine is no verdict: `tools/frame-budget.ps1` exits 4, the gate flies the busy runs once
more at its end, and a run still busy there leaves the step inconclusive, so the merge past it is
the owner's decision. This machine is never quiet at night or by day (a dozen agents, two
coordinators, the owner's own sessions), so that decision has become routine. Roadmap T253 asks
whether a busy run can be judged by a difference instead: the previous gated binary flown beside
the tip in the same minutes, previous, tip, tip, previous.

A difference is only as good as the difference one binary shows against itself. The floor was
measured first ([the floor](../experiments/budget-pair-floor-2026-12-03.md)): batch 82's gated
`engine-view` flown against itself A B B A on every budget run it could fly, twice, hours apart, on
a busy night (others' CPU 20 to 100 %, others' GPU 2 to 5 %; every figure an upper bound). What it
found, by statistic:

- **A GPU median holds.** The largest false difference of any judged GPU median was 2.2 % of a
  0.77 ms pass (0.017 ms) and 0.013 ms of a 4.47 ms total; the largest on a line under 0.5 ms was
  0.011 ms. The GPU timer reads the card's own work, which others' CPU barely reaches.
- **A p99 does not.** A chain pass's tail is two-moded, and two steady sides of one binary sat
  0.2 ms apart on it (`rt_emit` on the erg, `cull` a round later): a floor wide enough to pass that is
  the absolute p99 tolerance's own size.
- **The frame thread's median does not.** It moved with others' CPU by up to 21 % between the sides
  of one binary, and it was the line over its limit in every busy flight of the night. Its 10th and
  25th percentiles moved by up to 14 % and 18 % (the page's table): none holds a floor that would
  catch a regression of the size a budget exists to catch.

## Decision

1. **The end flight of a gate's busy runs may be a pair**, with `tools/gate.ps1 -BudgetPrevious
   <dir>`, the folder `tools/after-gate.ps1 -CopyTo` kept at the last merge with its `kept.json`. The
   front flight stays a flight of the tip alone. **The coordinator does not pass the flag until this
   ADR is accepted**; without it the gate behaves exactly as before.
2. **A quiet over is red whatever the pair says.** The absolute budgets stay what a quiet flight is
   held to, so the pair can only decide a run that is over on a busy machine and nowhere else.
3. **Only a GPU median is paired into a pass**, at the measured floor, `tolerance.pair.gpu.median`
   in the budget file (3 % + 0.02 ms of the previous side's mean). A CPU line and any p99 have no
   floor: over in both tip flights, they stay inconclusive, their side-by-side difference written to
   the verdict (`budgets.pair_lines`) for whoever decides.
4. **A run is `paired` (green)** only when every line over in both tip flights is a GPU median, both
   sides are steady (each side's two flights within the floor of each other), and the tip's mean is
   within the floor of the previous one's. Steady and dearer is `pair-over`, red. Anything else is
   inconclusive, as today.
5. **A chain of pairs has an end.** Each run's chain, how many gated binaries in a row had that run
   completed by a pair, is kept in `kept.json` (`budgets.pair_chains`); a run whose previous binary's
   chain has reached `tolerance.pair.chain_most` (3) is not paired again: its busy over stays
   inconclusive until a flight of its own passes, which resets its chain to zero. A binary whose
   budgets were not decided green is no reference at all.
6. **A pair's red is a red.** A `pair-over` is carried by a later gate of the same bytes as a quiet
   over is, keyed also by the SHA-256 of the binary it was flown against (`budgets.red_by_pair`): only
   a gate that pairs against another binary flies it again.
7. **The previous binary is warmed.** It has never run from its kept folder, and the driver's own
   pipeline cache is per executable path, so one unjudged warm-up flight of it precedes the four
   (`<id>.warmup-0.jsonl`, kept, never a side): a cold first flight compiling in its judged frames
   would be slower and bias the pair toward a pass.
8. **A pair never re-baselines.**

## Consequences

- A busy merge whose only over is a GPU median that a steady pair shows did not move is green
  without the owner's decision; a busy merge whose over is the frame thread's median (the common case
  on the floor's night) is still the owner's, now with the pair's difference beside it.
- A regression inside the floor (up to 3 % + 0.02 ms of a pass) can pass a busy gate, and at most
  three merges in a row of one run can rest on pairs before a flight of its own must pass; the next
  quiet flight still holds every run to the absolute budget, so a drift is caught there.
- **A busy run gets one more draw at its absolute limits.** A line under its limit in either of the
  pair's two tip flights passes, as a busy flight under its limit passes today; with the front flight
  that is three flights of the tip where today's busy run has two (the front and the end). It rests
  on the premise the gate already rests on, that other work only adds cost, so the cheapest flight is
  the nearest to the truth. Judging the absolute pass on the first tip flight alone would keep the
  draws at two, at the cost of ignoring a flight already flown: that choice is the owner's to make
  with this ADR, and it is one line in `Test-FrameBudgetPair`.
- A pair costs five flights a busy run (the warm-up and the four), only at the end flight.
- `tools/after-gate.ps1` keeps a record of the binary it copies out; the gate verdict gains
  `paired_against`, `paired_runs`, `pair_lines`, `pair_chains` and `red_by_pair`.
- Forbidden: widening `tolerance.pair` past what a measured floor supports, adding a CPU or p99
  floor without a statistic shown to hold beside others' CPU, and pairing against a binary whose
  `kept.json` does not match its bytes.

## Revisit when

- A statistic of the frame thread is shown to hold beside others' CPU (roadmap T277); then a CPU line
  may be paired, at that statistic's measured floor.
- The overlook's and the static world's floors are measured (owed by T253), or a gate's own pairs,
  flown back to back, show a floor narrower or wider than this one.
- The machine gets a reliably quiet window, which makes the pair unnecessary.
