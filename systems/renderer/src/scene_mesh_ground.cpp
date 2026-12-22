// A scene's marked meshes as its ground (scene_mesh_ground.h; renderer.md, "A mesh that is
// ground"). The triangles are read here straight from the mesh's file, a glTF's own or a cluster
// container's level 0, which are the same ones: the finest level has every triangle of its source.
// Nothing is clustered and no cache entry is written; the load does that later, for the picture.
#include "scene_mesh_ground.h"

#include "scene_flora.h"

#include <core/math/world.h>
#include <domain/assets/gltf.h>
#include <domain/geometry/cluster_file.h>
#include <domain/scene_gen/exclusion.h>
#include <foundation/content_class/content_class.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/admission.h>

#include <algorithm>
#include <cmath>
#include <renderer_log.h>
#include <span>
#include <string_view>
#include <utility>

namespace engine::renderer {

namespace {

// One marked mesh, read: its triangles in its own frame, the box of them, and its fit.
struct GroundSource {
  Vector<Vec3> positions;
  Vector<u32> indices;
  Vec3 lo{1e30f, 1e30f, 1e30f};
  Vec3 hi{-1e30f, -1e30f, -1e30f};
  Mat4 fit = Mat4::identity();
};

void grow(GroundSource& s, Vec3 p) noexcept {
  s.lo = Vec3{std::min(s.lo.x, p.x), std::min(s.lo.y, p.y), std::min(s.lo.z, p.z)};
  s.hi = Vec3{std::max(s.hi.x, p.x), std::max(s.hi.y, p.y), std::max(s.hi.z, p.z)};
}

// Why a class refuses a mesh as ground, after what declares it.
constexpr const char* k_class_why =
    ", and ground is read before the load's view policy has decided what a class may show: only a "
    "mesh with no content class can be ground";

bool classified(const ReadClass& read) noexcept {
  return read.unreadable || !content_class::is_none(read.classes);
}

// Whether one image of a mesh read whole declares a class: the sidecar beside the file, found where
// the load's admission finds it and read by its reader (`admission_after_meshes`). An embedded
// image's class is its container's. The mesh is what names its images, so it has been read by now,
// as at the load, and a true answer refuses it before its triangles are kept.
bool image_classified(const std::string& image_dir, const std::string& uri, bool embedded,
                      std::string& why) {
  if (embedded || uri.empty()) return false;
  const content_class::Categories categories;
  const std::string path =
      io::normalize_path(image_dir.empty() ? uri : io::join_path(image_dir, uri));
  if (!classified(read_sidecar_class(path, categories))) return false;
  why = "its image \"" + uri + "\" declares a content class or one that cannot be read";
  why += k_class_why;
  return true;
}

// A container read whole is decided by the bytes that were read, not by the probe made before it
// (`declares_class`): its section 54, and then its images.
bool container_classified(const std::string& path, const geometry::ClusterFileData& data,
                          std::string& why) {
  content_class::Categories categories;
  ReadClass own;
  std::string unread;
  own.unreadable = !content_class::decode_classes(
      categories, std::span<const u8>(data.content_classes.data(), data.content_classes.size()),
      own.classes, unread);
  if (classified(own)) {
    why = "it declares a content class or one that cannot be read";
    why += k_class_why;
    return true;
  }
  // Relative to the mesh the container was built from, or beside itself when it names none.
  const std::string dir(io::parent_path(data.source_path.empty() ? path : data.source_path));
  for (u32 i = 0; i < data.image_paths.size(); ++i) {
    const bool embedded = i < data.images.size() && !data.images[i].bytes.empty();
    if (image_classified(dir, data.image_paths[i], embedded, why)) return true;
  }
  return false;
}

bool read_clusters(const std::string& path, GroundSource& out, std::string& why) {
  geometry::ClusterFileData data;
  if (!geometry::read_cluster_file(path, data, &why)) return false;
  if (container_classified(path, data, why)) return false;
  const geometry::ClusterMesh& mesh = data.mesh.mesh;
  if (!mesh.skin.empty() || !mesh.morph_channels.empty() || !data.motion_parts.empty()) {
    why = "it bends (a skin, morph targets or moving parts), and ground does not move";
    return false;
  }
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    if (data.mesh.lod[c].level != 0) continue;
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    const u32 base = out.positions.size();
    for (u32 v = 0; v < cluster.vertex_count; ++v) {
      out.positions.push_back(mesh.vertices[cluster.vertex_offset + v]);
      grow(out, out.positions.back());
    }
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      out.indices.push_back(base + (packed & 0xffu));
      out.indices.push_back(base + ((packed >> 8) & 0xffu));
      out.indices.push_back(base + ((packed >> 16) & 0xffu));
    }
  }
  return true;
}

bool read_gltf(const std::string& path, GroundSource& out, std::string& why) {
  assets::MeshData data;
  if (!assets::load_gltf(path, data, &why)) return false;
  const std::string dir(io::parent_path(path));
  for (const assets::ImageRef& image : data.images) {
    if (image_classified(dir, image.uri, !image.bytes.empty(), why)) return false;
  }
  if (!data.skins.empty() || !data.morph.empty()) {
    why = "it bends (a skin or morph targets), and ground does not move";
    return false;
  }
  out.positions = std::move(data.positions);
  out.indices = std::move(data.indices);
  // The corners the triangles name, which are the ones level 0's clusters carry.
  for (const u32 i : out.indices) {
    if (i < out.positions.size()) grow(out, out.positions[i]);
  }
  return true;
}

bool read_source(const std::string& path, const MeshFit& fit, GroundSource& out,
                 std::string& why) {
  if (is_generated_mesh(path)) {
    why = "a generator makes it, and only a glTF, GLB or .clusters file can be ground";
    return false;
  }
  if (!(io::extension(path) == ".clusters" ? read_clusters(path, out, why)
                                           : read_gltf(path, out, why)))
    return false;
  if (out.indices.empty()) {
    why = "it has no triangles";
    return false;
  }
  if (fit.active()) {
    const FitParts parts = fit_to_box(fit, out.lo, out.hi);
    out.fit = scaling(Vec3{parts.scale, parts.scale, parts.scale}) * translation(-parts.anchor);
  }
  return true;
}

// One instance of a marked mesh, placed as it is drawn (`lifted_placement`).
struct PlacedGround {
  mesh_ground::GroundMesh mesh;
  u32 scene_mesh = 0;  // of the scene's meshes
};

// Which placed mesh a refused ground is refused for. One that is refused by itself, with the
// sentence it is refused by; else the one that stands furthest from where they stand on average,
// which is what a ground too wide is made too wide by, with the whole's sentence.
u32 refused_by(std::span<const PlacedGround> placed, std::string& why) {
  for (u32 k = 0; k < placed.size(); ++k) {
    mesh_ground::MeshGround alone;
    std::string own;
    if (alone.build(std::span<const mesh_ground::GroundMesh>(&placed[k].mesh, 1),
                    mesh_ground::MeshGroundConfig{}, own))
      continue;
    why = own;
    return k;
  }
  f64 mean_x = 0.0;
  f64 mean_z = 0.0;
  for (const PlacedGround& p : placed) {
    mean_x += p.mesh.translation.x / static_cast<f64>(placed.size());
    mean_z += p.mesh.translation.z / static_cast<f64>(placed.size());
  }
  u32 furthest = 0;
  f64 most = -1.0;
  for (u32 k = 0; k < placed.size(); ++k) {
    const WorldPos at = placed[k].mesh.translation;
    const f64 reach = std::max(std::fabs(at.x - mean_x), std::fabs(at.z - mean_z));
    if (reach > most) {
      most = reach;
      furthest = k;
    }
  }
  return furthest;
}

std::string mesh_named(const SceneDesc& scene, u32 mesh) {
  return "mesh " + std::to_string(mesh) + " \"" + scene.mesh_info[mesh].name +
         "\", marked as ground";
}

// Whether a marked mesh's own class is anything but `none`, by the readers the load decides with,
// and before its triangles are read: first the sidecar beside it, which is a file of its own; then,
// for a container, its section 54, whose read opens the file for its header, its section table and
// that section and reads no geometry. A class that cannot be read is one. A generator's mesh is
// refused unopened by `read_source`, so its recipe is not read here.
bool declares_class(const std::string& path) {
  if (path.empty() || is_generated_mesh(path)) return false;
  content_class::Categories categories;
  if (classified(read_sidecar_class(path, categories))) return true;
  return io::extension(path) == ".clusters" && classified(read_container_class(path, categories));
}

// **A classified mesh is not ground** (renderer.md, "A mesh that is ground"): the ground is read
// with the scene file, before the load decides an instance's class under its view policy. This asks
// what can be asked with no geometry read, a raise and the mesh's own class: false, naming the
// first of `instances` that has one, with none of their triangles read. What only an image declares
// is found once the mesh is read, which is what names its images (`image_classified`).
bool unclassified(std::span<const SceneInstance> instances, const SceneDesc& scene,
                  const std::string& path, std::string& error) {
  // The raises first: the scene's own text says them, and no file is looked at for one.
  for (const SceneInstance& instance : instances) {
    if (instance.content_classes == 0) continue;
    error = path + ": " + mesh_named(scene, instance.mesh) +
            ": an instance of it raises its content class" + k_class_why;
    return false;
  }
  Vector<u8> asked(scene.mesh_info.size(), u8{0});
  for (const SceneInstance& instance : instances) {
    if (asked[instance.mesh] != 0) continue;
    asked[instance.mesh] = 1;
    if (!declares_class(scene.meshes[instance.mesh])) continue;
    error = path + ": " + mesh_named(scene, instance.mesh) +
            ": it declares a content class or one that cannot be read" + k_class_why;
    return false;
  }
  return true;
}

}  // namespace

FitParts fit_to_box(const MeshFit& fit, Vec3 lo, Vec3 hi) noexcept {
  const Vec3 size = hi - lo;
  const f32 longest = std::max(size.x, std::max(size.y, size.z));
  FitParts out;
  out.scale = fit.height > 0.0f ? (size.y > 0.0f ? fit.height / size.y : 1.0f)
                                : (longest > 0.0f ? fit.extent / longest : 1.0f);
  out.anchor =
      Vec3{0.5f * (lo.x + hi.x), fit.ground ? lo.y : 0.5f * (lo.y + hi.y), 0.5f * (lo.z + hi.z)};
  return out;
}

// ---- the rule between the meshes and the terrain ------------------------------------------------

// The terrain in one of its own holes is not there: the height it would have is not ground, and a
// cellar modelled in the hole is.
bool SceneGroundHeights::terrain_here(i64 x_mm, i64 z_mm) const noexcept {
  return terrain.present() &&
         (holes == nullptr ||
          !holes->excluded_mm(terrain, x_mm, z_mm, scene_gen::k_exclude_holes));
}

bool SceneGroundHeights::highest(i64 x_mm, i64 z_mm, f64& out) const noexcept {
  f64 mesh = 0.0;
  const bool on_mesh = meshes != nullptr && meshes->height(x_mm, z_mm, mesh);
  if (!terrain.present() && !on_mesh) return false;
  if (on_mesh && !terrain_here(x_mm, z_mm)) {
    out = mesh;
    return true;
  }
  const f64 ground = terrain.surface_mm(x_mm, z_mm);
  out = on_mesh && mesh > ground ? mesh : ground;
  return true;
}

bool SceneGroundHeights::under(i64 x_mm, i64 z_mm, f64 below_y, f64& out) const noexcept {
  f64 mesh = 0.0;
  const bool on_mesh = meshes != nullptr && meshes->height_below(x_mm, z_mm, below_y, mesh);
  if (!terrain.present()) {
    if (!on_mesh && (meshes == nullptr || !meshes->height(x_mm, z_mm, mesh))) return false;
    out = mesh;
    return true;
  }
  if (on_mesh && !terrain_here(x_mm, z_mm)) {
    out = mesh;
    return true;
  }
  const f64 ground = terrain.surface_mm(x_mm, z_mm);
  const bool terrain_wins = !on_mesh || (ground <= below_y && ground > mesh);
  out = terrain_wins ? ground : mesh;
  return true;
}

bool SceneGroundHeights::open_hole(i64 x_mm, i64 z_mm, f64 below_y) const noexcept {
  if (!terrain.present() || terrain_here(x_mm, z_mm)) return false;
  f64 mesh = 0.0;
  return meshes == nullptr || !meshes->height_below(x_mm, z_mm, below_y, mesh);
}

scene_gen::Ground SceneGroundHeights::view() const noexcept {
  scene_gen::Ground out;
  out.surface_fn = [](const void* context, i64 x_mm, i64 z_mm) noexcept -> f64 {
    f64 y = 0.0;
    (void)static_cast<const SceneGroundHeights*>(context)->highest(x_mm, z_mm, y);
    return y;
  };
  out.below_fn = [](const void* context, i64 x_mm, i64 z_mm, f64 below_y) noexcept -> f64 {
    f64 y = 0.0;
    (void)static_cast<const SceneGroundHeights*>(context)->under(x_mm, z_mm, below_y, y);
    return y;
  };
  out.context = this;
  return out;
}

// ---- the build, and what stands on it -----------------------------------------------------------

bool marks_ground(const SceneDesc& scene) noexcept {
  for (const SceneMeshInfo& info : scene.mesh_info) {
    if (info.ground) return true;
  }
  return false;
}

bool build_marked_ground(const std::string& path, bool unplaced, SceneDesc& scene,
                         std::string& error) {
  // The marked instances: the file's and its scatters', or one of each marked mesh.
  Vector<SceneInstance> instances;
  if (unplaced) {
    for (u32 m = 0; m < scene.mesh_info.size(); ++m) {
      if (scene.mesh_info[m].ground)
        instances.push_back(SceneInstance{m, Transform3::identity()});
    }
  } else {
    for (u32 i = 0; i < scene.authored_count; ++i) {
      const SceneInstance& instance = scene.instances[scene.authored_first + i];
      if (scene.mesh_info[instance.mesh].ground) instances.push_back(instance);
    }
  }
  if (!unclassified(std::span<const SceneInstance>(instances.data(), instances.size()), scene, path,
                    error))
    return false;
  constexpr u32 k_unread = ~0u;
  Vector<u32> source_of(scene.mesh_info.size(), k_unread);
  Vector<GroundSource> sources;
  for (const SceneInstance& instance : instances) {
    const u32 m = instance.mesh;
    if (source_of[m] != k_unread) continue;
    GroundSource source;
    std::string why;
    if (!read_source(scene.meshes[m], scene.mesh_info[m].fit, source, why)) {
      error = path + ": " + mesh_named(scene, m) + ": " + why;
      return false;
    }
    source_of[m] = sources.size();
    sources.push_back(std::move(source));
  }
  // The sources are all read: the spans below stay good.
  Vector<PlacedGround> placed;
  placed.reserve(instances.size());
  for (const SceneInstance& instance : instances) {
    const GroundSource& source = sources[source_of[instance.mesh]];
    PlacedGround p;
    p.scene_mesh = instance.mesh;
    p.mesh.positions = std::span<const Vec3>(source.positions.data(), source.positions.size());
    p.mesh.indices = std::span<const u32>(source.indices.data(), source.indices.size());
    Mat4 linear = Mat4::identity();
    lifted_placement(instance, source.fit, linear, p.mesh.translation);
    p.mesh.linear = Mat3(linear.c[0].xyz(), linear.c[1].xyz(), linear.c[2].xyz());
    placed.push_back(p);
  }
  Vector<mesh_ground::GroundMesh> meshes;
  meshes.reserve(placed.size());
  for (const PlacedGround& p : placed)
    meshes.push_back(p.mesh);
  std::string why;
  if (!scene.marked_ground.build(
          std::span<const mesh_ground::GroundMesh>(meshes.data(), meshes.size()),
          mesh_ground::MeshGroundConfig{}, why)) {
    const u32 k = refused_by(std::span<const PlacedGround>(placed.data(), placed.size()), why);
    error = path + ": " + mesh_named(scene, placed[k].scene_mesh) + ": " + why;
    return false;
  }
  ENGINE_LOG_INFO(log_renderer, "marked meshes are ground", log::field("meshes", sources.size()),
                  log::field("instances", placed.size()),
                  log::field("triangles", scene.marked_ground.triangles()),
                  log::field("upright", scene.marked_ground.upright()),
                  log::field("bytes", scene.marked_ground.bytes()));
  return true;
}

bool stand_on_marked_ground(const scene::Scene& file, const std::string& path,
                            const SceneGroundHeights& ground, SceneDesc& scene,
                            std::string& error) {
  const auto height = [&](WorldPos at, f64& y) {
    return ground.highest(scene_gen::nearest_mm(at.x), scene_gen::nearest_mm(at.z), y);
  };
  // The run is the file's instances in its order, then each scatter's `count` in turn.
  u32 at = scene.authored_first;
  for (u32 i = 0; i < file.instances.size(); ++i, ++at) {
    const scene::Instance& entry = file.instances[i];
    if (!entry.ground || scene.mesh_info[entry.mesh].ground) continue;
    f64 y = 0.0;
    if (!height(entry.translation, y)) {
      error = path + ": instance " + std::to_string(i) +
              " stands on the ground, and no mesh marked as ground is under it";
      return false;
    }
    scene.instances[at].origin.y = entry.translation.y + y;
  }
  for (u32 s = 0; s < file.scatters.size(); ++s) {
    const scene::Scatter& scatter = file.scatters[s];
    for (u32 k = 0; k < scatter.count; ++k, ++at) {
      if (!scatter.ground || scene.mesh_info[scatter.mesh].ground) continue;
      SceneInstance& instance = scene.instances[at];
      f64 y = 0.0;
      if (!height(instance.origin, y)) {
        error = path + ": scatter " + std::to_string(s) + " puts instance " + std::to_string(k) +
                " where no mesh marked as ground is under it";
        return false;
      }
      instance.origin.y = static_cast<f64>(scatter.y) + y;
    }
  }
  // A grounded fire or lamp was raised by the terrain's height: by the difference now, and by
  // nothing where there is no ground, as in a scene with no terrain.
  const auto raise = [&](WorldPos from, WorldPos& light) {
    const i64 x_mm = scene_gen::nearest_mm(from.x);
    const i64 z_mm = scene_gen::nearest_mm(from.z);
    f64 y = 0.0;
    if (ground.highest(x_mm, z_mm, y)) light.y += y - ground.terrain.surface_mm(x_mm, z_mm);
  };
  for (u32 i = 0; i < file.fires.size() && i < scene.fires.size(); ++i) {
    if (file.fires[i].ground) raise(file.fires[i].position, scene.fires[i].position);
  }
  for (u32 i = 0; i < file.lamps.size() && i < scene.lamps.size(); ++i) {
    if (file.lamps[i].ground) raise(file.lamps[i].position, scene.lamps[i].position);
  }
  return true;
}

}  // namespace engine::renderer
