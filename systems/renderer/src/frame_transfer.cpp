// The switch of the frame's transfer count (frame_transfer.h; roadmap R227).
#include <foundation/tunables/tunables.h>
#include <systems/renderer/frame_transfer.h>

namespace engine::renderer {

namespace {

// Off by default: the record a flight writes is then the bytes it was, and a frame's writes meet
// one untaken branch each. Read once, when a renderer is made, so no frame reads a tunable.
tunables::Bool frame_transfer{
    "renderer.frame.transfer", false,
    "Count the bytes each frame writes for the card and copies back from it, by path, into the "
    "frame record (FrameGpu.transfer) and the flight's summary (R227)"};

}  // namespace

bool frame_transfer_tunable() noexcept { return frame_transfer.get(); }

}  // namespace engine::renderer
