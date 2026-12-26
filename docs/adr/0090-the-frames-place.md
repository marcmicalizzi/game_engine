# ADR-0090: A region a later frame reads is taken by the frame's place, never by its slot

- **Status:** Proposed
- **Date:** 2026-12-22
- **Plan references:** docs/plan/04-renderer.md §4.3 (deformed vertices and the pool they are written to); docs/plan/11-performance-principles.md §11.6 (no hidden limits); roadmap R419, R420 and T383
- **Docs touched:** `docs/subsystems/renderer.md` ("The frame's place"), `docs/subsystems/water_live.md` ("What engine-view keeps by the frame's place"), `docs/subsystems/water.md`, `docs/subsystems/animation.md`

## Context

**How a frame gets its data to the card.** The CPU records a frame, submits it, and starts on the next one while the card is still drawing. The number of frames under way at once is the *frames in flight*, two by default. Some of what a frame needs changes every frame and is small, so the CPU writes it straight into memory the card can read, with no copy and no barrier: the bone matrices of skinned characters, the weights of morphed ones, the table that says how each deformed instance is bent, the poses of swaying trees, the small records that say where a live water body's depths are.

Writing in place is safe only if the card is not still reading what is overwritten. So each of these tables has three copies side by side, called *regions*, and a frame wrote the region of its **frame slot**. The slot is a counter that goes round the frames in flight: 0, 1, 0, 1 at two. At the start of a frame the CPU waits until the card has finished the frame that last had the same slot (`FrameContext::begin_frame`), so a frame never overwrites its own slot's earlier data under a reader.

**What that rule leaves out.** It covers a frame reading its own data and nothing else. When the renderer samples over time, it blends several frames into one picture, so it must find where each pixel's surface was in the frame before; for that it has to know how far each deformed vertex moved. It finds out by deforming the vertices twice: once from this frame's tables, and once from **last frame's** (`MotionPass::previous`). So frame k+1 reads frame k's region. With two frames in flight, frame k+2 has frame k's slot, has waited for frame k alone, and writes that region while frame k+1 may still be reading it.

**It was found twice in one day**, 2026-12-21:

- **T383**, the trees' poses. This one was seen. A recorded walk through moving grass, replayed in a release build with sampling over time on, drew a different last picture on every one of ten replays; in the merge gate the pictures were thousands of pixels apart at the blades, by up to 38 of 255.
- **R419 and R420**, found by reading every region a later frame reads, and not reproduced by a run. The deform table has the same fault, and so has everything its records point at: bones, morph weights, the live water records. engine-view, a *host* (a program that calls the renderer and is no part of it), keeps a water tile's depths in the same way, and the renderer reaches those through last frame's table too.

The next table of this kind would be written by slot again, because the slot is the index a frame has in its hand. That is why this is a decision and not only a mend.

**The alternatives:**

1. **Wait longer.** The CPU could wait for the reading frame as well. At two frames in flight that reader is the frame just submitted, so this is one frame in flight under another name: the CPU and the card would work one after the other.
2. **Keep a copy of last frame's data for the frame that reads it**, as is done for the transforms of moved instances. That is a second copy of every bone matrix each frame and a second set of regions, and it could not reach a host's own memory without copying that too.
3. **Let each table step round its three regions by itself, at each write.** This was T383's first mend, and it closed the race for the poses: the replay above then drew the same pictures in each of 23 rounds. But each table then has its own idea of which region is last frame's. It also goes wrong after a failure: a recording that wrote its poses and was then abandoned had already stepped, so the next one wrote the region that the last submitted frame was reading.
4. **One index for the whole frame, held once**, which moves on when the card is given a frame and not when something is written.

The fourth was chosen. The tables are in effect one region cut into parts: a deform record holds the addresses of the same frame's bones, weights and water record, the water record holds the address of the host's depths, and the block in front of the tree poses holds the address of the trail that walkers leave in the grass. Following last frame's table reaches all of them, so they have to agree on what "last frame's" is.

## Decision

1. **A region the CPU writes while a frame is recorded, and that a later frame reads as last frame's, is chosen by the frame's *place*.** A place is a number from 0 to 2 that says which of the three regions is meant. It is not the frame slot. A table that only its own frame reads may stay by slot.

2. **One index, held once.** `renderer::FramePlaces` (`systems/renderer/frame_places.h`), a member of the `SceneRenderer`, holds it. `write()` is the place this recording writes. `previous()` is last frame's place for the card to read, or "none" when the card may not read it. `before(place)` is the place that comes before a given one, with no condition, for the CPU alone (decision 5). No table keeps an index of its own.

3. **The place moves on at the submission and nowhere else.** `SceneRenderer::submit_recorded` moves it when the card's queue, which submitted work waits in, has accepted the recording. A recording that fails or is refused leaves it alone, and the next recording writes the same place again, which no frame on the card was told to read. A frame that is drawn more than once is several recordings on the card, and moves the place once for each.

4. **A place has its own type.** Nothing converts an integer to a `FramePlace`, so handing a frame slot to a table that wants a place does not compile. A type was preferred to a naming rule because both are small numbers and they agree for the first two frames of a run at the default two in flight, which is long enough for a mistake to look right. `place_at` makes a place from an integer, by name, for code that visits every region (making the tables, a test). A frame's write never uses it.

5. **The card reads last frame's region only at the place `previous()` gives.** With N frames in flight and three places, a frame's own data is safe while N is at most 3, and last frame's while N is at most 2. So `previous()` answers none at three frames in flight, for every table at once, and `SceneRenderer::create` refuses more than three for a scene that has any of these tables. Where last frame's may not be read, the second deformation uses this frame's tables: the motion of the instance and of the camera is still measured, and what bones, weights, poses or water did to the vertex is not. The motion pass adds three conditions of its own: there is a last recording to measure from (there is none on the first frame, or after a reset of the history such as a camera cut); the place given is the one that recording wrote; and the scene's tables have not changed in between.

   The rule is for what a frame's passes read on the card. Code on the CPU that wants the region of the place before, as the measurement of how far trees sway does, finds it with `FramePlaces::before`. That is safe at any count of frames in flight where, as there, the region is one that only the CPU writes and the thread that records the frame does the reading, between its own writes; whether the region holds a last frame at all is then the caller's to check.

6. **A host's own memory follows the same place.** A frame step ([ADR-0081](0081-a-frame-records-the-ticks-a-simulation-owes.md)) is handed `FrameStepContext::place` beside `slot`. What it writes for the frame's passes to read, it keeps by place; what only its own frame uses, its staging and read-backs, it keeps by slot.

7. **New code complies** when a new table of this kind takes a `FramePlace` in its accessors, when its passes read last frame's region only at the place `FramePlaces::previous` gives, and when a test fails if its write goes back to the slot's region. The cases to copy are in `systems/renderer/tests/motion_tests.cpp`.

## Consequences

**What a frame's second deformation reads:**

| Frames in flight | By slot | By place |
|---|---|---|
| 1 | this frame's data, because last frame had the same slot | last frame's; nothing else is on the card |
| 2 (the default) | last frame's, which the next frame could be overwriting | last frame's; the recording that writes it again, three on, has waited for this reader |
| 3 | last frame's, which a later frame could be overwriting | this frame's |
| 4 or more | refused for skinned scenes and scenes with trees or grass; accepted for morphed and water scenes, whose tables have no fourth region | refused for all of them |

- **No memory, no copy and no wait is added.** Every one of these tables already had three regions, and by slot the third was never used at two frames in flight.
- **With sampling over time off, no picture changes**: a frame then reads only what it wrote. With it on, a picture can change at one frame in flight and at three. At two it can change only in the recording that follows one of three things: a submission by a window that only presents a picture already drawn, a frame that was begun and then aborted, or a recording that failed or was refused. Each uses up a frame slot and leaves the place where it was.
- **A fourth region is not built.** It would let last frame's data be read at three frames in flight, for a third more memory in each table. A streamed scene starts with space set aside for trees that have not arrived yet: 1,024 deform records, 49,152 bytes a region, and the poses of 8,192 tree parts with the block in front of them, 655,600 bytes a region. Those figures are that starting reserve's alone; what the scene loads comes on top, and both tables grow with the scene.
- **One rule can be tested once.** That no recording writes a region a frame on the card was told to read is checked over every pattern of failures in twelve recordings, at one, two and three frames in flight, with no card and no clock. Each table then needs only a case that its bytes land in the place `FramePlaces` named.
- **The type protects down to where a place is turned into a number.** Below that point the compiler no longer helps. When this was written, 2026-12-22, that was so of the tree poses and the trail (`TrailState::frame` took an integer), and of engine-view where it indexed its depths.
- **There is one index per renderer, but the regions belong to the scene.** Two renderers recording the same scene at the same time would each have an index of their own over one set of regions. This decision does not make that safe.

**Not covered.** The place says which region a frame writes. It does not order:

- buffers the card itself writes and hands to the next frame (the visibility buffer, the motion buffer, the depth pyramid): those are for the render graph's barriers to order (R421, R424);
- memory that a region only *points at* and that something else rewrites, such as the state of a live water simulation (R422);
- writes made into all three regions between frames: each needs a reason of its own to be safe. When this was written, 2026-12-22, a change of a morphed instance's own shape (`SceneRenderer::set_instance_morph_weights`) was such a write;
- work that a recording took off a list and then lost because it failed, such as the changed rows of the trail (R423).

**Forbidden:** choosing such a region by frame slot; a second index that moves on anywhere but at the submission; a pass that reads last frame's region at any place but the one `previous()` gives.

**Two questions are the project owner's and are open.** What is built is one answer to each, and the rest of the decision stands whichever way they are answered.

1. *Should a renderer with one frame in flight read last frame's data for a deformed vertex's motion?* It does as built, which measures that motion as at two frames in flight, and changes such a picture from what it was. Saying no is one more condition in `previous()`.
2. *Should a fourth region be built, so that three frames in flight can read last frame's data too?* It is not built. Saying yes costs the third more memory above; saying no leaves a deformed vertex's own motion unmeasured at three.

## Revisit when

- A host is to run three frames in flight with sampling over time on: the fourth region's memory is then weighed against the motion that is not measured.
- One table grows until three regions of it cost too much: a copy of last frame's data for the one reader may then be cheaper for that table.
- One of these tables comes to be written by the card and not by the CPU: its safety is then the render graph's, and the counting in decision 5 no longer describes it.
- `FrameContext` learns to wait for something other than the frame that last had the slot.
- Two renderers are to draw one scene at the same time.
