// The shape mask step (shape_mask_step.h).
#include <core/containers/vector.h>
#include <core/time/time.h>
#include <domain/content_build/shape_mask_step.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/shape_masks.h>
#include <foundation/io/vfs.h>

#include <span>

namespace engine::content_build {

namespace {

// Runs a worker takes: enough that one dense corner of a mesh does not leave the others waiting,
// few enough that each run's scratch (the size of the mesh) is made a handful of times.
constexpr u32 k_runs_per_worker = 8;

u64 file_bytes(const std::string& path) {
  io::FileInfo info;
  return io::stat_file(path, info) == io::Status::Ok ? info.size : 0;
}

}  // namespace

const char* shape_mask_state_name(ShapeMaskState state) noexcept {
  switch (state) {
    case ShapeMaskState::NotAsked: return "not_asked";
    case ShapeMaskState::Built: return "built";
    case ShapeMaskState::Skipped: return "skipped";
    case ShapeMaskState::Failed: return "failed";
  }
  return "?";
}

void run_shape_mask_step(const std::string& container, const std::string& ddc,
                         jobs::JobSystem& pool, ShapeMaskResult& out) {
  out = ShapeMaskResult{};
  const i64 start_ns = time::monotonic_ns();
  u64 container_hash = 0;
  {
    geometry::ClusterFileReader reader;
    if (!reader.open(container, nullptr, &out.error)) {
      out.state = ShapeMaskState::Failed;
      return;
    }
    if (reader.element_count(geometry::ClusterSection::MaterialShape) == 0) return;
    container_hash = reader.header_hash();
    out.vertices = static_cast<u32>(reader.element_count(geometry::ClusterSection::Vertices));
  }
  out.key = geometry::shape_mask_key(container_hash);
  out.path = geometry::shape_mask_path(ddc, out.key);
  Vector<u32> masks;
  if (io::exists(out.path) && geometry::read_shape_masks(out.path, container_hash, masks) &&
      masks.size() == out.vertices) {
    out.bytes = file_bytes(out.path);
    out.state = ShapeMaskState::Skipped;
    return;
  }

  out.state = ShapeMaskState::Failed;  // until the file is written
  geometry::ClusterFileData data;
  if (!geometry::read_cluster_file(container, data, &out.error)) return;
  geometry::ShapeMaskPlan plan;
  if (!geometry::plan_shape_masks(data, plan, out.error)) return;
  out.points = plan.points.size();
  out.triangles = plan.surface.triangle_count();
  out.not_turning = plan.edges.not_turning;
  Vector<u32> words(out.points, 0u);
  const u32 workers = pool.worker_count(jobs::Pool::Performance);
  const u32 runs = (workers == 0 ? 1u : workers) * k_runs_per_worker;
  pool.parallel_for(jobs::Pool::Performance, out.points, out.points / runs + 1u,
                    [&](u32 begin, u32 end) {
                      geometry::solve_shape_masks(
                          plan, begin, std::span<u32>(words.data() + begin, end - begin));
                    });
  geometry::gather_shape_masks(plan, std::span<const u32>(words.data(), words.size()), masks);
  const io::Status made = io::make_directories(io::parent_path(out.path));
  if (made != io::Status::Ok) {
    out.error = std::string("cannot create the shape mask directory: ") + io::status_name(made);
    return;
  }
  if (!geometry::write_shape_masks(out.path, container_hash,
                                   std::span<const u32>(masks.data(), masks.size()), &out.error))
    return;
  out.bytes = file_bytes(out.path);
  out.build_ms = static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6;
  out.state = ShapeMaskState::Built;
}

JsonValue shape_masks_json(const ShapeMaskResult& result) {
  if (result.state == ShapeMaskState::NotAsked) return JsonValue();
  JsonValue out = JsonValue::object();
  out.set("status", JsonValue(shape_mask_state_name(result.state)));
  out.set("path", JsonValue(result.path));
  out.set("key", JsonValue(result.key));
  out.set("vertices", JsonValue(result.vertices));
  out.set("bytes", JsonValue(result.bytes));
  if (result.state == ShapeMaskState::Built) {
    out.set("points", JsonValue(result.points));
    out.set("triangles", JsonValue(result.triangles));
    out.set("not_turning", JsonValue(result.not_turning));
    out.set("build_ms", JsonValue(result.build_ms));
  }
  if (!result.error.empty()) out.set("error", JsonValue(result.error));
  return out;
}

}  // namespace engine::content_build
