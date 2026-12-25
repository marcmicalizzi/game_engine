#pragma once

// A buffer of the accumulation's, made or its refusal noted (accumulation_off.h; roadmap R495): the
// motion pass, the accumulation and the alternating sun rays make every buffer of theirs through
// this, so a caller whose `create` or `resize` returned false can tell memory the device would not
// give (`noted` names it) from a shader or a pipeline that failed (`noted` is empty).

#include <domain/gfx/resources.h>
#include <systems/renderer/accumulation_off.h>

#include <string>

namespace engine::renderer {

inline bool make_noted_buffer(const gfx::Device& device, const char* name, u64 bytes,
                              gfx::BufferUsage usage, bool host_visible, gfx::BufferResource& out,
                              MemoryRefusal& noted, std::string* error) {
  if (gfx::create_buffer(device, bytes, usage, host_visible, out, error)) return true;
  noted = MemoryRefusal{name, bytes};
  return false;
}

}  // namespace engine::renderer
