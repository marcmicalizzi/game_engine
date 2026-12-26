#pragma once

// **A buffer or an image refused its memory, for a test** (docs/subsystems/gfx.md, "An allocation
// refused, for a test"; roadmap R495). What a caller does when the device has no room for something
// it can do without is a path no test reaches by filling a card: the bytes free are the machine's,
// a driver may page rather than refuse, and the machine is shared. So the refusal is made where the
// device is asked, in `create_buffer` and `create_image_2d`:
//
//     {
//       gfx::MemoryRefusalScope refuse(3);   // the fourth ask from here is refused
//       renderer.create(...);                // which sees VK_ERROR_OUT_OF_DEVICE_MEMORY
//       refuse.asks();                       // every ask, in order, the refused one among them
//     }
//
// **It is an object on the asking thread and nothing else**: no environment variable, no tunable,
// no field of a scene or of the protocol, so only code that holds one is refused anything, and a
// session cannot be started with it. With none open an ask costs one thread-local read beside the
// call into the driver. Not counted: the images `create_sampled_image_levels` makes and an
// `ImageChunks` pool's, and acceleration structures' own memory past the buffers they are made in.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>

namespace engine::gfx {

// One ask for memory: a buffer's bytes, or an image's extent (whose bytes the driver decides).
struct MemoryAsk {
  u64 bytes = 0;  // 0 for an image
  u32 width = 0;  // 0 for a buffer
  u32 height = 0;
  bool operator==(const MemoryAsk&) const = default;
};

namespace detail {
// Whether this ask is refused: false unless the calling thread has a scope open that says so.
bool memory_refused(const MemoryAsk& ask);
}  // namespace detail

class MemoryRefusalScope {
 public:
  static constexpr u32 k_none = 0xffffffffu;  // refuses nothing, and keeps the list
  // Refuses the ask of that index, counted from 0 on this thread since the scope was opened, and
  // that one alone: what is asked after it is given, as it is once something has been given back.
  explicit MemoryRefusalScope(u32 refuse = k_none) noexcept;
  ~MemoryRefusalScope();
  ENGINE_NON_COPYABLE(MemoryRefusalScope);

  const Vector<MemoryAsk>& asks() const noexcept { return asks_; }
  bool refused() const noexcept { return refused_; }

 private:
  friend bool detail::memory_refused(const MemoryAsk& ask);

  Vector<MemoryAsk> asks_;
  MemoryRefusalScope* outer_ = nullptr;  // the scope this one stands in: the innermost answers
  u32 refuse_ = k_none;
  bool refused_ = false;
};

}  // namespace engine::gfx
