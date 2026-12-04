# An offscreen replay against the window walk it replays (T289, W274's first question), 2026-12-03

**The question** (roadmap T289; the forest proof of concept's need 191 (d)): the owner's window walk of the forest's v67 (batch 81's binaries, 441 s, 3840×2160, `--raster rt --shadows rt` with the bounce, its memory and its guide, accumulation on, micromaps) reads a GPU span median of **33.0 ms**; the same walk replayed offscreen from its input log reads **41.7** on the same binaries and **42.5** on batch 83's. Until that is explained a replay compares two binaries and cannot stand for the owner's frame. And (roadmap W274) whether the game module's ground reads on the frame's thread cost the frame anything.

**The answer, read from the records that exist** (no flight; the proof of concept's text records only): **most of the 8.7 ms is not the GPU's.** The two medians count different frames. The window's figure was taken from its loading frames on (frame 3,860, the walk's 159th second) and the replay's from frame 600 (its 10th second), and the window's frames are not evenly spread over the walk's time while the replay's are: a window draws as many frames as its frame time allows, so its cheap stretches put more frames into a median than its expensive ones, where an offscreen replay draws exactly one frame per four ticks (1/60 s of the world) whatever a frame costs. Weighted by the world time each frame stands for, over the same stretch, the window reads 37.7 ms and the replay 39.0. **What is left at the same moment of the walk, on the same binary, is 1.3 to 2.1 ms (3 to 5 %)**, and it is the bounce's sample pass more than any other: standing still for 130 s on the same picture (the same visible pairs to the pair), the replay spends 1.15 ms more in `gi sample` than the window, of 2.13 ms in all. That remainder is measured; its cause is a reading. On the staging, flown offscreen in pairs the same night, a frame that stands for 2.5 times the world's motion (the window's step) costs the same to 0.14 ms, so the world clock's step is not it; the frame clock the bounce's cache counts in could not be changed without a build (below).

## The records

| Run | Binary | Where (the proof of concept's `reports\`) | Frames | World s a frame |
|---|---|---|---|---|
| The owner's window walk | batch 81, 07fad734 | `lab\20261201-195431-055` (`run.json`, `frames.jsonl`, `report.json`) | 13,160 | 0.0375 median (9 ticks), 0.017 to 0.050 (p5, p95) |
| Its replay, the control | batch 81, 07fad734 | `quality-v70\walk-b81` | 27,712 | 0.0167 (4 ticks), every frame |
| Its replay | batch 83, 9d592027 | `quality-v70\walk-b83` | 27,712 | 0.0167 (4 ticks), every frame |

Read with scratch scripts over the frame records (`frame`, `time`, `gpu_frame.span_ms`, `reconstructed.gpu_ms` by pass, `visible_pairs`, `shadow_casters`, `rt_built`, the walk's fields), each record placed by its own `time`, the world second it stands for. The window's records carry `time` too, so a window frame and a replay frame of the same world moment can be set side by side; the camera, the walker and the game are the recording's to the tick on both sides ([the replay guarantee](../subsystems/apps.md#the-replay-guarantee)), and where the camera stood still the counts agree exactly.

**What each side's header says it ran, every difference:**

| | Window | Replay |
|---|---|---|
| Output | `hdr10`: A2B10G10R10, PQ, paper white 240 nits, peak 1,015 (the display's) | 8-bit R8G8B8A8, SDR (`output.encoding` `sdr`) |
| Present | `immediate`, `--pace auto` (so unpaced), `--present-max-hz 0`, two frames in flight, three images | none (offscreen) |
| The frame's step | the window's own time: 9 ticks median, 10 while standing (about 24 to 27 frames a world second) | 4 ticks, 60 frames a world second |
| The ground | stepped behind the frames (a window) | stepped behind (`--terrain-async` on batch 83's; batch 81's waited for 743 frames, 130 s, which counts in its frame times and not its GPU span) |
| Sound | the game's, on the owner's device | `--audio off` |
| Resolution, rates, tunables | 3840×2160 native, `--world-rate 1`, `--time-rate 0`, `--time-of-day 15`, the same thirteen tunables | the same |
| Machine | the owner's evening of 2026-12-01; others' CPU 18 % at the start | 2026-12-03 afternoon; others' CPU 7 to 12 %, the card 7 % busy at the start |

## Where the 8.7 ms goes

On the control (batch 81's replay, the window's own binary), 41.73 − 33.01 = 8.72 ms, every step measured:

| Step | Window | Replay | Difference |
|---|---|---|---|
| The handoff's figures: the window from frame 3,860, the replay from frame 600, each frame one count | 33.01 | 41.73 | 8.72 |
| The window weighted by the world time its frames stand for (same frames) | **37.68** (+4.67) | | |
| The replay over the window's stretch (world 159 to 462 s) | | **38.97** (−2.76: the walk's first 150 s are the costlier) | |
| **What is left at the same moment of the walk** | 37.68 | 38.97 | **1.29** |

The steps telescope exactly (4.67 + 2.76 + 1.29 = 8.72) and each changes one side only, so their order does not change the split. What does is the stretch taken as common, the window's 159 to 462 s: matched second by second over the whole walk (below) the remainder is 1.64.

On batch 83's replay the same steps are +4.67, −2.28 and **2.52** (40.20 against 37.68): batch 83's replay reads 0.75 ms above the control's median and 1.23 ms above it at the same moment, batch 83's own and one run each, which the proof of concept's handoff already read as within a run's noise.

The weighting is not small because the walk is not even: the window drew 465 frames in the world's ten seconds from 370 s (22 ms each) and 203 in the ten from 80 s (49 ms each), so a median over its frames counts the cheap ten seconds twice. A replay at four ticks a frame counts every second alike. **Two runs that pace their frames differently are compared second by second, or by medians weighted by the world time each frame stands for, never by a median over their frames.**

## The remainder, by pass

Matched world second by world second over the whole walk (the median over 440 s of each second's replay median less its window median), and over the 130 s from 160 to 290 s, where the owner stood still and both sides drew the same 2,426,874 visible pairs and built 261,867 clusters (the window) and 261,879 (the replays):

| Pass (`reconstructed.gpu_ms`) | Per world second, b81 | Per world second, b83 | Standing, window | Standing, b81 | Standing, b83 |
|---|---|---|---|---|---|
| `gi_trace` (the bounce's `gi sample`) | +0.65 | +0.79 | 2.60 | 3.75 (+1.15) | 3.89 (+1.29) |
| `resolve` | +0.44 | +1.01 | 10.12 | 10.52 (+0.41) | 11.10 (+0.99) |
| `trace` (the primary rays) | +0.28 | +0.50 | 6.56 | 6.82 (+0.26) | 7.01 (+0.44) |
| `motion` | +0.22 | | 4.75 | 5.15 (+0.40) | 4.61 (−0.15) |
| `rt` (the chain) | +0.22 | +0.51 | 7.67 | 7.75 (+0.08) | 8.10 (+0.42) |
| `deform` | +0.18 | | 4.25 | 4.66 (+0.40) | 4.26 (0.00) |
| `clas` (inside `rt`) | +0.19 | +0.35 | 5.68 | 5.74 (+0.06) | 6.00 (+0.32) |
| `frame_passes` | +0.12 | +0.35 | 1.75 | 1.89 (+0.13) | 2.05 (+0.30) |
| `tables` | −0.21 | −0.21 | 0.37 | 0.17 (−0.20) | 0.17 (−0.20) |
| **span** | **+1.64** | **+2.99** | 40.79 | 42.92 (+2.13) | 43.63 (+2.84) |

(Blank: under 0.05 ms. Batch 83's `deform` and `motion` moved with R303's pools of 64, so the control is the row to read for a cause.) The rest of the record agrees between the two sides while standing: `rt_references`, `table_pairs` and `shadow_casters` within 1 %, `hole_pairs` 2 % fewer on the replay.

**What it is not**: not the picture (the counts agree); not a lower clock on the replay's side (a clock would stretch every pass alike, and `cull`, `tlas` and `blas` agree within 1.5 %, where `gi sample` is 44 % longer); not the frame's thread (both sides wait for the card: the frame's wait for its slot is 31 ms in the window and 37 ms in the replay). **What it reads as** (a reading): the passes that grew are the ones that carry state from frame to frame and count their state in frames. The bounce's cache counts its cells' age and history in its own frames (`gi_frame_`, a cell freed after 240 frames or 16 unsampled frames under pressure, read whole at 255 samples, its memory up to sixteen histories; [renderer](../subsystems/renderer.md)), the accumulation's history is a count of frames, and `motion` and `deform` are what moved between two frames. The replay draws 60 frames a world second and the window 24 to 27, so at the same moment of the walk the two caches have seen different numbers of frames of the same light and the same motion; a pass whose cost depends on what its cache holds is not expected to cost the same. The output format (8-bit against PQ 10-bit) is the other difference a frame's GPU work sees, and it touches the resolve's write and the frame's last passes (`frame_passes` +0.13 ms), not the bounce's sample pass.

## Flown on the staging

The night of 2026-12-03 to 04, batch 83's gated `msvc-release` binary (9d592027) copied out, the engine's forest staging (`scene-staging.json` with its own derived data and material pack named), the hand-written staging walk of W235's pair (a 90 s sprint east, 21,700 ticks, 5,425 frames) replayed offscreen with `--terrain-async` at the owner's settings (3840×2160, `--raster rt --shadows rt`, the bounce with its memory and guide, accumulation, micromaps, flora motion, `--no-lights`), one GPU lock a flight, a warm-up load first, then A B A B; medians over frames 600 on, the board's power (`nvidia-smi`, every 0.4 s) over the same frames. The machine was not quiet: others' CPU 11.7 to 23.2 % at the flights' starts and 12.5 to 14.9 % at their ends, the card otherwise idle (2 % busy) under our lock, so every figure is an upper bound.

**What can be changed offscreen, and what cannot.** An offscreen replay steps four ticks a frame, fixed (`ticks_per_frame` in engine-view's `main.cpp`, from the log's tick rate over the frame index's sixty a second): no flag or tunable changes it, so the frame clock the bounce's cache and the accumulation count in cannot be set to the window's without a build. The renderer's world clock can: `--world-rate 2.5` makes each frame stand for 2.5/60 s of the water's, the wind's and the trees' sway (the window's standing frames were ten ticks), while the walk, its ticks and the camera stay the recording's. No offscreen flight is paced (`--pace`, `--present` and `--present-max-hz` are a window's), and the output format offscreen is `--present-format`, which tonight's flights do not name.

| Flight | World rate | GPU span median, mean, p95 | `gi_trace` | `resolve` | `motion` | `deform` | Board W (median) | Peak private (MiB) |
|---|---|---|---|---|---|---|---|---|
| A1 | 1 | 19.65, 19.72, 22.14 | 1.572 | 7.89 | 0.901 | 0.718 | 395 | 20,244 |
| B1 | 2.5 | 19.64, 19.72, 22.11 | 1.577 | 7.91 | 0.916 | 0.728 | 396 | 20,136 |
| A2 | 1 | 19.83, 19.91, 22.33 | 1.573 | 8.07 | 0.906 | 0.715 | 398 | 19,910 |
| B2 | 2.5 | 19.69, 19.76, 22.22 | 1.573 | 7.97 | 0.912 | 0.724 | 401 | 19,813 |

**The world clock's step does not move the frame** (measured): B less A is −0.02 and −0.14 ms of span, inside the 0.18 ms between the two A flights, and the bounce's sample pass is the same to 5 µs in all four. Every pass agrees within 2.2 % (the widest the resolve, 7.89 against 8.07 between the two A flights); the shadow casters agree to the pair and the visible pairs within 76 (A1's 374,962 against the other three's 374,886). So a frame that stands for more of the world's motion costs the same here: what the window's frames carry that the replay's do not is not the water's, wind's or trees' step. The staging is not the forest, though: it has no game and no animals, whose animation is stepped by the session's ticks and not the world rate, and its bounce costs 1.6 ms against the forest's 2.6 to 3.9, so it cannot show the forest's remainder by itself.

## What a replay may be read for

- **A replay compares binaries, and settings, against each other**: two replays of one log on one machine, each frame the same world moment, are a pair as any flight is (the common rules: interleaved, the machine's state said, watts beside).
- **A replay is not the owner's frame, and its median is not comparable with a window's.** Its frames are evenly spread over world time and a window's are not, and its frame clock (60 frames a world second) is not the window's, which moves what the frame-counted caches hold. Read against a window, a replay is compared world second by world second; even so it reads 1.3 to 2.1 ms (3 to 5 %) above the window on the forest at the owner's settings, on the same binary, mostly in the bounce's sample pass.
- **The window's side of a comparison is a window's run**: `--replay-input <log> --windowed --benchmark` flies the recording in the window at its recorded pace ([apps](../subsystems/apps.md#pacing)), which is the fair before and after of anything that only a window shows; no agent opens one.

## W274's first question: the game's ground reads on the frame's thread

From the same records (batch 83's replay, which attributes its reads, `FrameWalk` 4; and the window's, which counts them without saying whose), world seconds 20 to 462:

| | Window (b81) | Replay (b83) |
|---|---|---|
| Frames with a frame-thread ground read | 4,429 of 12,654 (35 %) | 4,413 of 26,513 (17 %) |
| Reads | 7,511 | 6,366 (the game's 6,325) |
| The ground queries' time on those frames above the other frames' median | 1,240 ms in all, 0.28 ms a reading frame | 1,533 ms in all, 0.35 ms a reading frame |
| Reading frames whose queries outlasted the frame's own wait for the card | 33 | 65 |
| Frames with one query over 10 ms (a cold read; the twelve earliest on each side 11 to 15 ms of io) | 26 | 40 |
| Reads a world second | 13 median, 41 at the 95th percentile | 10 median, 35 |

**So they cost the frame almost nothing today, because the frame waits for the card anyway**: the frame's thread spends a third of a millisecond more on a reading frame, inside a wait for its frame slot of about 31 ms (window) and 39 ms (replay) (the medians on the frames with a query over 1 ms); a read lengthened at most the 33 window frames (65 replay frames) whose queries outlasted that wait, and the frames with a query over 10 ms waited a median of 31.5 ms (window) and 43.3 ms (replay) for their slot, the shortest of the twelve earliest listed on each side 18.6 and 25.8 ms, each longer than its query (their frames are longer than the median because they come where the GPU's frames are, not because of the read: the slot wait on them is the walk's own). **That is a GPU-bound frame's answer and not a rule**: on a card that draws the forest in 16 ms, a 12 ms read is most of a frame. Whether a module should say where it will ask (W274's design) is therefore a question for the lower-end hardware and for a cold file cache, not for this machine's frame; the records answer only that, on this machine at these settings, the reads hide under the card's time.

## What is open

- **The remainder's cause** (1.3 to 2.1 ms on the forest, mostly `gi sample`) is a reading: the frame-counted state of the bounce's cache and the accumulation. Settling it needs a replay that steps as many ticks a frame as the window did, which is a build (an offscreen replay's ticks a frame as a setting; roadmap T294), then the forest's replay flown at four and at ten ticks a frame on one binary; equal spans would clear the frame clock and leave the output format and the window itself.
- **The output format** (PQ 10-bit against 8-bit) is flyable offscreen as one pair (`--present-format hdr10` against none, the staging walk, one binary), which this row's flights did not name; it is the coordinator's to fly.
- **The window's own side**: the forest walk replayed `--windowed --benchmark` on the window's binary is the one flight that compares a replay's mechanism with the walk it replays at the window's pace; it loads the proof of concept's world and is the proof of concept's to run.
- **Medians of runs that pace differently**: a flight summary weighted by the world time each frame stands for (beside today's, which counts frames) would have shown 37.7 against 39.0 at once (T294).
- **W274**: on a frame the card does not hide (the baseline tier, or a card that draws the forest in 16 ms), whether the game's reads cost the frame is open (roadmap W278); W274's design waits on it.
