// Trees move (docs/subsystems/renderer.md, "The flora stage"; flora.md, "Motion"; roadmap S66).
// The CPU half first — the poses a frame's wind and walker give a tree's parts, on hand-built
// part tables whose answers can be worked out — then, where the flora capability is linked, a
// generated palm drawn through the pool's flora stage: in no wind it is the rigid palm to the bit,
// in a wind it sways, and the same frames with the same walker draw the same bytes.
#if ENGINE_RENDERER_TESTS_FLORA
#include "test_device.h"

#include <domain/flora/flora.h>
#endif
#if ENGINE_RENDERER_TESTS_FLORA_TERRAIN
#include <core/jobs/job_system.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_rings.h>
#include <systems/renderer/terrain_time.h>
#endif
#include <domain/geometry/flora_species.h>
#include <domain/gfx/device.h>
#include <domain/gfx/flora_motion.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

using geometry::ClusterFileMotionPart;
using geometry::ClusterFileStructuralPart;

ClusterFileMotionPart make_part(Vec3 pivot, Vec3 direction, f32 length, u32 parent) {
  ClusterFileMotionPart p;
  p.pivot = pivot;
  p.direction = normalize(direction);
  p.length = length;
  p.parent = parent;
  return p;
}

// A palm-like tree: a 6 m trunk standing on +y, and eight 3 m fronds from its top, drooping a
// little, at eighths of a turn.
Vector<ClusterFileMotionPart> palm_parts() {
  Vector<ClusterFileMotionPart> parts;
  parts.push_back(make_part(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}, 6.0f, geometry::k_motion_no_parent));
  for (u32 k = 0; k < 8; ++k) {
    const f32 a = 0.785398163f * static_cast<f32>(k);
    parts.push_back(
        make_part(Vec3{0.0f, 6.0f, 0.0f}, Vec3{std::cos(a), -0.2f, std::sin(a)}, 3.0f, 0));
  }
  return parts;
}

FloraMesh mesh_of(const Vector<ClusterFileMotionPart>& parts,
                  const Vector<ClusterFileStructuralPart>& structure, const char* species) {
  FloraMesh mesh;
  REQUIRE(flora_mesh(std::span<const ClusterFileMotionPart>(parts.data(), parts.size()),
                     std::span<const ClusterFileStructuralPart>(structure.data(), structure.size()),
                     species, mesh));
  return mesh;
}

// Where a point of part `p` at bend weight `w` goes under `poses` (the stage's CPU mirror).
Vec3 bent(const Vector<gfx::FloraPartPose>& poses, const FloraMesh& mesh, u32 p, f32 w) {
  const ClusterFileMotionPart& part = mesh.parts[p];
  const Vec3 rest = part.pivot + part.direction * (part.length * w);
  Vec3 out_p;
  Vec3 out_n;
  gfx::flora_bend(poses[p], w, rest, Vec3{0.0f, 1.0f, 0.0f}, out_p, out_n);
  return out_p;
}

void pose(const FloraMesh& mesh, const FloraWind& wind, f64 t, const FloraPush& push, u32 ticks,
          Vector<FloraPartState>& state, Vector<gfx::FloraPartPose>& poses) {
  flora_part_poses(mesh, wind, t, 7u, push, ticks,
                   std::span<FloraPartState>(state.data(), state.size()),
                   std::span<gfx::FloraPartPose>(poses.data(), poses.size()));
}

// The distance from `p` to the capsule's axis segment.
f32 capsule_distance(const FloraPush& push, Vec3 p) {
  const Vec3 a = push.feet + Vec3{0.0f, push.radius, 0.0f};
  const Vec3 b = push.feet + Vec3{0.0f, push.height - push.radius, 0.0f};
  const Vec3 ab = b - a;
  f32 t = dot(p - a, ab) / dot(ab, ab);
  t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
  return length(p - (a + ab * t));
}

}  // namespace

TEST_CASE("flora motion: every catalogued species has explicit compliance; unknown is rejected") {
  const auto parts = palm_parts();
  for (const auto& info : geometry::k_flora_species) {
    CAPTURE(info.name);
    FloraMesh mesh;
    // A species that never moves (the cover's mats) is no tree: refused, and drawn rigid silently.
    if (info.motion == geometry::FloraMotionKind::none) {
      CHECK_FALSE(flora_mesh({parts.data(), parts.size()}, {}, info.name, mesh));
      continue;
    }
    REQUIRE(flora_mesh({parts.data(), parts.size()}, {}, info.name, mesh));
    CHECK(flora_stiffness(info.name).leaf == info.compliance[3]);
    // R95: the field kind is the catalogue's, with its leaf compliance; the trees are posed by
    // parts.
    CHECK(mesh.field == (info.motion == geometry::FloraMotionKind::field));
    if (mesh.field) CHECK(mesh.field_compliance == info.compliance[3]);
  }
  // The sward is grass posed as a field, cast into the nearest cascade at rest and never traced;
  // every tree keeps the defaults.
  const geometry::FloraSpeciesInfo* sward = geometry::flora_species_info("sward");
  REQUIRE(sward != nullptr);
  CHECK(sward->motion == geometry::FloraMotionKind::field);
  CHECK_FALSE(sward->casters.traced);
  CHECK(sward->casters.cascades == 1);
  CHECK(sward->casters.rest_pose);
  const auto* ivy = geometry::flora_species_info("ivy");
  REQUIRE(ivy != nullptr);
  CHECK(ivy->motion == geometry::FloraMotionKind::parts);
  CHECK(ivy->casters.traced);
  CHECK(ivy->casters.cascades == geometry::k_flora_all_cascades);
  CHECK_FALSE(ivy->casters.rest_pose);
  CHECK(ivy->compliance[1] == doctest::Approx(2.8f * flora_stiffness("oak").limb));
  const geometry::FloraSpeciesInfo* maple = geometry::flora_species_info("maple");
  REQUIRE(maple != nullptr);
  CHECK(maple->motion == geometry::FloraMotionKind::parts);
  CHECK(maple->casters.traced);
  CHECK(maple->casters.cascades == geometry::k_flora_all_cascades);
  CHECK_FALSE(maple->casters.rest_pose);
  FloraMesh mesh;
  CHECK_FALSE(flora_mesh({parts.data(), parts.size()}, {}, "missing_profile", mesh));
}

TEST_CASE("flora motion: no wind and no walker leave every part at rest") {
  const Vector<ClusterFileMotionPart> parts = palm_parts();
  const FloraMesh mesh = mesh_of(parts, {}, "date_palm");
  Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
  Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
  for (const f64 t : {0.0, 3.25, 1000.0}) {
    pose(mesh, FloraWind{Vec3{1.0f, 0.0f, 0.0f}, 0.0f}, t, FloraPush{}, 1, state, poses);
    for (const gfx::FloraPartPose& p : poses) {
      CHECK(p.axis.w == 0.0f);  // the stage passes the vertex through
      CHECK(p.pivot_angle.w == 0.0f);
    }
  }
}

TEST_CASE("flora motion: a wind from +x bends the crown towards -x, and the trunk a little") {
  const Vector<ClusterFileMotionPart> parts = palm_parts();
  const FloraMesh mesh = mesh_of(parts, {}, "date_palm");
  Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
  Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
  const FloraWind wind{Vec3{-1.0f, 0.0f, 0.0f}, 1.0f};  // blowing from +x towards -x
  // The tips' displacement, averaged over ten seconds so the flutter's sign does not decide it.
  Vec3 tips{};
  Vec3 trunk_top{};
  u32 samples = 0;
  for (u32 k = 0; k < 40; ++k) {
    pose(mesh, wind, 0.25 * k, FloraPush{}, 1, state, poses);
    for (u32 p = 1; p < mesh.part_count(); ++p)
      tips = tips +
             (bent(poses, mesh, p, 1.0f) - (mesh.parts[p].pivot + mesh.parts[p].direction * 3.0f));
    trunk_top = trunk_top + (bent(poses, mesh, 0, 1.0f) - Vec3{0.0f, 6.0f, 0.0f});
    ++samples;
  }
  tips = tips * (1.0f / static_cast<f32>(samples * (mesh.part_count() - 1)));
  trunk_top = trunk_top * (1.0f / static_cast<f32>(samples));
  MESSAGE("a mean wind from +x: the fronds' tips moved "
          << tips.x << ", " << tips.y << ", " << tips.z << " m; the trunk's top " << trunk_top.x
          << " m");
  CHECK(tips.x < -0.1f);
  CHECK(std::fabs(tips.z) < 0.5f * std::fabs(tips.x));
  CHECK(trunk_top.x < 0.0f);
  CHECK(trunk_top.x > -0.2f);  // a slight bend: a 6 m trunk's top moves centimetres
  // A frond rides its trunk: the trunk's bend moved its pivot.
  const Vec3 pivot = gfx::flora_frame_point(poses[1], mesh.parts[1].pivot);
  CHECK(length(pivot - mesh.parts[1].pivot) > 0.0f);
}

TEST_CASE("flora motion: a load-bearing limb moves less than the twig and the leaves it carries") {
  // Trunk, a load-bearing limb, a twig on it, a leaf spray on the twig — the structural table's
  // flags and radii are what sort them.
  Vector<ClusterFileMotionPart> parts;
  parts.push_back(make_part(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}, 8.0f, geometry::k_motion_no_parent));
  parts.push_back(make_part(Vec3{0.0f, 4.0f, 0.0f}, Vec3{0.0f, 0.5f, 1.0f}, 4.0f, 0));
  parts.push_back(make_part(Vec3{0.0f, 5.5f, 3.0f}, Vec3{0.0f, 0.3f, 1.0f}, 1.5f, 1));
  parts.push_back(make_part(Vec3{0.0f, 5.9f, 4.4f}, Vec3{0.0f, 0.0f, 1.0f}, 0.4f, 2));
  Vector<ClusterFileStructuralPart> structure;
  structure.push_back(
      ClusterFileStructuralPart{0, 0.4f, 0.2f, geometry::k_structural_load_bearing});
  structure.push_back(
      ClusterFileStructuralPart{1, 0.15f, 0.08f, geometry::k_structural_load_bearing});
  structure.push_back(ClusterFileStructuralPart{2, 0.03f, 0.01f, 0});
  structure.push_back(ClusterFileStructuralPart{3, 0.0f, 0.0f, 0});
  const FloraMesh mesh = mesh_of(parts, structure, "broadleaf");
  CHECK(mesh.compliance[1] < mesh.compliance[2]);
  CHECK(mesh.compliance[2] < mesh.compliance[3]);
  CHECK(mesh.pushable[0] == 0);
  CHECK(mesh.pushable[1] == 0);  // load-bearing: never pushed
  CHECK(mesh.pushable[2] == 1);
  CHECK(flora_part_collides(
      std::span<const ClusterFileStructuralPart>(structure.data(), structure.size()), 1));
  CHECK_FALSE(flora_part_collides(
      std::span<const ClusterFileStructuralPart>(structure.data(), structure.size()), 2));
  CHECK(flora_part_collides({}, 0));  // with no table, the trunk alone
  CHECK_FALSE(flora_part_collides({}, 1));
  // The table decides even for zero; field/none kinds never collide, even if flagged.
  const ClusterFileStructuralPart root[] = {{0, 0.0f, 0.0f, 0u}};
  CHECK_FALSE(flora_part_collides(root, 0, geometry::FloraMotionKind::parts));
  CHECK_FALSE(flora_part_collides({}, 0, geometry::FloraMotionKind::field));
  CHECK_FALSE(flora_part_collides({}, 0, geometry::FloraMotionKind::none));
  CHECK_FALSE(flora_part_collides({structure.data(), structure.size()}, 0,
                                  geometry::FloraMotionKind::field));
  CHECK_FALSE(flora_part_collides({structure.data(), structure.size()}, 0,
                                  geometry::FloraMotionKind::none));
  // A shrub's stout stem is a collider though nothing hangs from it, and is never pushed
  // (flora.md, "The shrub").
  Vector<ClusterFileStructuralPart> stout = structure;
  stout[2].flags = geometry::k_structural_collider;
  CHECK(flora_part_collides(std::span<const ClusterFileStructuralPart>(stout.data(), stout.size()),
                            2));
  CHECK(mesh_of(parts, stout, "shrub").pushable[2] == 0);
  // A twig is reached within its wood; flagged foliage (A45), as far as its leaves stand out —
  // the reach it has with no table — and its sway is its wood's either way.
  CHECK(mesh.reach[2] == doctest::Approx(0.03f));
  Vector<ClusterFileStructuralPart> leafy = structure;
  leafy[2].flags = geometry::k_structural_foliage;
  const FloraMesh brushed = mesh_of(parts, leafy, "broadleaf");
  CHECK(brushed.reach[2] == mesh_of(parts, {}, "broadleaf").reach[2]);
  CHECK(brushed.reach[2] == doctest::Approx(k_flora_leaf_reach * 1.5f));
  CHECK(brushed.compliance[2] == mesh.compliance[2]);
  CHECK(brushed.pushable[2] == 1);
  CHECK(flora_stiffness("tuft").leaf > flora_stiffness("willow").leaf);
  Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
  Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
  f32 angle[4] = {};
  for (u32 k = 0; k < 40; ++k) {
    pose(mesh, FloraWind{Vec3{1.0f, 0.0f, 0.0f}, 1.0f}, 0.25 * k, FloraPush{}, 1, state, poses);
    for (u32 p = 0; p < 4; ++p)
      angle[p] += std::fabs(poses[p].pivot_angle.w);
  }
  MESSAGE("mean bend over ten seconds: trunk " << angle[0] / 40 << ", limb " << angle[1] / 40
                                               << ", twig " << angle[2] / 40 << ", leaves "
                                               << angle[3] / 40 << " rad");
  CHECK(angle[1] < angle[2]);
  CHECK(angle[2] < angle[3]);
  CHECK(angle[0] < angle[1]);
}

TEST_CASE("flora motion: the walker pushes a frond's tip out of its capsule and lets it go") {
  // A 3 m frond at chest height along +x from a trunk at the origin, and a walker standing across
  // it 1.5 m out, the frond's axis 5 cm from the capsule's.
  Vector<ClusterFileMotionPart> parts;
  parts.push_back(make_part(Vec3{}, Vec3{0.0f, 1.0f, 0.0f}, 4.0f, geometry::k_motion_no_parent));
  parts.push_back(make_part(Vec3{0.0f, 1.3f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, 3.0f, 0));
  const FloraMesh mesh = mesh_of(parts, {}, "date_palm");
  Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
  Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
  FloraPush push;
  push.active = true;
  push.feet = Vec3{1.5f, 0.0f, 0.05f};
  const FloraWind calm{Vec3{1.0f, 0.0f, 0.0f}, 0.0f};
  // Before any tick of contact: at rest, the frond through the capsule.
  pose(mesh, calm, 0.0, push, 0, state, poses);
  CHECK(poses[1].axis.w == 0.0f);
  CHECK(capsule_distance(push, bent(poses, mesh, 1, 0.5f)) < push.radius);
  // Eased in over the ease's ticks, a tick a frame.
  f32 halfway = 0.0f;
  for (u32 k = 1; k <= k_flora_push_ease_ticks; ++k) {
    pose(mesh, calm, k / 60.0, push, 1, state, poses);
    if (k == k_flora_push_ease_ticks / 2) halfway = poses[1].pivot_angle.w;
  }
  const f32 full = poses[1].pivot_angle.w;
  f32 nearest = 1.0e9f;
  for (u32 s = 0; s <= 20; ++s)
    nearest = std::fmin(nearest, capsule_distance(push, bent(poses, mesh, 1, s / 20.0f)));
  const f32 tip = capsule_distance(push, bent(poses, mesh, 1, 1.0f));
  MESSAGE("pushed: " << full << " rad (" << halfway << " halfway through the ease); the frond's "
                     << "nearest point " << nearest << " m from the capsule's axis, its tip "
                     << tip);
  CHECK(halfway > 0.0f);
  CHECK(halfway < full);
  CHECK(nearest > push.radius);
  CHECK(tip > push.radius);
  // Away from the walker: the frond swung towards -z, the side the walker is not.
  CHECK(bent(poses, mesh, 1, 1.0f).z < -0.1f);
  // The trunk is never pushed.
  CHECK(poses[0].axis.w == 0.0f);
  // The walker leaves; the frond eases back to rest and is passed through again.
  push.active = false;
  for (u32 k = 0; k <= k_flora_push_ease_ticks; ++k)
    pose(mesh, calm, 1.0 + k / 60.0, push, 1, state, poses);
  CHECK(poses[1].axis.w == 0.0f);
  CHECK(state[1].ease == 0.0f);
}

TEST_CASE("flora motion: parentless sward blades bend at contact and recover with fixed roots") {
  Vector<ClusterFileMotionPart> parts;
  parts.push_back(make_part({.1f, 0, 0}, {0, 1, 0}, .5f, geometry::k_motion_no_parent));
  parts.push_back(make_part({2, 0, 0}, {0, 1, 0}, .5f, geometry::k_motion_no_parent));
  Vector<ClusterFileStructuralPart> structure(2, ClusterFileStructuralPart{});
  const FloraMesh mesh = mesh_of(parts, structure, "sward");
  REQUIRE(mesh.pushable[0] != 0);
  Vector<FloraPartState> state(2, FloraPartState{});
  Vector<gfx::FloraPartPose> poses(2, gfx::FloraPartPose{});
  FloraPush push;
  push.active = true;
  const FloraWind calm{{1, 0, 0}, 0};
  for (u32 k = 1; k <= k_flora_push_ease_ticks; ++k)
    pose(mesh, calm, k / 60.0, push, 1, state, poses);
  CHECK(poses[0].pivot_angle.w > 0);
  CHECK(bent(poses, mesh, 0, 1).x > .1f);
  CHECK(bent(poses, mesh, 0, 0).x == .1f);
  CHECK(bent(poses, mesh, 0, 0).y == 0);
  CHECK(poses[1].axis.w == 0);
  push.active = false;
  pose(mesh, calm, 1, push, 1, state, poses);
  CHECK(state[0].ease > 0);  // brief recovery, not persistent walked-track history
  for (u32 k = 0; k < k_flora_push_ease_ticks; ++k)
    pose(mesh, calm, 1 + k / 60.0, push, 1, state, poses);
  CHECK(state[0].ease == 0);
  CHECK(poses[0].axis.w == 0);
  const FloraMesh palm = mesh_of(parts, structure, "date_palm");
  CHECK(palm.pushable[0] == 0);  // tree-root policy is unchanged
}

TEST_CASE("flora motion: the same inputs give the same poses, bit for bit") {
  const Vector<ClusterFileMotionPart> parts = palm_parts();
  const FloraMesh mesh = mesh_of(parts, {}, "date_palm");
  auto run = [&](Vector<gfx::FloraPartPose>& out) {
    Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
    out.resize(mesh.part_count(), gfx::FloraPartPose{});
    FloraPush push;
    push.height = 7.0f;  // a capsule tall enough to reach the crown
    for (u32 k = 0; k < 90; ++k) {
      push.active = k > 10 && k < 60;
      push.feet = Vec3{-3.0f + 0.1f * static_cast<f32>(k), 0.0f, 0.4f};
      pose(mesh, FloraWind{Vec3{0.0f, 0.0f, 1.0f}, 1.3f}, k / 60.0, push, 1, state, out);
    }
  };
  Vector<gfx::FloraPartPose> a;
  Vector<gfx::FloraPartPose> b;
  run(a);
  run(b);
  CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(gfx::FloraPartPose)) == 0);
}

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
};

// A small palm whose crown comes down to a walker's reach: a young palm with a heavy skirt, so a
// debug build solves and clusters it in a moment.
constexpr const char* k_palm =
    R"({"species":"date_palm","palm":{"seed":4,"height_m":3.5,"frond_count":10,)"
    R"("leaflet_count":12,"dead_skirt_fronds":3,"triangle_budget":9000}})";

bool load_palm(const test::TempDir& tmp, SceneData& data, std::string& error) {
  const std::string path = tmp.file("young.flora.json");
  {
    std::ofstream f(path, std::ios::binary);
    f << k_palm;
  }
  SceneDesc desc;
  desc.meshes.push_back(path);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  return load_scene(desc, data, error);
}

// One frame of the palm at frame index `index`, from 9 m off, its colour and ids.
struct Shot {
  Vector<u8> color;
  Vector<u32> ids;
  GpuScene::FloraStats stats;
};

bool draw(Gpu& gpu, const SceneData& data, const RenderSettings& settings,
          std::span<const FrameFlora> frames, Shot& out, std::string& error) {
  ResolvedSettings resolved;
  resolve_settings(settings, gpu.device.features(), &data, resolved);
  GpuScene scene;
  if (!scene.create(gpu.device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 320;
  rd.height = 320;
  if (!renderer.create(gpu.device, scene, resolved, rd, &error)) return false;
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame shot;
  for (u32 f = 0; f < frames.size(); ++f) {
    FrameDesc frame;
    frame.camera.position = WorldPos{0.0, 2.0, 9.0};
    frame.camera.target = WorldPos{0.0, 2.0, 0.0};
    frame.frame_index = 60 + f;
    frame.flora = frames[f];
    if (!renderer.render_offscreen(frame, &error)) return false;
    if (f + 1 == frames.size() && !renderer.capture(frame, channels, shot, &error)) return false;
  }
  out.color = std::move(shot.color);
  out.ids = std::move(shot.ids);
  out.stats = scene.flora_stats();
  renderer.destroy();
  scene.destroy();
  return true;
}

template <typename T>
bool same(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

u32 differing(const Vector<u8>& a, const Vector<u8>& b) {
  u32 n = 0;
  for (u32 i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
    n += std::memcmp(a.data() + i, b.data() + i, 4) != 0 ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("flora motion: a palm in no wind draws the rigid palm to the bit; in a wind it sways") {
  const test::TempDir tmp("renderer_flora_motion");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  REQUIRE(data.sources.size() == 1);
  REQUIRE(data.sources[0].has_motion());
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  // The traced shadows build a rigid instance's structures from the float positions and a deformed
  // one's from the pool, which is the 16-bit grid's: a different surface by a grid step, so the
  // comparison is drawn under the maps, which rasterize the grid on both paths.
  settings.shadows = ShadowMode::Cascaded;

  // The rigid palm, padded as the swaying one is so both cut the same DAG (the padding is the one
  // thing besides the stage the flora path changes about an instance).
  FloraMesh tree;
  REQUIRE(flora_mesh(
      std::span<const geometry::ClusterFileMotionPart>(data.sources[0].motion_parts.data(),
                                                       data.sources[0].motion_parts.size()),
      std::span<const geometry::ClusterFileStructuralPart>(data.sources[0].structural_parts.data(),
                                                           data.sources[0].structural_parts.size()),
      data.sources[0].species, tree));
  const f32 padding = flora_bounds_padding(
      tree, std::span<const Vec3>(data.lod.mesh.vertices.data(), data.lod.mesh.vertices.size()),
      std::span<const geometry::ClusterFileMotionVertex>(data.sources[0].motion_vertices.data(),
                                                         data.sources[0].motion_vertices.size()));
  MESSAGE("the young palm: " << tree.part_count() << " parts, its spheres padded " << padding
                             << " m for the sway");
  CHECK(padding > 0.0f);
  data.instances[0].bounds_padding = padding;  // the swaying one takes the same, the larger of two
  RenderSettings off = settings;
  off.flora_motion = false;
  FrameFlora calm;
  calm.wind_set = true;
  calm.wind_strength = 0.0f;
  Shot rest;
  REQUIRE_MESSAGE(draw(gpu, data, off, std::span<const FrameFlora>(&calm, 1), rest, error), error);
  Shot still;
  REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&calm, 1), still, error),
                  error);
  CHECK(still.stats.instances == 1);
  CHECK(still.stats.parts == tree.part_count());
  // The visibility is the rigid palm's to the bit: every pixel names the same triangle at the same
  // depth (the ids carry both), and the pool holds the rest pose bit for bit (gfx's flora stage
  // test). The colour may not be, by a level on a pixel or two: the pool's floats are the pool
  // pass's dequantization of the grid and the rigid path's are the resolve's own, two compilations
  // of `load_quantized_position` whose multiply-add the driver rounds differently in the last bit
  // (E25's note in deform.slang), and the resolve reconstructs the surface point from them.
  const u32 off_by = differing(rest.color, still.color);
  u32 worst = 0;
  for (u32 i = 0; i < rest.color.size() && i < still.color.size(); ++i) {
    const u32 d = rest.color[i] > still.color[i] ? rest.color[i] - still.color[i]
                                                 : still.color[i] - rest.color[i];
    worst = d > worst ? d : worst;
  }
  MESSAGE("a calm palm against the rigid one: ids identical: "
          << same(rest.ids, still.ids) << "; " << off_by << " of " << rest.color.size() / 4
          << " pixels differ, by at most " << worst << " of 255");
  CHECK(same(rest.ids, still.ids));
  CHECK(off_by <= 4);
  CHECK(worst <= 1);
  // In a wind from +x it sways: the same frame twice is the same bytes, and not the rest pose's.
  FrameFlora windy;
  windy.wind_set = true;
  windy.wind_to = Vec2{-1.0f, 0.0f};
  windy.wind_strength = 1.5f;
  Shot a;
  Shot b;
  REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&windy, 1), a, error),
                  error);
  REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&windy, 1), b, error),
                  error);
  const u32 moved = differing(rest.color, a.color);
  MESSAGE("in a wind of 1.5 from +x: " << moved << " of " << rest.color.size() / 4
                                       << " pixels differ from the rest pose");
  CHECK(moved > 200);
  CHECK(same(a.color, b.color));
  CHECK(same(a.ids, b.ids));
}

TEST_CASE("flora motion: a walker through the crown is replayed to the same bytes") {
  const test::TempDir tmp("renderer_flora_push");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Cascaded;
  // A recorded walk: thirty frames from 1.5 m east of the trunk to the west, under the crown, in a
  // light wind, a capsule as tall as the palm so it reaches the fronds whatever their height.
  Vector<FrameFlora> walk;
  for (u32 f = 0; f < 30; ++f) {
    FrameFlora frame;
    frame.wind_set = true;
    frame.wind_to = Vec2{0.0f, 1.0f};
    frame.wind_strength = 0.5f;
    frame.walker = true;
    frame.walker_feet = WorldPos{1.5 - 0.05 * f, 0.0, 0.6};
    frame.walker_height = 3.5f;
    walk.push_back(frame);
  }
  Shot live;
  Shot replay;
  REQUIRE_MESSAGE(
      draw(gpu, data, settings, std::span<const FrameFlora>(walk.data(), walk.size()), live, error),
      error);
  REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(walk.data(), walk.size()),
                       replay, error),
                  error);
  MESSAGE("the walk bent " << live.stats.pushed_parts << " of " << live.stats.parts
                           << " parts aside by its last frame");
  CHECK(live.stats.pushed_parts > 0);
  CHECK(same(live.color, replay.color));
  CHECK(same(live.ids, replay.ids));
}

// **A calm palm under traced shadows draws the rigid palm** (R181, 2026-11-18): the cases above
// draw under the maps. On batch 67's main the grove's trees drew torn or not at all with the sway
// on — with no wind too, so the pool was never filled — and differently from one run of one binary
// to the next, under `--raster hw` and `--raster rt` alike: T165 had folded the hardware runs' pool
// arguments on the GPU (renderer.md, "The pool's arguments"). This palm under traced shadows found
// it, 23,001 of 102,400 pixels named differently from the rigid palm's 3,776, where the same palm
// under the maps above passed. Padded as the swaying one is, so both cut the same DAG; with no
// wind every part is at rest and every pixel names the same triangle at the same depth.
TEST_CASE("flora motion: a calm palm under traced shadows draws the rigid palm's ids") {
  const test::TempDir tmp("renderer_flora_rt");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  REQUIRE(data.sources.size() == 1);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().ray_query || !gpu.device.features().acceleration_structure) {
    MESSAGE("skipped: " << gpu.device.adapter().name << " traces no rays");
    return;
  }
  FloraMesh tree;
  REQUIRE(flora_mesh(
      std::span<const geometry::ClusterFileMotionPart>(data.sources[0].motion_parts.data(),
                                                       data.sources[0].motion_parts.size()),
      std::span<const geometry::ClusterFileStructuralPart>(data.sources[0].structural_parts.data(),
                                                           data.sources[0].structural_parts.size()),
      data.sources[0].species, tree));
  data.instances[0].bounds_padding = flora_bounds_padding(
      tree, std::span<const Vec3>(data.lod.mesh.vertices.data(), data.lod.mesh.vertices.size()),
      std::span<const geometry::ClusterFileMotionVertex>(data.sources[0].motion_vertices.data(),
                                                         data.sources[0].motion_vertices.size()));
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.raster = gpu.device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  RenderSettings off = settings;
  off.flora_motion = false;
  FrameFlora calm;
  calm.wind_set = true;
  calm.wind_strength = 0.0f;
  Shot rest;
  Shot still;
  REQUIRE_MESSAGE(draw(gpu, data, off, std::span<const FrameFlora>(&calm, 1), rest, error), error);
  REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&calm, 1), still, error),
                  error);
  CHECK(still.stats.parts == tree.part_count());
  u32 covered = 0;
  u32 differ = 0;
  for (u32 i = 0; i + 2 < rest.ids.size() && i + 2 < still.ids.size(); i += 3) {
    covered += rest.ids[i] != ~0u ? 1u : 0u;
    differ += std::memcmp(rest.ids.data() + i, still.ids.data() + i, 3 * sizeof(u32)) != 0;
  }
  MESSAGE("under traced shadows: " << covered << " pixels of the rigid palm, " << differ
                                   << " named differently with the sway on and no wind");
  CHECK(covered > 1000);
  CHECK(same(rest.ids, still.ids));
}

// **A palm in a storm** (W154; flora.md, "Motion in a storm"). At force 12 (33 m/s, a strength of
// 6.6) the sway goes far past the 10 m/s it was held at, and the padding the cull adds to the
// palm's spheres is the storm's: occlusion culling changes no pixel of the storm's picture (the
// padded spheres hold the bent fronds), the storm is not the 10 m/s picture, and a second run is
// the same bytes. Under the maps, so both tiers draw it; with traced shadows too where the device
// traces, which cast from the deformed cut the frame built.
TEST_CASE("flora motion: a palm at force 12 is culled by spheres that hold it") {
  const test::TempDir tmp("renderer_flora_storm");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  REQUIRE(data.sources.size() == 1);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  FrameFlora gale;
  gale.wind_set = true;
  gale.wind_to = Vec2{0.0f, -1.0f};  // towards the camera's left-right plane: the crown streams
  gale.wind_strength = 2.0f;
  FrameFlora storm = gale;
  storm.wind_strength = 6.6f;
  const bool traces =
      gpu.device.features().ray_query && gpu.device.features().acceleration_structure;
  for (const ShadowMode shadows : {ShadowMode::Cascaded, ShadowMode::RayTraced}) {
    if (shadows == ShadowMode::RayTraced && !traces) {
      MESSAGE("traced shadows skipped: " << gpu.device.adapter().name << " traces no rays");
      continue;
    }
    CAPTURE(static_cast<int>(shadows));
    RenderSettings settings;
    settings.shadows = shadows;
    RenderSettings open = settings;
    open.occlusion = false;
    open.cone = false;
    Shot ten;
    Shot a;
    Shot b;
    Shot unculled;
    REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&gale, 1), ten, error),
                    error);
    REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&storm, 1), a, error),
                    error);
    REQUIRE_MESSAGE(draw(gpu, data, settings, std::span<const FrameFlora>(&storm, 1), b, error),
                    error);
    REQUIRE_MESSAGE(draw(gpu, data, open, std::span<const FrameFlora>(&storm, 1), unculled, error),
                    error);
    u32 covered = 0;
    u32 culled = 0;
    for (u32 i = 0; i + 2 < a.ids.size() && i + 2 < unculled.ids.size(); i += 3) {
      covered += unculled.ids[i] != ~0u ? 1u : 0u;
      culled += std::memcmp(a.ids.data() + i, unculled.ids.data() + i, 3 * sizeof(u32)) != 0;
    }
    const u32 moved = differing(ten.color, a.color);
    MESSAGE("force 12: " << covered << " pixels of palm, " << culled
                         << " named differently with occlusion and cones on; " << moved
                         << " pixels differ from the 10 m/s picture");
    CHECK(covered > 1000);
    CHECK(culled == 0);
    CHECK(moved > 500);
    CHECK(same(a.color, b.color));
    CHECK(same(a.ids, b.ids));
  }
}

// **The padding follows the wind** (W154-2; renderer.md, "What a storm costs"). Three palms, a
// wind that goes calm, a mean day, a strong breeze past a gale's law (rung 2) and force 12 (rung
// 4), and the ladder's walk held to one record a frame so each step is spread over three frames
// with the sway held at the rung below until the last record is written. Every frame's ids with
// occlusion and cones on are the same as with them off: culling never changes the picture, at a
// rung or across a step. At calm every record carries main's padding.
namespace {

struct PaddingRecords {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit PaddingRecords(const char* value) {
    tunable = tunables::find("renderer.flora.padding_records");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~PaddingRecords() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Sequence {
  Vector<Vector<u32>> ids;
  Vector<GpuScene::FloraStats> stats;
  Vector<f32> padding;  // the first palm's record, each frame
};

bool draw_sequence(Gpu& gpu, const SceneData& data, const RenderSettings& settings,
                   std::span<const FrameFlora> frames, Sequence& out, std::string& error) {
  ResolvedSettings resolved;
  resolve_settings(settings, gpu.device.features(), &data, resolved);
  GpuScene scene;
  if (!scene.create(gpu.device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 320;
  rd.height = 320;
  if (!renderer.create(gpu.device, scene, resolved, rd, &error)) return false;
  CaptureChannels channels;
  channels.ids = true;
  for (u32 f = 0; f < frames.size(); ++f) {
    FrameDesc frame;
    frame.camera.position = WorldPos{2.6, 2.0, 11.0};
    frame.camera.target = WorldPos{2.6, 2.0, 0.0};
    frame.frame_index = 60 + f;
    frame.world_time_s = static_cast<f64>(frame.frame_index) / 60.0;
    frame.flora = frames[f];
    CapturedFrame shot;
    if (!renderer.render_offscreen(frame, &error)) return false;
    if (!renderer.capture(frame, channels, shot, &error)) return false;
    out.ids.push_back(std::move(shot.ids));
    out.stats.push_back(scene.flora_stats());
    const gfx::InstanceDesc* record = scene.instance_record(0);
    out.padding.push_back(record != nullptr ? record->bounds_padding : -1.0f);
  }
  renderer.destroy();
  scene.destroy();
  return true;
}

}  // namespace

TEST_CASE("flora motion: three palms' padding follows the wind, culled as drawn at every rung") {
  const test::TempDir tmp("renderer_flora_ladder");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  REQUIRE(data.sources.size() == 1);
  REQUIRE(data.instances.size() == 1);
  // Two more palms along +x (the camera stands before the middle one), each with its own pairs.
  for (const f32 x : {2.6f, 5.2f}) {
    gfx::InstanceDesc other = data.instances[0];
    Mat4 world = Mat4::identity();
    world.c[3] = Vec4{x, 0.0f, 0.0f, 1.0f};
    gfx::set_instance_transform(other, world);
    other.first_pair = data.pair_count;
    data.pair_count += data.parts[0].cluster_count;
    data.instances.push_back(other);
    if (!data.instance_joints.empty()) data.instance_joints.push_back(0u);
  }
  update_scene_bounds(data);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  FloraMesh tree;
  REQUIRE(flora_mesh(
      std::span<const geometry::ClusterFileMotionPart>(data.sources[0].motion_parts.data(),
                                                       data.sources[0].motion_parts.size()),
      std::span<const geometry::ClusterFileStructuralPart>(data.sources[0].structural_parts.data(),
                                                           data.sources[0].structural_parts.size()),
      data.sources[0].species, tree));
  const f32 calm = flora_padding_at_load(
      tree, std::span<const Vec3>(data.lod.mesh.vertices.data(), data.lod.mesh.vertices.size()),
      std::span<const geometry::ClusterFileMotionVertex>(data.sources[0].motion_vertices.data(),
                                                         data.sources[0].motion_vertices.size()),
      k_flora_calm_load);
  const PaddingRecords one("1");
  Vector<FrameFlora> frames;
  for (const f32 s : {0.0f, 1.0f, 3.0f, 3.0f, 3.0f, 6.6f, 6.6f, 6.6f}) {
    FrameFlora f;
    f.wind_set = true;
    f.wind_to = Vec2{0.0f, -1.0f};
    f.wind_strength = s;
    frames.push_back(f);
  }
  const bool traces =
      gpu.device.features().ray_query && gpu.device.features().acceleration_structure;
  for (const ShadowMode shadows : {ShadowMode::Cascaded, ShadowMode::RayTraced}) {
    if (shadows == ShadowMode::RayTraced && !traces) {
      MESSAGE("traced shadows skipped: " << gpu.device.adapter().name << " traces no rays");
      continue;
    }
    CAPTURE(static_cast<int>(shadows));
    RenderSettings settings;
    settings.shadows = shadows;
    RenderSettings open = settings;
    open.occlusion = false;
    open.cone = false;
    Sequence culled;
    Sequence unculled;
    REQUIRE_MESSAGE(
        draw_sequence(gpu, data, settings,
                      std::span<const FrameFlora>(frames.data(), frames.size()), culled, error),
        error);
    REQUIRE_MESSAGE(
        draw_sequence(gpu, data, open, std::span<const FrameFlora>(frames.data(), frames.size()),
                      unculled, error),
        error);
    REQUIRE(culled.ids.size() == frames.size());
    for (u32 f = 0; f < frames.size(); ++f) {
      CAPTURE(f);
      u32 covered = 0;
      u32 differ = 0;
      const Vector<u32>& a = culled.ids[f];
      const Vector<u32>& b = unculled.ids[f];
      for (u32 i = 0; i + 2 < a.size() && i + 2 < b.size(); i += 3) {
        covered += b[i] != ~0u ? 1u : 0u;
        differ += std::memcmp(a.data() + i, b.data() + i, 3 * sizeof(u32)) != 0;
      }
      const GpuScene::FloraStats& st = culled.stats[f];
      MESSAGE("frame " << f << " strength " << frames[f].wind_strength << ": rung "
                       << st.padding_rung << " (load " << st.padding_load << "), padding "
                       << culled.padding[f] << " m; " << covered << " pixels of palm, " << differ
                       << " named differently with occlusion and cones on");
      CHECK(covered > 1000);
      CHECK(differ == 0);
    }
    // At calm and a mean day every record is main's padding; the steps are each spread over the
    // three records, the hold rising only on the frame the last is written. A frame and its
    // capture are two recorded frames here, so each step's walk ends on the frame after its first:
    // on that first frame the first palm's record is the new rung's while the hold is the old.
    CHECK(culled.padding[0] == calm);
    CHECK(culled.padding[1] == calm);
    CHECK(culled.stats[1].padding_rung == 0u);
    CHECK(culled.stats[2].padding_rung == 0u);  // the walk is not done: held at main's
    CHECK(culled.padding[2] > calm);
    CHECK(culled.stats[3].padding_rung == 2u);
    CHECK(culled.stats[5].padding_rung == 2u);  // held at rung 2 while rung 4's walk runs
    CHECK(culled.padding[5] > culled.padding[4]);
    CHECK(culled.stats[6].padding_rung == 4u);
    CHECK(culled.stats[7].padding_steps == 2u);
    CHECK(culled.stats[7].padding_writes == 6u);
    CHECK(culled.stats[7].padding_walk_frames == 6u);
    CHECK(culled.padding[7] > calm * 4.0f);
  }
}

// **A storm's padding culls; the cut is the calm one** (R206; renderer.md, "What a gale builds").
// Three palms whole in view, calm and then force 12 (the ladder's rung 4, its records padded four
// to five times): the records' padding rises, the palms sway, and the cut — the visible pairs, read
// back and compared as sorted sets (R206-L1), and under traced shadows the count of cluster
// structures the chain builds for them — is the calm frame's to the pair. The calm frames are the
// same ids word for word and the same pairs with the switch either way (R206-L2): a calm session
// hands the cull no table. Before R206 the LOD spheres took the whole rung's padding and force 12
// drew and built a finer cut of the same palms.
namespace {

struct TunableValue {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  TunableValue(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~TunableValue() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

}  // namespace

TEST_CASE("flora motion: three palms at force 12 draw and build the calm cut") {
  const test::TempDir tmp("renderer_flora_storm_cut");
  REQUIRE(tmp.ok());
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_palm(tmp, data, error), error);
  REQUIRE(data.instances.size() == 1);
  for (const f32 x : {2.6f, 5.2f}) {
    gfx::InstanceDesc other = data.instances[0];
    Mat4 world = Mat4::identity();
    world.c[3] = Vec4{x, 0.0f, 0.0f, 1.0f};
    gfx::set_instance_transform(other, world);
    other.first_pair = data.pair_count;
    data.pair_count += data.parts[0].cluster_count;
    data.instances.push_back(other);
    if (!data.instance_joints.empty()) data.instance_joints.push_back(0u);
  }
  update_scene_bounds(data);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const bool traces =
      gpu.device.features().ray_query && gpu.device.features().acceleration_structure;
  RenderSettings settings;
  settings.shadows = traces ? ShadowMode::RayTraced : ShadowMode::Cascaded;
  settings.occlusion = false;  // the cut alone: no history of the Hi-Z between the two winds
  struct Seen {
    u32 visible = 0;
    u32 wanted = 0;
    f32 padding = 0.0f;
    Vector<u32> ids;
    Vector<u64> pairs;  // the drawn runs, `instance << 32 | cluster`, sorted
  };
  Seen calm_of[2];  // the calm frame with the switch off and on, for R206-L2
  // `renderer.flora.calm_cut` false is the cut W154-2 left (the whole rung's padding on the LOD
  // spheres): the "before" this case fails, counted beside the "after".
  for (const char* calm_cut : {"false", "true"}) {
    const std::string cut_name = calm_cut;
    CAPTURE(cut_name);
    const TunableValue cut("renderer.flora.calm_cut", calm_cut);
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 320;
    rd.height = 320;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
    VisibleCensus census;
    REQUIRE_MESSAGE(census.create(gpu.device, scene, &error), error);
    Vector<Seen> seen;
    CaptureChannels channels;
    channels.ids = true;
    const f32 winds[] = {0.0f, 0.0f, 6.6f, 6.6f, 6.6f};
    for (u32 f = 0; f < 5; ++f) {
      FrameDesc frame;
      // Far enough back that every cluster of the three palms is inside the frustum, swung or
      // not (the frustum test, which keeps the whole padding, then adds no pair to the storm's
      // cut), and near enough that the palms' cut is finer than their coarsest: at 40 m it is
      // four clusters a palm in either wind, and a padding of 9 m moves nothing.
      frame.camera.position = WorldPos{2.6, 3.0, 16.0};
      frame.camera.target = WorldPos{2.6, 3.0, 0.0};
      frame.frame_index = 60 + f;
      frame.world_time_s = static_cast<f64>(frame.frame_index) / 60.0;
      frame.flora.wind_set = true;
      frame.flora.wind_to = Vec2{0.0f, -1.0f};
      frame.flora.wind_strength = winds[f];
      CapturedFrame shot;
      Seen s;
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
      REQUIRE_MESSAGE(census.pairs(scene, renderer.stats(), s.pairs, &error), error);
      REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
      s.visible = renderer.stats().visible_pairs();
      s.wanted = renderer.stats().rt.wanted;
      const gfx::InstanceDesc* record = scene.instance_record(0);
      s.padding = record != nullptr ? record->bounds_padding : -1.0f;
      s.ids = std::move(shot.ids);
      seen.push_back(std::move(s));
    }
    census.destroy();
    renderer.destroy();
    scene.destroy();
    const Seen& calm = seen[1];
    const Seen& storm = seen[4];
    calm_of[std::strcmp(calm_cut, "true") == 0 ? 1 : 0] = calm;
    u32 moved = 0;
    for (u32 i = 0; i < calm.ids.size() && i < storm.ids.size(); ++i)
      moved += calm.ids[i] != storm.ids[i] ? 1u : 0u;
    MESSAGE("calm_cut " << cut_name << ": calm " << calm.visible << " visible pairs, "
                        << calm.wanted << " structures, padding " << calm.padding << " m; force 12 "
                        << storm.visible << " visible pairs, " << storm.wanted
                        << " structures, padding " << storm.padding << " m; " << moved
                        << " id words moved");
    CHECK(storm.padding > calm.padding * 4.0f);  // the records took the storm's rung
    CHECK(moved > 100);                          // and the palms sway in it
    CHECK(calm.visible > 0);
    CHECK(calm.pairs.size() == calm.visible);  // the read-back is the whole cut
    if (std::strcmp(calm_cut, "true") == 0) {
      CHECK(storm.visible == calm.visible);            // the cut is the calm one
      CHECK(same(storm.pairs, calm.pairs));            // to the pair
      if (traces) CHECK(storm.wanted == calm.wanted);  // and so are the chain's structures for it
    } else {
      CHECK(storm.visible > calm.visible);  // W154-2's: the rung's padding made the cut finer
      CHECK_FALSE(same(storm.pairs, calm.pairs));
      if (traces) CHECK(storm.wanted > calm.wanted);
    }
  }
  // A calm session's cut is unchanged to the bit by the switch (R206-L2).
  CHECK(same(calm_of[0].pairs, calm_of[1].pairs));
  CHECK(same(calm_of[0].ids, calm_of[1].ids));
  CHECK(calm_of[0].visible == calm_of[1].visible);
}

#if ENGINE_RENDERER_TESTS_FLORA_TERRAIN
// **No instance reads a cap past the table** (R206-H1; renderer.md, "What a gale builds"). A palm
// on the dunes with the terrain rings on: every ring slot is a mesh of its own, numbered past the
// scene's parts (`parts + slot parts + s`), and a deformed instance — a terrain level — so the
// cull's `sway_lod[mesh]` was read for each ring chunk from past its slot's region of the table,
// and for the last region past the buffer. At force 12 (the ladder above its calm rung, the table
// on) the cull now reads no cap for a mesh past `sway_lod_count`: on the CPU's mirror of its read
// every terrain level's padding is untouched, and on the device the rings' cut — the visible pairs
// of every ring chunk, sorted — is the one the table-free cull (`calm_cut` false) draws.
TEST_CASE("flora motion: a gale's LOD caps leave the terrain rings' padding whole") {
  const test::TempDir tmp("renderer_flora_storm_rings");
  REQUIRE(tmp.ok());
  const std::string palm = tmp.file("young.flora.json");
  {
    std::ofstream f(palm, std::ios::binary);
    f << k_palm;
  }
  SceneDesc desc;
  desc.meshes.push_back(palm);
  desc.meshes.push_back("");  // the terrain's own mesh
  desc.instances.push_back(SceneInstance{0, Transform3::identity()});  // the palm alone
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.terrain.enabled = true;
  desc.terrain.size = 129;
  desc.terrain.extent = 64.0f;
  desc.terrain.seed = 5;
  desc.terrain.dune_height = 2.0f;
  desc.terrain.dune_wavelength = 20.0f;
  desc.terrain.generator = TerrainGenerator::dunes;
  desc.terrain.time_s = 94'608'000.0;
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  // The desc places the palm; the terrain's identity instance goes last, as a scene file's does
  // (its materials are the GPU scene's to give it).
  REQUIRE(data.terrain_mesh < data.parts.size());
  REQUIRE(data.instances.size() == 1);
  {
    gfx::InstanceDesc ground = data.instances[0];
    ground.mesh = data.terrain_mesh;
    gfx::set_instance_transform(ground, Mat4::identity());
    ground.bounds_padding = 0.0f;
    ground.first_pair = data.pair_count;
    data.pair_count += data.parts[data.terrain_mesh].cluster_count;
    data.instances.push_back(ground);
    if (!data.instance_joints.empty()) data.instance_joints.push_back(0u);
  }
  update_scene_bounds(data);
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  settings.occlusion = false;  // the cut alone
  settings.terrain_rings = true;
  ResolvedSettings resolved;
  resolve_settings(settings, gpu.device.features(), &data, resolved);
  if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
    MESSAGE("skipped: the rings are not available on this device");
    return;
  }
  REQUIRE(resolved.terrain_rings);
  REQUIRE(resolved.terrain_levels);
  // Rings that fit inside the scene's 64 m grid, as the rings' own cases set them.
  const TunableValue inner_half("terrain.rings.inner_half_m", "6");
  const TunableValue inner_spacing("terrain.rings.inner_spacing_cm", "25");
  const TunableValue middle_half("terrain.rings.middle_half_m", "20");
  const TunableValue middle_spacing("terrain.rings.middle_spacing_cm", "50");
  jobs::JobSystem pool(jobs::JobSystemConfig{.performance_workers = 2, .pin_threads = false});
  const u32 parts = data.parts.size();
  // **Padding above zero on the rings** (R209): the rings' chunks are built from the ground half a
  // year on, and the scene's fields stand at its own time, so every ring level stands off its
  // chunks' rest heights by the dunes' travel, the padding its levels' table carries. With a still
  // field (0 m) a cap read for a ring chunk could not move its cut; with metres of it, one would.
  TerrainDesc ring_ground = data.terrain;
  ring_ground.time_s += 0.5 * 31'536'000.0;
  Vector<u64> ring_cut[2];
  u32 palm_cut[2] = {};
  f64 ring_padding[2] = {};
  for (const char* calm_cut : {"false", "true"}) {
    const std::string cut_name = calm_cut;
    CAPTURE(cut_name);
    const bool on = std::strcmp(calm_cut, "true") == 0;
    const TunableValue cut("renderer.flora.calm_cut", calm_cut);
    TerrainRingSet rings;
    REQUIRE_MESSAGE(rings.build(ring_ground, WorldPos::origin(), &pool, &error), error);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error, &rings), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 256;
    rd.height = 256;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
    VisibleCensus census;
    REQUIRE_MESSAGE(census.create(gpu.device, scene, &error), error);
    TerrainMotion motion;
    TimeLapseConfig still;
    still.rate = 0.0;
    still.wait = true;
    REQUIRE_MESSAGE(motion.start(scene, &rings, still, &pool, &error), error);
    Vector<u64> pairs;
    const f32 winds[] = {0.0f, 6.6f, 6.6f, 6.6f};
    for (u32 f = 0; f < 4; ++f) {
      FrameDesc frame;
      // Over the palm, looking down across the inner ring and out to the middle one.
      frame.camera.position = WorldPos{0.0, 9.0, 14.0};
      frame.camera.target = WorldPos{0.0, 0.0, -4.0};
      frame.frame_index = 60 + f;
      frame.world_time_s = static_cast<f64>(frame.frame_index) / 60.0;
      frame.flora.wind_set = true;
      frame.flora.wind_to = Vec2{0.0f, -1.0f};
      frame.flora.wind_strength = winds[f];
      motion.frame(1.0 / 60.0, frame.camera.position);
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    }
    REQUIRE_MESSAGE(census.pairs(scene, renderer.stats(), pairs, &error), error);
    for (u32 k = 1; k < motion.level_count(); ++k)
      ring_padding[on ? 1 : 0] =
          std::max(ring_padding[on ? 1 : 0], motion.level_stats(k).padding_m);
    // The ground the mend stands on, counted on the CPU: the deformed instances of a mesh past the
    // table, every one a ring slot, each of which the cull read before the mend from outside its
    // region of `k_joint_slots` regions of `sway_lod_count` floats.
    u32 levels = 0;
    u32 past = 0;
    u32 untouched = 0;
    f32 most_padding = 0.0f;
    for (u32 i = 0; i < scene.instance_count(); ++i) {
      const gfx::InstanceDesc* record = scene.instance_record(i);
      // A ring slot, or the scene's own grid (a terrain level of a mesh under the table).
      if (record == nullptr || record->deform == gfx::k_invalid_deform ||
          (record->mesh < parts && record->mesh != data.terrain_mesh))
        continue;
      ++levels;
      past += record->mesh >= scene.sway_lod_count() ? 1u : 0u;
      most_padding = std::max(most_padding, record->bounds_padding);
      // The cull's read for this mesh in every region a frame wrote is no cap at all — +inf past
      // the table, its "none" (3e38) under it — whatever padding the level holds (0 here: a still
      // field).
      bool whole = true;
      for (u32 slot = 0; slot < k_joint_slots; ++slot) {
        if (!scene.sway_lod_current(slot)) continue;  // no frame of this table read that region
        const f32 cap = scene.sway_lod_cap(slot, record->mesh);
        whole = whole && cap >= 3.0e38f && !(cap * record->scale_max < record->bounds_padding);
      }
      untouched += whole ? 1u : 0u;
    }
    const gfx::InstanceDesc* tree = scene.instance_record(0);
    const bool table = scene.sway_lod_address(0) != 0;
    u32 current = 0;
    for (u32 slot = 0; slot < k_joint_slots; ++slot)
      current += scene.sway_lod_current(slot) ? 1u : 0u;
    for (const u64 p : pairs) {
      const gfx::InstanceDesc* record = scene.instance_record(static_cast<u32>(p >> 32));
      if (record != nullptr && record->mesh >= parts) ring_cut[on ? 1 : 0].push_back(p);
      if (record != nullptr && record->mesh < parts) ++palm_cut[on ? 1 : 0];
    }
    MESSAGE("calm_cut " << cut_name << ": " << levels << " terrain levels, " << past
                        << " of them past the table's " << scene.sway_lod_count()
                        << " floats a region; padding up to " << most_padding
                        << " m on the records, " << ring_padding[on ? 1 : 0]
                        << " m on the ring levels; " << ring_cut[on ? 1 : 0].size()
                        << " ring pairs and " << palm_cut[on ? 1 : 0]
                        << " palm pairs in the cut; the palm's padding "
                        << (tree != nullptr ? tree->bounds_padding : -1.0f) << " m");
    CHECK(levels > 0);
    CHECK(past > 0);     // the mend's ground: before it, every one of these read past its region
    CHECK(table == on);  // force 12 stood the ladder above calm: the table is handed to the cull
    CHECK((current > 0) == on);  // and the frames that read it wrote their regions
    CHECK(untouched == levels);  // and no ring slot takes a cap from it
    census.destroy();
    motion.finish();
    renderer.destroy();
    scene.destroy();
  }
  CHECK(!ring_cut[0].empty());
  // The rings stand off their rest by metres, so a cap the cull read for a ring chunk would show.
  CHECK(ring_padding[0] > 0.5);
  CHECK(ring_padding[1] == ring_padding[0]);
  u32 apart = 0;
  {
    Vector<u64> a = ring_cut[0];
    Vector<u64> b = ring_cut[1];
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    Vector<u64> both;
    std::set_symmetric_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(both));
    apart = static_cast<u32>(both.size());
  }
  MESSAGE(apart << " ring pairs apart between the table-free cull and the table's");
  CHECK(apart == 0);
  CHECK(same(ring_cut[0], ring_cut[1]));  // the rings' cut with the table is the table-free cull's
}
#endif  // ENGINE_RENDERER_TESTS_FLORA_TERRAIN

#endif  // ENGINE_RENDERER_TESTS_FLORA

#if ENGINE_RENDERER_TESTS_FLORA
TEST_CASE("flora motion: swept scaffold openings stay buried in strong wind") {
  for (const char* species : {"maple", "beech", "birch", "oak"}) {
    for (u32 budget : {8000u, 240000u}) {
      CAPTURE(std::string_view(species));
      CAPTURE(budget);
      flora::FloraFile file;
      file.species = species;
      file.tree.seed = file.birch.seed = 17;
      file.tree.triangle_budget = file.birch.triangle_budget = budget;
      file.birch.stems = 1;
      file.tree.card_bake_px = file.tree.impostor_px = 0;
      file.birch.card_bake_px = file.birch.impostor_px = 0;
      if (std::string_view(species) == "oak" && budget == 240000) {
        file.tree.age_years = 600;
        file.tree.height_m = 24;
        file.tree.trunk_radius_m = .9f;
        file.tree.growing_space = .7f;
      }
      assets::MeshData generated;
      flora::Motion motion;
      std::string error;
      REQUIRE_MESSAGE(flora::solve_flora(file, generated, motion, nullptr, nullptr, error), error);
      u32 end = 0;
      while (end < generated.positions.size() && motion.vertex_part[end] == 0)
        ++end;
      REQUIRE(end > 4);
      u32 trunk_end = end;
      const u32 cap_part = motion.vertex_part[end];
      const f32 cap_weight = motion.vertex_weight[end];
      while (trunk_end < generated.positions.size() && motion.vertex_part[trunk_end] == cap_part &&
             motion.vertex_weight[trunk_end] == cap_weight)
        ++trunk_end;
      Vector<u32> openings, trunk_faces;
      u32 bark_vertices = 0;
      for (u32 i = 0; i < generated.primitives[0].index_count; ++i)
        bark_vertices = std::max(bark_vertices, generated.indices[i] + 1);
      for (u32 v = end; v < bark_vertices; ++v) {
        const u32 part = motion.vertex_part[v];
        if (part != 0 && motion.parts[part].parent == 0 && motion.vertex_weight[v] == 0)
          openings.push_back(v);
      }
      for (u32 t = 0; t < generated.primitives[0].index_count; t += 3) {
        if (generated.indices[t] < trunk_end && generated.indices[t + 1] < trunk_end &&
            generated.indices[t + 2] < trunk_end)
          trunk_faces.push_back(t);
      }
      REQUIRE(!openings.empty());
      const FloraMesh mesh = mesh_of(motion.parts, motion.structure, species);
      Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
      Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
      for (u32 direction = 0; direction < 8; ++direction) {
        const f32 angle = static_cast<f32>(direction) * .785398163f;
        const FloraWind wind{Vec3{std::cos(angle), 0, std::sin(angle)}, k_flora_max_wind};
        for (u32 sample = 0; sample < 24; ++sample) {
          pose(mesh, wind, static_cast<f64>(sample) * .375, FloraPush{}, 1, state, poses);
          const auto moved = [&](u32 vertex) {
            Vec3 position, normal;
            gfx::flora_bend(
                poses[motion.vertex_part[vertex]],
                flora::decode_bend_weight(flora::encode_bend_weight(motion.vertex_weight[vertex])),
                generated.positions[vertex], generated.normals[vertex], position, normal);
            return position;
          };
          // An upward oblique ray cannot leave through the trunk's open ground base.
          // Odd crossings prove every scaffold's opening stays inside the actual coarse/fine
          // trunk surface, including its relief and deformation, not just an ideal cylinder.
          const Vec3 ray = normalize(Vec3{1, .137f, .271f});
          for (u32 vertex : openings) {
            const Vec3 origin = moved(vertex);
            u32 hits = 0;
            for (u32 t : trunk_faces) {
              const Vec3 a = moved(generated.indices[t]);
              const Vec3 e1 = moved(generated.indices[t + 1]) - a;
              const Vec3 e2 = moved(generated.indices[t + 2]) - a;
              const Vec3 h = cross(ray, e2);
              const f32 determinant = dot(e1, h);
              if (std::abs(determinant) < 1e-9f) continue;
              const f32 inv = 1 / determinant;
              const Vec3 delta = origin - a;
              const f32 u = inv * dot(delta, h);
              const Vec3 q = cross(delta, e1);
              const f32 v = inv * dot(ray, q);
              if (u >= 0 && v >= 0 && u + v <= 1 && inv * dot(e2, q) > 1e-6f) ++hits;
            }
            CHECK((hits & 1u) == 1u);
          }
        }
      }
    }
  }
}
#endif

#if ENGINE_RENDERER_TESTS_FLORA
TEST_CASE("flora motion: continued stem caps stay inside the scaffold in strong wind") {
  struct Case {
    const char* species;
    u32 budget;
    u32 age;
  };
  for (const Case entry :
       {Case{"maple", 0, 0}, Case{"beech", 0, 0}, Case{"birch", 0, 0}, Case{"maple", 8000, 0},
        Case{"beech", 8000, 0}, Case{"birch", 8000, 0}, Case{"oak", 240000, 600}}) {
    const char* species = entry.species;
    CAPTURE(entry.budget);
    CAPTURE(entry.age);
    CAPTURE(std::string_view(species));
    flora::FloraFile file;
    file.species = species;
    file.tree.seed = 17;
    file.tree.age_years = static_cast<f32>(entry.age);
    if (entry.budget != 0) file.tree.triangle_budget = file.birch.triangle_budget = entry.budget;
    if (entry.age != 0) {
      file.tree.height_m = 24;
      file.tree.trunk_radius_m = .9f;
      file.tree.site_quality = 1.5f;
      file.tree.growing_space = .7f;
    }
    file.tree.card_bake_px = file.tree.impostor_px = 0;
    file.birch.seed = 17;
    file.birch.stems = 1;
    file.birch.card_bake_px = file.birch.impostor_px = 0;
    assets::MeshData generated;
    flora::Motion motion;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_flora(file, generated, motion, nullptr, nullptr, error), error);
    struct Ring {
      u32 first;
      u32 count;
      u32 part;
      f32 weight;
      Vec3 center;
    };
    Vector<Ring> rings;
    // Tube rings are contiguous and duplicate the UV seam. Restrict this scan to named wood:
    // the parent-first trunk is followed by its scaffold tubes, before recursive shoots/leaves.
    for (u32 first = 0; first < generated.positions.size();) {
      const u32 part = motion.vertex_part[first];
      if (part > 0 && motion.parts[part].parent != 0) break;
      const f32 weight = motion.vertex_weight[first];
      u32 end = first + 1;
      while (end < generated.positions.size() && motion.vertex_part[end] == part &&
             motion.vertex_weight[end] == weight)
        ++end;
      if (end - first >= 4 &&
          length(generated.positions[first] - generated.positions[end - 1]) < 1e-5f) {
        Vec3 center{};
        for (u32 v = first; v + 1 < end; ++v)
          center = center + generated.positions[v];
        center = center * (1.0f / static_cast<f32>(end - first - 1));
        rings.push_back({first, end - first - 1, part, weight, center});
      }
      first = end;
    }
    const Ring* bridge = nullptr;
    const Ring* cap = nullptr;
    for (u32 i = 0; i + 1 < rings.size(); ++i) {
      if (rings[i].part == 0 && rings[i].weight == 1) {
        bridge = &rings[i];
        cap = &rings[i + 1];
        break;
      }
    }
    REQUIRE(bridge != nullptr);
    REQUIRE(cap != nullptr);
    REQUIRE(cap->part != 0);
    REQUIRE(cap->count == bridge->count);
    const Ring* child = nullptr;
    f32 best = 1e30f;
    for (const Ring& ring : rings) {
      if (&ring == cap || ring.part != cap->part) continue;
      const f32 distance = length(ring.center - cap->center);
      if (distance < best) {
        child = &ring;
        best = distance;
      }
    }
    REQUIRE(child != nullptr);
    REQUIRE(best < .03f);
    REQUIRE(child->weight == cap->weight);
    const FloraMesh mesh = mesh_of(motion.parts, motion.structure, species);
    Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
    Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
    // A motion part also carries folded shoots. Those open tubes are not the containing
    // scaffold shell, and their extra ray crossings cannot define its inside/outside parity.
    u32 child_first = child->first;
    while (child_first > 0 && motion.vertex_part[child_first - 1] == child->part)
      --child_first;
    u32 child_end = child->first;
    while (child_end < motion.vertex_part.size() && motion.vertex_part[child_end] == child->part)
      ++child_end;
    Vector<u32> child_indices;
    for (u32 t = 0; t < generated.primitives[0].index_count; t += 3) {
      const u32 a = generated.indices[t], b = generated.indices[t + 1],
                c = generated.indices[t + 2];
      // The hidden stem cap is bound to this child for motion, but is not part of the
      // surrounding child shell. Including it lets the ray count its own start surface.
      const auto on_cap = [&](u32 vertex) {
        return vertex >= cap->first && vertex <= cap->first + cap->count;
      };
      if (a >= child_first && a < child_end && b >= child_first && b < child_end &&
          c >= child_first && c < child_end && !(on_cap(a) && on_cap(b) && on_cap(c)) &&
          motion.vertex_part[a] == child->part && motion.vertex_part[b] == child->part &&
          motion.vertex_part[c] == child->part) {
        child_indices.push_back(a);
        child_indices.push_back(b);
        child_indices.push_back(c);
      }
    }
    f32 worst_margin = 1e30f;
    u32 outside = 0;
    f32 least_area_ratio = 1e30f, greatest_area_ratio = 0, least_orientation = 1;
    for (u32 direction = 0; direction < 8; ++direction) {
      const f32 angle = static_cast<f32>(direction) * .785398163f;
      const FloraWind wind{Vec3{std::cos(angle), 0, std::sin(angle)}, k_flora_max_wind};
      for (u32 sample = 0; sample < 24; ++sample) {
        pose(mesh, wind, static_cast<f64>(sample) * .375, FloraPush{}, 1, state, poses);
        const auto deform = [&](const Ring& ring, u32 offset) {
          Vec3 p, n;
          gfx::flora_bend(poses[ring.part],
                          flora::decode_bend_weight(flora::encode_bend_weight(ring.weight)),
                          generated.positions[ring.first + offset],
                          generated.normals[ring.first + offset], p, n);
          return p;
        };
        for (u32 side = 0; side < cap->count; ++side) {
          const u32 next = (side + 1) % cap->count;
          for (u32 tri = 0; tri < 2; ++tri) {
            const Vec3 rest_a = generated.positions[bridge->first + side];
            const Vec3 rest_b = generated.positions[(tri == 0 ? bridge->first : cap->first) + next];
            const Vec3 rest_c = generated.positions[cap->first + (tri == 0 ? next : side)];
            const Vec3 moved_a = deform(*bridge, side);
            const Vec3 moved_b = tri == 0 ? deform(*bridge, next) : deform(*cap, next);
            const Vec3 moved_c = deform(*cap, tri == 0 ? next : side);
            const Vec3 rest_area = cross(rest_b - rest_a, rest_c - rest_a);
            const Vec3 moved_area = cross(moved_b - moved_a, moved_c - moved_a);
            const f32 ratio = length(moved_area) / length(rest_area);
            least_area_ratio = std::min(least_area_ratio, ratio);
            greatest_area_ratio = std::max(greatest_area_ratio, ratio);
            least_orientation =
                std::min(least_orientation, dot(normalize(rest_area), normalize(moved_area)));
          }
        }
        const Vec3 a0 = deform(*child, 0), a1 = deform(*child, 1), a2 = deform(*child, 2);
        const Vec3 normal = normalize(cross(a1 - a0, a2 - a1));
        // Test the actual deformed scaffold surface as well as its projected ring. Cast along
        // the ring normal toward the branch tip, so a cap sliding axially out is detected too.
        const auto hit = [&](Vec3 origin, Vec3 a, Vec3 b, Vec3 c) {
          const Vec3 e1 = b - a, e2 = c - a;
          const Vec3 h = cross(normal, e2);
          const f32 det = dot(e1, h);
          if (std::abs(det) < 1e-9f) return 0.0f;
          const f32 inv = 1.0f / det;
          const Vec3 delta = origin - a;
          const f32 u = inv * dot(delta, h);
          if (u < 0 || u > 1) return 0.0f;
          const Vec3 q = cross(delta, e1);
          const f32 v = inv * dot(normal, q);
          const f32 distance = inv * dot(e2, q);
          return v >= 0 && u + v <= 1 && distance > 1e-6f ? distance : 0.0f;
        };
        const auto bent_vertex = [&](u32 index) {
          Vec3 p, n;
          gfx::flora_bend(
              poses[child->part],
              flora::decode_bend_weight(flora::encode_bend_weight(motion.vertex_weight[index])),
              generated.positions[index], generated.normals[index], p, n);
          return p;
        };
        for (u32 v = 0; v < cap->count; ++v) {
          const Vec3 point = deform(*cap, v);
          Vector<f32> hits;
          for (u32 t = 0; t < child_indices.size(); t += 3) {
            const u32 a = child_indices[t], b = child_indices[t + 1], c = child_indices[t + 2];
            const f32 distance = hit(point, bent_vertex(a), bent_vertex(b), bent_vertex(c));
            if (distance > 0) hits.push_back(distance);
          }
          std::sort(hits.begin(), hits.end());
          u32 crossings = 0;
          f32 previous = 0;
          for (const f32 distance : hits) {
            // Shared-edge hits are one surface crossing, even if both triangles accept it.
            // Maple direction 0/sample 9 hits two triangles at 2.91732 m. Deduplicate only
            // floating-point coincidence; retain separate entry/exit surfaces along the ray.
            const f32 epsilon = 16 * std::numeric_limits<f32>::epsilon() * std::max(1.0f, distance);
            if (crossings == 0 || distance - previous > epsilon) ++crossings;
            previous = distance;
          }
          if ((crossings & 1u) == 0u) ++outside;
        }
        for (u32 edge = 0; edge < child->count; ++edge) {
          const Vec3 a = deform(*child, edge);
          const Vec3 b = deform(*child, (edge + 1) % child->count);
          for (u32 v = 0; v < cap->count; ++v) {
            const f32 margin = dot(cross(b - a, deform(*cap, v) - a), normal) / length(b - a);
            worst_margin = std::min(worst_margin, margin);
          }
        }
      }
    }
    MESSAGE(std::string_view(species) << " strong-wind cap containment margin: " << worst_margin
                                      << " m; outside samples: " << outside);
    MESSAGE("bridge area ratios " << least_area_ratio << ".." << greatest_area_ratio
                                  << "; least normal agreement " << least_orientation);
    CHECK(least_area_ratio > .25f);
    CHECK(greatest_area_ratio < 4.0f);
    CHECK(least_orientation > 0);
    CHECK(outside == 0);
    CHECK(worst_margin >= -1e-5f);
  }
}

// A45's second leg (flora.md, "The structural table"; renderer.md, "The flora stage"): since the
// broadleaf and the conifer write the structural table, a default broadleaf, an oak and a spruce
// sway and are pushed as the table says. Before it they had none, which `flora_mesh` reads as an
// empty table — so main's behaviour is the same parts posed with no table, and the two are measured
// side by side here. The push: every pushable part that leaves or needles ride keeps its reach
// (the foliage flag), at least what it was; the sway: the trunk's top and an outer limb's tip over
// twelve seconds of a mean wind and of the strength the sway saturates at, which since the third
// leg equal main's to the bit (the trunk's `k_full_sway`); the collision: the same parts as main's.
TEST_CASE("flora motion: a broadleaf's and a conifer's trunk sway as with no table") {
  for (const char* species : {"broadleaf", "oak", "spruce"}) {
    CAPTURE(std::string_view(species));
    flora::FloraFile file;
    file.species = species;
    file.tree.card_bake_px = file.tree.impostor_px = 0;
    file.broadleaf.card_bake_px = file.broadleaf.impostor_px = 0;
    assets::MeshData generated;
    flora::Motion motion;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_flora(file, generated, motion, nullptr, nullptr, error), error);
    REQUIRE(motion.structure.size() == motion.parts.size());
    const FloraMesh table = mesh_of(motion.parts, motion.structure, species);
    const FloraMesh none = mesh_of(motion.parts, {}, species);
    // The push: the same parts pushable; a leafy or needled one reached at least as far as with
    // no table (exactly as far wherever its leaves stand out past its wood); a bare one within
    // its wood.
    u32 pushable = 0;
    u32 foliage = 0;
    u32 kept = 0;
    u32 bare = 0;
    f32 bare_none = 0.0f;
    f32 bare_table = 0.0f;
    for (u32 p = 0; p < table.part_count(); ++p) {
      CHECK(table.pushable[p] == none.pushable[p]);
      if (table.pushable[p] == 0) continue;
      ++pushable;
      if ((motion.structure[p].flags & geometry::k_structural_foliage) != 0) {
        ++foliage;
        CHECK(table.reach[p] >= none.reach[p]);
        if (table.reach[p] == none.reach[p]) ++kept;
      } else {
        ++bare;
        bare_none += none.reach[p];
        bare_table += table.reach[p];
      }
    }
    MESSAGE(std::string_view(species)
            << ": " << table.part_count() << " parts, " << pushable << " pushable, " << foliage
            << " carrying leaves or needles (" << kept << " reached exactly as with no table), "
            << bare << " bare: mean reach " << (bare > 0 ? bare_table / bare : 0.0f)
            << " m with the table, " << (bare > 0 ? bare_none / bare : 0.0f) << " m with none");
    CHECK(foliage > 0);
    CHECK(foliage * 2 > pushable);  // most of a crown's parts carry its leaves
    // The sway. The outer limb: the trunk's child whose rest tip stands farthest from the trunk.
    u32 outer = 0;
    f32 farthest = -1.0f;
    for (u32 p = 1; p < table.part_count(); ++p) {
      if (table.parts[p].parent != 0) continue;
      const Vec3 tip = table.parts[p].pivot + table.parts[p].direction * table.parts[p].length;
      const f32 out = std::sqrt(tip.x * tip.x + tip.z * tip.z);
      if (out > farthest) {
        farthest = out;
        outer = p;
      }
    }
    REQUIRE(outer != 0);
    for (const f32 strength : {1.0f, k_flora_max_wind}) {
      f32 trunk_mean[2] = {};
      f32 trunk_peak[2] = {};
      f32 limb_mean[2] = {};
      f32 limb_peak[2] = {};
      const FloraMesh* meshes[2] = {&none, &table};
      for (u32 m = 0; m < 2; ++m) {
        const FloraMesh& mesh = *meshes[m];
        Vector<FloraPartState> state(mesh.part_count(), FloraPartState{});
        Vector<gfx::FloraPartPose> poses(mesh.part_count(), gfx::FloraPartPose{});
        const Vec3 trunk_rest =
            mesh.parts[0].pivot + mesh.parts[0].direction * mesh.parts[0].length;
        const Vec3 limb_rest =
            mesh.parts[outer].pivot + mesh.parts[outer].direction * mesh.parts[outer].length;
        constexpr u32 k_samples = 720;  // twelve seconds at 60 Hz
        for (u32 k = 0; k < k_samples; ++k) {
          pose(mesh, FloraWind{Vec3{1.0f, 0.0f, 0.0f}, strength}, k / 60.0, FloraPush{}, 1, state,
               poses);
          const f32 trunk = length(bent(poses, mesh, 0, 1.0f) - trunk_rest);
          const f32 limb = length(bent(poses, mesh, outer, 1.0f) - limb_rest);
          trunk_mean[m] += trunk / k_samples;
          limb_mean[m] += limb / k_samples;
          trunk_peak[m] = std::max(trunk_peak[m], trunk);
          limb_peak[m] = std::max(limb_peak[m], limb);
        }
      }
      MESSAGE(std::string_view(species)
              << " at wind " << strength << ": the trunk's top (" << table.parts[0].length
              << " m) moves " << trunk_mean[0] << " m on average, " << trunk_peak[0]
              << " at most with no table; " << trunk_mean[1] << ", " << trunk_peak[1]
              << " with it. The outer limb's tip (part " << outer << ", "
              << table.parts[outer].length << " m, " << farthest << " m out) " << limb_mean[0]
              << ", " << limb_peak[0] << " with none; " << limb_mean[1] << ", " << limb_peak[1]
              << " with it");
      // A45's third leg: a broadleaf's and a conifer's trunk sway as with no table. The trunk is
      // load-bearing (it collides, a structure may rest on it) and flagged `k_full_sway`, so it
      // keeps its class's compliance, and so does every limb riding it: the same parts, the same
      // compliance, the same clock give the same poses, to the bit.
      CHECK(trunk_mean[1] == trunk_mean[0]);
      CHECK(trunk_peak[1] == trunk_peak[0]);
      CHECK(limb_mean[1] == limb_mean[0]);
      CHECK(limb_peak[1] == limb_peak[0]);
      CHECK(trunk_mean[1] > 0.0f);
    }
    // What the table still changes about the sway, part by part: a part the table gives no wood
    // sways as a leaf where with no table it swayed by its depth.
    u32 differ = 0;
    for (u32 p = 0; p < table.part_count(); ++p)
      differ += table.compliance[p] != none.compliance[p];
    MESSAGE(std::string_view(species) << ": " << differ << " of " << table.part_count()
                                      << " parts sway otherwise than with no table");
    // The collision: with no table the trunk alone collides (part zero); with it, the load-bearing
    // parts, which for these two solvers are the trunk alone — so no limb that collided before the
    // table stops colliding, and none starts.
    const std::span<const ClusterFileStructuralPart> structure(motion.structure.data(),
                                                               motion.structure.size());
    u32 collides_table = 0;
    u32 collides_none = 0;
    for (u32 p = 0; p < table.part_count(); ++p) {
      const bool with = flora_part_collides(structure, p, geometry::FloraMotionKind::parts);
      const bool without = flora_part_collides({}, p, geometry::FloraMotionKind::parts);
      CHECK(with == without);
      collides_table += with ? 1u : 0u;
      collides_none += without ? 1u : 0u;
    }
    MESSAGE(std::string_view(species) << ": " << collides_table << " parts collide with the table, "
                                      << collides_none << " with none");
    CHECK((motion.structure[0].flags & geometry::k_structural_load_bearing) != 0u);
    CHECK((motion.structure[0].flags & geometry::k_structural_full_sway) != 0u);
    CHECK(table.compliance[0] == none.compliance[0]);
  }
}

// The flag is the broadleaf's and the conifer's trunks' alone: a birch's load-bearing stem is
// still held at `k_flora_load_bearing` of its class's compliance, as before A45's third leg, and
// no part of it carries `k_full_sway`.
TEST_CASE("flora motion: a birch's load-bearing stem is still held at a quarter") {
  flora::FloraFile file;
  file.species = "birch";
  file.birch.seed = 17;
  file.birch.stems = 1;
  file.birch.card_bake_px = file.birch.impostor_px = 0;
  assets::MeshData generated;
  flora::Motion motion;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_flora(file, generated, motion, nullptr, nullptr, error), error);
  REQUIRE(motion.structure.size() == motion.parts.size());
  const FloraMesh table = mesh_of(motion.parts, motion.structure, "birch");
  const FloraMesh none = mesh_of(motion.parts, {}, "birch");
  u32 bearing = 0;
  for (u32 p = 0; p < table.part_count(); ++p) {
    CHECK((motion.structure[p].flags & geometry::k_structural_full_sway) == 0u);
    if ((motion.structure[p].flags & geometry::k_structural_load_bearing) == 0u) continue;
    ++bearing;
    CHECK(table.compliance[p] == none.compliance[p] * k_flora_load_bearing);
  }
  CHECK(bearing > 0);
}

#endif

// G274 (grass-shadows-g249.md, section 11): the table of caster rungs is a mesh's rung error where
// it has one and 0 where not, and a cull block without G269's radius is written to the bytes it
// was, whatever the table holds; with the radius, the table's address and count. No device.
TEST_CASE("renderer: the caster rungs' table and the cull block's words") {
  Vector<geometry::ClusterLodDesc> lod;
  lod.resize(5, geometry::ClusterLodDesc{});
  for (geometry::ClusterLodDesc& d : lod)
    d.parent_error = geometry::k_lod_terminal_error;
  lod[3].own_error = 0.04f;  // mesh 1's rung: its second and third clusters
  lod[3].parent_error = -0.1f;
  lod[4].own_error = 0.04f;
  lod[4].parent_error = -0.1f;
  Vector<geometry::ClusterMeshPart> parts;
  parts.resize(2, geometry::ClusterMeshPart{});
  parts[0].first_cluster = 0;
  parts[0].cluster_count = 2;
  parts[1].first_cluster = 2;
  parts[1].cluster_count = 3;
  Vector<f32> rungs;
  CHECK(caster_rung_meshes(lod, parts, rungs) == 1u);
  REQUIRE(rungs.size() == 2u);
  CHECK(rungs[0] == 0.0f);
  CHECK(rungs[1] == 0.04f);
  gfx::CullParams after;
  after.raster = Vec4{8.0f, 2.0f, 0.0f, 0.0f};  // no radius: the coarser cut is off
  set_sward_caster_rungs(after, 0x1000u, 2u);
  CHECK(after.caster_rungs == 0u);  // the pad words' zeros, as every block before G274 wrote
  CHECK(after.caster_rung_count == 0u);
  after.raster = Vec4{8.0f, 2.0f, 12.0f, 0.05f};
  set_sward_caster_rungs(after, 0x1000u, 2u);
  CHECK(after.caster_rungs == 0x1000u);
  CHECK(after.caster_rung_count == 2u);
  set_sward_caster_rungs(after, 0u, 2u);  // no table uploaded: nothing read
  CHECK(after.caster_rungs == 0u);
  CHECK(after.caster_rung_count == 0u);
}

// G304 (grass-shadows-g249.md, "What the mend took"): the table is each mesh's stated leaf area and
// zeros where it states none, and a view's canopy words are zeros with the leaf area 0, G250's own
// with no table, and with one the law's even beside the near casters, whose radius is named only
// where the frame's rays meet them. The contact march refuses both. No device.
TEST_CASE("renderer: the meshes' canopies and the resolve block's canopy words") {
  Vector<SourceMesh> sources;
  sources.resize(3);
  sources[1].leaf_area = geometry::make_leaf_area(3.53, 4.0);
  Vector<gfx::CanopyArea> areas;
  CHECK(canopy_area_meshes(std::span<const SourceMesh>(sources.data(), sources.size()), areas) ==
        1u);
  REQUIRE(areas.size() == 3u);
  CHECK(areas[0].whole == 0.0f);
  CHECK(areas[2].whole == 0.0f);
  const gfx::CanopyArea want = gfx::canopy_area(3.53, 4.0);
  CHECK(areas[1].whole == want.whole);
  CHECK(areas[1].undrawn == want.undrawn);

  struct Scoped {
    tunables::Tunable* tunable;
    std::string previous;
    explicit Scoped(const char* name) : tunable(tunables::find(name)) {
      REQUIRE(tunable != nullptr);
      tunable->append_value(previous);
    }
    ~Scoped() { (void)tunable->set_from_text(previous); }
    void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  };
  Scoped lai("renderer.sward.canopy_lai");
  Scoped caster("renderer.sward.caster_m");
  Scoped contact("renderer.sward.contact_m");
  contact.set("0");
  const auto words = [](u64 table, bool rays) {
    gfx::ResolveParams p{};
    set_sward_canopy(p, 0x1000u, 12u, table, table != 0 ? 3u : 0u, rays);
    return p;
  };
  const auto zero = [](const gfx::ResolveParams& p) {
    return p.sward_motion == 0 && p.canopy_lai_over_d == 0.0f && p.sward_motion_vertices == 0u &&
           p.canopy_areas == 0 && p.canopy_area_count == 0u && p.canopy_caster_m == 0.0f;
  };
  lai.set("0");
  caster.set("30");
  CHECK_FALSE(sward_canopy_term());
  CHECK(zero(words(0x2000u, true)));  // off: the table and the casters notwithstanding
  lai.set("2");
  CHECK(sward_canopy_term());
  CHECK(zero(words(0u, true)));  // beside the casters with no mesh's word: refused, as G250
  const gfx::ResolveParams beside = words(0x2000u, true);
  CHECK(beside.sward_motion == 0x1000u);
  CHECK(beside.sward_motion_vertices == 12u);
  CHECK(beside.canopy_lai_over_d == 0.0f);  // the scene's number stays refused
  CHECK(beside.canopy_areas == 0x2000u);
  CHECK(beside.canopy_area_count == 3u);
  CHECK(beside.canopy_caster_m == 30.0f);
  CHECK(words(0x2000u, false).canopy_caster_m == 0.0f);  // no ray meets a blade: the whole canopy
  caster.set("0");
  const gfx::ResolveParams alone = words(0u, true);
  CHECK(alone.canopy_lai_over_d > 0.0f);
  CHECK(alone.canopy_areas == 0);
  CHECK(alone.canopy_area_count == 0u);
  contact.set("2");
  CHECK_FALSE(sward_canopy_term());
  CHECK(zero(words(0x2000u, true)));
}
