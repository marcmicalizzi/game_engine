// The switch of the frame's transfer count (frame_transfer.h; roadmap R227).
#include <foundation/tunables/tunables.h>
#include <systems/renderer/frame_transfer.h>

namespace engine::renderer {

namespace {

// Off by default. Off, each write site a frame reaches meets one untaken branch, no block is kept
// or copied, and every record and summary still carries the field, as `"transfer":null`: what off
// costs, counted, is in renderer.md ("What a frame writes for the card and copies back"). Read
// once, when a renderer is made, so no frame reads a tunable.
tunables::Bool frame_transfer{
    "renderer.frame.transfer", false,
    "Count the bytes each frame writes for the card, stages for it and copies back, by path, into "
    "the frame record (FrameGpu.transfer) and the flight's summary: bytes written, not bytes over "
    "the link (R227)"};

}  // namespace

bool frame_transfer_tunable() noexcept { return frame_transfer.get(); }

}  // namespace engine::renderer
