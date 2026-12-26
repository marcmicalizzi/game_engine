#pragma once

// The shape mask step (roadmap G335; docs/subsystems/geometry.md, "Shape masks"): the masks a
// container's materials ask for, solved from its own finest triangles into
// `<ddc>/shape/<key>.shape`. A host runs it after the container is settled and only when it has a
// derived-data root, as it runs the texture step; a container that asks for none costs one read of
// its header and section table and writes nothing.
//
// The points are divided between the pool's workers and each writes its own slots, so the file's
// bytes do not depend on how many there are.

#include <core/base/types.h>
#include <core/jobs/job_system.h>
#include <core/json/json_value.h>

#include <string>

namespace engine::content_build {

inline constexpr const char* k_rule_shape_masks = "geometry.shape_masks";

enum class ShapeMaskState : u8 {
  NotAsked,  // no material of the container asks
  Built,
  Skipped,  // the file is there and answers this container
  Failed
};
const char* shape_mask_state_name(ShapeMaskState state) noexcept;

struct ShapeMaskResult {
  ShapeMaskState state = ShapeMaskState::NotAsked;
  std::string path;
  std::string error;
  u64 key = 0;
  u32 vertices = 0;     // of the container: a word each
  u32 points = 0;       // solved: a point the clusters and levels share is solved once an ask
  u32 triangles = 0;    // the finest level's, which the points were solved against
  u32 not_turning = 0;  // edges that are a border, shared by three triangles or more, or misturned
  u64 bytes = 0;        // of the file, built or found
  f64 build_ms = 0.0;   // reading the container, solving and writing
};

// Builds or finds the masks of the container at `container` under `ddc`.
void run_shape_mask_step(const std::string& container, const std::string& ddc,
                         jobs::JobSystem& pool, ShapeMaskResult& out);

// The step as a build line's `shape_masks` object; null for a container that asks for none, which
// a host then leaves out of its line.
JsonValue shape_masks_json(const ShapeMaskResult& result);

}  // namespace engine::content_build
