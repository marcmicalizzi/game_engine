// G275, the far card's steps (docs/experiments/grass-sward.md, "The far card's steps (G275)";
// sward.h): a sward patch's card with some of its groups left out, cooked as meshes of their own.
#include <core/hash/hash.h>
#include <domain/assets/gltf.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_lod.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace engine::flora {
namespace {

// The solver emits a group as three cards of two triangles (sward.cpp, the cards' level).
constexpr u32 k_group_cards = ImpostorSpec::k_card_planes;
constexpr u32 k_group_indices = k_group_cards * 6;
// The stream of the patch's hash the groups' order takes.
constexpr u64 k_order_stream = 0x63617264737465ull;  // "cardste"

bool refuse(std::string* error, const char* text) {
  if (error != nullptr) *error = std::string("sward card step: ") + text;
  return false;
}

// An ordered dither's threshold at (x, y) of a square of `side` (a power of two): each value 0 to
// side * side - 1 once, any run of them from 0 spread as evenly over the square as it can be.
u32 dither_rank(u32 x, u32 y, u32 side) noexcept {
  u32 rank = 0;
  for (u32 bit = 1; bit < side; bit <<= 1) {
    const u32 across = (x & bit) != 0 ? 1u : 0u;
    const u32 along = (y & bit) != 0 ? 1u : 0u;
    rank = (rank << 2) | ((across ^ along) << 1) | along;
  }
  return rank;
}

}  // namespace

bool sward_card_step(const Sward& params, const TreeLevels& levels, u32 sixteenths,
                     SwardCardStep& out, std::string* error) {
  out = {};
  if (sixteenths < 1 || sixteenths > k_sward_card_sixteenths)
    return refuse(error, "a step is 1 to 16 sixteenths");
  if (levels.levels.empty()) return refuse(error, "the patch has no card level");
  const TreeLevel& cards = levels.levels.back();
  const u32 groups = cards.groups;
  if (groups == 0 || cards.jobs.size() != groups * k_group_cards ||
      cards.indices.size() != groups * k_group_indices)
    return refuse(error, "the card level is not three cards a group");

  // The order: each occupied group's threshold in the dither, moved and mirrored across the
  // diagonal by the patch's own hash so that two variants do not leave out the same squares.
  const u32 side = 4u * static_cast<u32>(params.cell_m);
  const u64 random = hash_combine(hash_combine(params.seed, params.variant), k_order_stream);
  const u32 move_x = static_cast<u32>(random & 0xffu);
  const u32 move_z = static_cast<u32>((random >> 8) & 0xffu);
  const bool mirrored = ((random >> 16) & 1u) != 0;
  Vector<std::pair<u32, u32>> order;  // (threshold, the group's place)
  order.reserve(groups);
  u64 leaves = 0;
  for (u32 g = 0; g < groups; ++g) {
    const BakeJob& job = cards.jobs[g * k_group_cards];
    u32 x = (job.group % side + move_x) % side;
    u32 z = (job.group / side + move_z) % side;
    if (mirrored) std::swap(x, z);
    order.push_back({dither_rank(x, z, side), g});
    leaves += job.ranges.size();
  }
  std::sort(order.begin(), order.end());

  // The start of the order whose leaves are nearest the share, the shorter at a tie. The nearest
  // start never shortens as the share grows, which is what nests the steps.
  const u64 wanted = leaves * sixteenths;  // in sixteenths of a leaf
  u64 sum = 0, kept_leaves = 0, nearest = 0;
  u32 kept = 0;
  for (u32 k = 0; k < groups; ++k) {
    sum += cards.jobs[order[k].second * k_group_cards].ranges.size();
    const u64 at = sum * k_sward_card_sixteenths;
    const u64 apart = at > wanted ? at - wanted : wanted - at;
    if (kept != 0 && apart >= nearest) continue;
    kept = k + 1;
    nearest = apart;
    kept_leaves = sum;
  }
  for (u32 k = 0; k < kept; ++k)
    out.groups.push_back(order[k].second);
  std::sort(out.groups.begin(), out.groups.end());
  out.indices.reserve(kept * k_group_indices);
  for (const u32 g : out.groups)
    for (u32 i = 0; i < k_group_indices; ++i)
      out.indices.push_back(cards.indices[g * k_group_indices + i]);
  out.share = static_cast<f64>(kept_leaves) / static_cast<f64>(leaves);
  return true;
}

bool build_sward_card_step(const Sward& params, const geometry::ClusterFileData& patch,
                           const assets::MeshData& mesh, const Motion& motion,
                           const TreeLevels& levels,
                           std::span<const geometry::ClusterFileSwardVertex> attributes,
                           u32 sixteenths, const geometry::ClusterLodOptions& lod,
                           geometry::ClusterFileData& out, SwardCardStep* kept,
                           std::string* error) {
  out = geometry::ClusterFileData{};
  SwardCardStep step;
  if (!sward_card_step(params, levels, sixteenths, step, error)) return false;
  if (patch.impostors.empty()) return refuse(error, "the patch's container has no card material");
  if (attributes.size() != mesh.positions.size())
    return refuse(error, "the sward's attributes do not cover its vertices");

  // One level with nothing simplified, each cluster drawn at every distance, as the whole card's
  // form is; the cards are seen from both faces, so they carry no cones.
  geometry::ClusterLodOptions options = lod;
  options.normal_cones = false;
  options.finest_only = true;
  geometry::ClusterLodMesh built;
  std::string why;
  if (!geometry::build_cluster_lod(mesh.positions, step.indices, options, built, &why,
                                   assets::attribute_source(mesh))) {
    if (error != nullptr) *error = "sward card step: " + why;
    return false;
  }

  out = patch;
  out.mesh = std::move(built);
  out.pages = {};
  const u32 clusters = out.mesh.mesh.clusters.size();
  geometry::ClusterFileImpostor& card = out.impostors[0];
  card.groups = step.groups.size();
  out.cluster_material.assign(clusters, card.material);
  // As the whole card's form carries them: its own coverage error none, no coarser form over it.
  out.lod_coverage.assign(clusters, geometry::pack_lod_coverage(0.0f, 1.0e30f));
  if (!motion_records(motion, out.mesh, out.motion_vertices)) {
    out = geometry::ClusterFileData{};
    return refuse(error, "the motion attributes do not cover its vertices");
  }
  out.sward_vertices.clear();
  out.sward_vertices.reserve(out.mesh.mesh.vertex_source.size());
  for (const u32 source : out.mesh.mesh.vertex_source)
    out.sward_vertices.push_back(attributes[source % attributes.size()]);
  out.build_key = hash_combine(
      hash_combine(patch.build_key, Hash<std::string_view>{}("sward-card-step-v1")), sixteenths);
  if (kept != nullptr) *kept = std::move(step);
  return true;
}

}  // namespace engine::flora
