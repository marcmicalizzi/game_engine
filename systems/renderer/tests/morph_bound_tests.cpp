// **A morphing instance's spheres hold every vertex its weights move** (morph_bound.h; renderer.md,
// "The pose bound follows the weights"; roadmap R25). No device: the bound against the morph
// fixture's own vertices, decoded from the stream the card reads, over a sweep of weights.

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/stress_mesh.h>
#include <systems/renderer/morph_bound.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// Four channels wide enough to overlap everywhere, so their displacements add up over the whole
// sphere: the case the triangle inequality is tightest on, and the one a bound that assumed they
// cancel would lose a limb by.
bool build_ball(geometry::ClusterLodMesh& out, std::string& error) {
  geometry::MorphFixtureOptions options;
  options.segments = 32;
  options.rings = 16;
  options.channels = 4;
  options.falloff = 4.0f;
  options.amplitude = 0.25f;
  geometry::MorphFixtureMesh source;
  geometry::build_morph_sphere(options, source);
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(source.normals.data(), source.normals.size());
  attributes.uvs = std::span<const Vec2>(source.uvs.data(), source.uvs.size());
  attributes.morph =
      std::span<const geometry::MorphChannelSource>(source.morph.data(), source.morph.size());
  return geometry::build_cluster_lod(
      std::span<const Vec3>(source.positions.data(), source.positions.size()),
      std::span<const u32>(source.indices.data(), source.indices.size()),
      geometry::ClusterLodOptions{}, out, &error, attributes);
}

f64 distance_of(f64 x, f64 y, f64 z) { return std::sqrt(x * x + y * y + z * z); }

// The vertices, of every cluster at every level, that the shape `statics` plus the pose `pose`
// puts outside their cluster's sphere padded by `padding`. A vertex may stand outside its sphere at
// rest by a rounding, which is the rigid cut's business and is taken off.
u32 outside(const geometry::ClusterMesh& mesh, std::span<const f32> statics,
            std::span<const f32> pose, f32 padding) {
  u32 count = 0;
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    for (u32 v = 0; v < cluster.vertex_count; ++v) {
      const Vec3 rest = mesh.vertices[cluster.vertex_offset + v];
      f64 x = static_cast<f64>(rest.x) - static_cast<f64>(cluster.center.x);
      f64 y = static_cast<f64>(rest.y) - static_cast<f64>(cluster.center.y);
      f64 z = static_cast<f64>(rest.z) - static_cast<f64>(cluster.center.z);
      const f64 reach = std::max(distance_of(x, y, z), static_cast<f64>(cluster.radius));
      for (u32 k = 0; k < mesh.morph_channels.size(); ++k) {
        Vec3 delta{};
        Vec3 normal{};
        if (!geometry::morph_delta_at(mesh, c, k, v, delta, normal)) continue;
        const f64 weight = static_cast<f64>(statics[k]) + static_cast<f64>(pose[k]);
        x += weight * static_cast<f64>(delta.x);
        y += weight * static_cast<f64>(delta.y);
        z += weight * static_cast<f64>(delta.z);
      }
      if (distance_of(x, y, z) > reach + static_cast<f64>(padding)) ++count;
    }
  }
  return count;
}

std::span<const geometry::MorphChannel> channels_of(const geometry::ClusterMesh& mesh) {
  return {mesh.morph_channels.data(), mesh.morph_channels.size()};
}

// What the load priced until R25, and what the unit floor prices still: |static| + 1 a channel.
f32 priced_at_one(const geometry::ClusterMesh& mesh, std::span<const f32> statics) {
  f32 padding = 0.0f;
  for (u32 c = 0; c < mesh.morph_channels.size(); ++c) {
    const f32 magnitude = statics[c] < 0.0f ? -statics[c] : statics[c];
    padding += (magnitude + 1.0f) * mesh.morph_channels[c].max_displacement;
  }
  return padding;
}

constexpr f32 k_shapes[][4] = {
    {0.0f, 0.0f, 0.0f, 0.0f}, {0.3f, 0.0f, 0.7f, 0.0f}, {-1.0f, -1.0f, -1.0f, -1.0f},
    {2.0f, -0.5f, 1.0f, 0.1f}};
constexpr f32 k_poses[] = {0.0f,  0.01f, 0.124f, 0.125f, 0.126f, 0.4f, 0.999f, 1.0f,
                           1.01f, 1.5f,  4.0f,   -0.01f, -0.3f,  -1.0f, -2.6f, -4.0f};

}  // namespace

TEST_CASE("morph bound: a reach is never under its weight and a step is exact") {
  CHECK(pose_reach_of(0.0f) == 0.0f);
  CHECK(pose_reach_of(-0.0f) == 0.0f);
  CHECK(pose_reach_of(0.125f) == 0.125f);
  CHECK(pose_reach_of(std::nextafter(0.125f, 1.0f)) == 0.25f);
  CHECK(pose_reach_of(1.0f) == 1.0f);
  CHECK(pose_reach_of(-1.0f) == 1.0f);
  CHECK(pose_reach_of(1.01f) == 1.125f);
  CHECK(pose_reach_of(std::numeric_limits<f32>::denorm_min()) == k_pose_reach_step);
  CHECK(pose_reach_of(3.0e38f) == 3.0e38f);
  CHECK(pose_reach_of(std::numeric_limits<f32>::quiet_NaN()) == 0.0f);
  CHECK(pose_reach_of(std::numeric_limits<f32>::infinity()) == 0.0f);
  u32 under = 0;
  u32 loose = 0;
  f32 weight = 1.0e-6f;
  for (u32 k = 0; k < 2000; ++k) {
    const f32 reach = pose_reach_of(k % 2 == 0 ? weight : -weight);
    if (reach < weight) ++under;
    if (weight < 1.0e6f && reach - weight > k_pose_reach_step) ++loose;
    weight *= 1.02f;
  }
  CHECK(under == 0u);
  CHECK(loose == 0u);
}

// The sweep: every shape under every pose, all the channels together (where the displacements add)
// and one alone, the reaches as a frame of either floor leaves them. No vertex of any cluster at
// any level leaves its padded sphere. The count has teeth: priced at one, as every channel was
// whatever it played, a pose of four puts vertices outside.
TEST_CASE("morph bound: no weight a frame plays puts a vertex outside its padded sphere") {
  geometry::ClusterLodMesh ball;
  std::string error;
  REQUIRE_MESSAGE(build_ball(ball, error), error);
  const geometry::ClusterMesh& mesh = ball.mesh;
  REQUIRE(mesh.morph_channels.size() == 4u);
  REQUIRE(ball.level_cluster_counts.size() > 1u);
  u32 escaped = 0;
  u32 escaped_at_one = 0;
  u32 tighter = 0;
  for (const auto& shape : k_shapes) {
    const std::span<const f32> statics(shape, 4);
    for (const f32 played : k_poses) {
      for (const bool together : {true, false}) {
        f32 pose[4] = {played, 0.0f, 0.0f, 0.0f};
        if (together) std::fill(std::begin(pose), std::end(pose), played);
        const std::span<const f32> weights(pose, 4);
        const f32 at_one = priced_at_one(mesh, statics);
        for (const f32 floor : {k_pose_reach_unit, 0.0f}) {
          PoseReach reach;
          reach.reset(4);
          (void)reach.update(weights, floor);
          const f32 padding =
              morph_bound(channels_of(mesh), statics, reach.of(0, 4), reach.slack());
          escaped += outside(mesh, statics, weights, padding);
          if (padding < at_one) ++tighter;
        }
        escaped_at_one += outside(mesh, statics, weights, at_one);
      }
    }
  }
  CHECK(escaped == 0u);
  CHECK(escaped_at_one > 0u);
  CHECK(tighter > 0u);  // and the zero floor is what a saving would come from
}

// Within the range a weights track lives in, the unit floor's padding is the number it always was,
// to the bit: no cut moves for a scene that plays inside it.
TEST_CASE("morph bound: the unit floor within one is the padding it always was") {
  geometry::ClusterLodMesh ball;
  std::string error;
  REQUIRE_MESSAGE(build_ball(ball, error), error);
  const geometry::ClusterMesh& mesh = ball.mesh;
  PoseReach reach;
  reach.reset(4);
  for (const auto& shape : k_shapes) {
    const std::span<const f32> statics(shape, 4);
    CHECK(morph_bound(channels_of(mesh), statics, reach.of(0, 4), reach.slack()) ==
          priced_at_one(mesh, statics));
    for (const f32 played : {0.0f, 0.3f, -0.8f, 1.0f, -1.0f}) {
      const f32 pose[4] = {played, -played, 0.5f * played, 0.0f};
      CHECK_FALSE(reach.update(std::span<const f32>(pose, 4), k_pose_reach_unit));
    }
    CHECK_FALSE(reach.update({}, k_pose_reach_unit));  // a frame that plays nothing
  }
}

// A weight past one that stands on a step is its own reach, so nothing hides that the card's delta
// may decode half a step an axis longer than its channel's largest displacement, 2.7e-5 of it. The
// sweep's ball is never that tight: here is one channel and one vertex that moves by all of it.
TEST_CASE("morph bound: a weight on a step past one is padded for the delta's rounding") {
  geometry::MorphChannel channel{};
  channel.max_displacement = 0.25f;
  const std::span<const geometry::MorphChannel> channels(&channel, 1);
  const f64 longest = 0.25 * (1.0 + 2.7e-5);  // what the delta may decode to
  for (const f32 floor : {k_pose_reach_unit, 0.0f}) {
    for (const f32 played : {1.125f, 1.5f, -3.0f, 4.0f}) {
      CAPTURE(floor);
      CAPTURE(played);
      PoseReach reach;
      reach.reset(1);
      REQUIRE(reach.update(std::span<const f32>(&played, 1), floor));
      const f32 size = std::fabs(played);
      REQUIRE(reach.of(0, 1)[0] == size);
      const f32 padding = morph_bound(channels, {}, reach.of(0, 1), reach.slack());
      CHECK(static_cast<f64>(padding) >= static_cast<f64>(size) * longest);
      CHECK(padding == size * 0.25f * k_pose_bound_slack);  // the slack once, under either floor
    }
  }
}

// A reach grows on the frame that needs it and comes down behind it, so what is priced is what is
// played and a weight on a step's edge does not reprice every frame.
TEST_CASE("morph bound: a reach grows at once and comes down a step behind") {
  PoseReach reach;
  reach.reset(3);
  CHECK(reach.of(0, 3).size() == 3u);
  CHECK(reach.of(2, 5).size() == 1u);  // what there is of a run past the end
  CHECK(reach.of(3, 1).empty());
  CHECK(reach.slack() == 1.0f);
  const auto play = [&](f32 a, f32 b, f32 floor) {
    const f32 pose[2] = {a, b};  // the third channel is past the span: 0
    return reach.update(std::span<const f32>(pose, 2), floor);
  };
  // The floor drops: every channel is priced again, at its own weight.
  CHECK(play(0.5f, 0.0f, 0.0f));
  CHECK(reach.of(0, 1)[0] == 0.5f);
  CHECK(reach.of(1, 1)[0] == 0.0f);
  CHECK(reach.of(2, 1)[0] == 0.0f);
  CHECK(reach.slack() == k_pose_bound_slack);
  CHECK_FALSE(play(0.45f, 0.0f, 0.0f));  // the same step
  CHECK_FALSE(reach.moved(0, 3));
  CHECK_FALSE(play(0.30f, 0.0f, 0.0f));  // one step down: held
  CHECK(reach.of(0, 1)[0] == 0.5f);
  CHECK(play(0.25f, 0.0f, 0.0f));  // two: taken
  CHECK(reach.of(0, 1)[0] == 0.25f);
  CHECK(play(0.26f, 0.7f, 0.0f));  // up at once, both
  CHECK(reach.of(0, 1)[0] == 0.375f);
  CHECK(reach.of(1, 1)[0] == 0.75f);
  CHECK(reach.moved(0, 1));
  CHECK(reach.moved(1, 1));
  CHECK_FALSE(reach.moved(2, 1));
  // Back to the unit floor: every channel at one, or over it.
  CHECK(play(0.0f, 1.5f, k_pose_reach_unit));
  CHECK(reach.of(0, 1)[0] == 1.0f);
  CHECK(reach.of(1, 1)[0] == 1.5f);
  CHECK(reach.of(2, 1)[0] == 1.0f);
  CHECK(reach.slack() == 1.0f);
}
