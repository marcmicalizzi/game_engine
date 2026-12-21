#pragma once

// **The renderer's frame-step registration point** (docs/subsystems/renderer.md, "Frame steps";
// ADR-0081 decisions 2 to 4; ADR-0027). A simulation that advances a state on the card by ticks —
// the live water first (W191), a cloth, a smoke or a sand on the same terms — registers one
// function with `SceneRenderer::add_frame_step`, and the renderer calls it at the top of **every
// recorded frame's** render-graph build, before the frame's first pass and so before the cull,
// the deformed-vertex pool, the rasterizers, the traced chain and the resolve: under every
// rasterizer, the ray path, `--raster direct`, every debug view and the ramp, in a capture's every
// frame and a flight's warm-ups and drain. Registered steps are called in the order registered.
//
// **A step touches its own buffers and nothing of the picture.** Its context is the graph, the GPU
// timer, the device, the bindless set, the frame slot and the frame index: no image, no visibility
// buffer, no view, no camera, no eye, no clock and no `dt_s`. A step's passes declare the buffers
// they import or make through `graph`, which places every barrier (gfx.md, "Render graph v0":
// passes are recorded in declaration order, so being called first is being first). Registering a
// step makes no linear image, changes no resolve pipeline and adds no branch to the resolve; a step
// with nothing to do this frame adds no pass, no import and no barrier.
//
// **A frame's step is recorded once for each frame the host hands over**, however many times the
// renderer records that frame (a redraw of the measured runs, `render_offscreen`'s growth, a
// capture's accumulation cycle and its normals frame). The renderer calls the function in every
// recording; it is the step that records its work only when its host armed it (ADR-0081 decision
// 4), and its commit — called by `SceneRenderer::submit_recorded` once the queue has accepted a
// recording, never for one that failed — that disarms it and marks what that recording staged as
// on the card. So a recording that failed stages and steps again in the next.
//
// **What a step must not do in a frame**: allocate (an engine allocation, a device buffer, a
// pipeline: everything is made at attach), wait for the device, or read back. A commit must not add
// or remove a step (the list is being walked when it is called). The `error` a step is handed may
// be null.
//
// **One zone a frame, under one name.** Its GPU time is its own timer zone, summed into
// `Stats::gpu_frame_steps` and the frame record's `PassMs::frame_steps`. The renderer's timer has
// room for **one** zone per registered step a frame, and `GpuTimer::begin` takes a slot per begin,
// drops a zone past its room without a word and stops the process on a nested begin. So a step
// begins its zone in the body of the first pass it records in a frame and ends it in the body of
// its last (its passes are the graph's first, consecutive, and execute in that order): one slot a
// frame however many passes, nothing nested inside it and no second name. The name must be its own:
// `GpuTimer::ms` sums every zone of a name, so a name another step or the renderer uses ("cull",
// "resolve", "sky", ...) would be counted in `frame_steps` and in that bucket both, and
// `add_frame_step` refuses one another registered step already uses.
//
// **Removal and the frames in flight.** `remove_frame_step` waits for the device, but the frames it
// waited for are folded into `Stats` later, against the list without the removed step: up to
// `frames_in_flight` frames of its time land in `unbucketed`, not in `frame_steps`.

#include <core/base/types.h>
#include <systems/renderer/frame_places.h>

#include <string>

namespace engine::gfx {
class BindlessSet;
class Device;
class GpuTimer;
class RenderGraph;
}  // namespace engine::gfx

namespace engine::renderer {

// Steps a renderer holds at once.
inline constexpr u32 k_max_frame_steps = 4;

// What a step is handed in a recording: enough to record compute passes of its own into the frame's
// graph (its buffers imported through `graph`, a dispatch direct or indirect, its zone through
// `timer`) and nothing with which to touch the picture.
struct FrameStepContext {
  gfx::RenderGraph* graph = nullptr;
  // The frame's GPU timer: `timer->begin(cb, zone)` in the body of the step's first pass this
  // frame, `timer->end(cb)` in the body of its last, `zone` the name it registered (above).
  gfx::GpuTimer* timer = nullptr;
  const gfx::Device* device = nullptr;
  // The scene's bindless set, for a step whose shader reads through an address or a slot it holds.
  gfx::BindlessSet* bindless = nullptr;
  // The frame slot being recorded, of `frames_in_flight`: a step's per-frame host-visible blocks
  // (its staging, its read-back) are one per slot, written while the slot's previous frame is known
  // to be done — `begin_frame` waited for it.
  u32 slot = 0;
  // The frame's place (frame_places.h; renderer.md, "The frame's place"): what a step hands the
  // scene for the frame's passes to read (`GpuScene::set_water_live_source`), and any host-visible
  // region of its own those passes reach through it, is kept by place and never by slot — the next
  // frame's second pool write reads this recording's as last frame's, and by slot the frame after
  // would be writing it (R419, R420). The same in every call of one recording; a recording that
  // fails is handed the same place again.
  FramePlace place;
  u32 frames_in_flight = 0;
  u64 frame_index = 0;  // `FrameDesc::frame_index`: the same in every recording of one frame
};

// What a commit is told of the recording the queue accepted.
struct FrameStepCommit {
  u32 slot = 0;         // the slot that recording was made in (`FrameStepContext::slot`)
  u64 frame_index = 0;  // its `FrameDesc::frame_index`
  u64 value = 0;        // the frame context's timeline value the recording signals when done
};

// A step: adds its passes to `context.graph`, or none. False, with `error`, fails the frame
// (nothing is submitted beyond an empty command buffer, and no commit is called). Called between
// `begin_frame` and `submit_frame`, on the thread that records the frame, once a recording.
using FrameStepFn = bool (*)(const FrameStepContext& context, void* user, std::string* error);
// A step's commit: called once for every recording the queue accepted, after the submission and on
// the same thread, in the order the steps were registered; never for a recording that failed.
using FrameStepCommitFn = void (*)(const FrameStepCommit& commit, void* user);

}  // namespace engine::renderer
