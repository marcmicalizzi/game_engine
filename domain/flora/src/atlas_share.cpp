// Atlases shared by a species and a size class (atlas_share.h; docs/subsystems/flora.md, "Atlases
// shared by a size class"; roadmap G230).
#include "kit.h"
#include "species.h"

#include <domain/flora/atlas_share.h>
#include <domain/flora/flora.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::flora {

namespace {

using detail::D3;
using detail::from_f32;

// A bound on the loop, and never a tree's class: `k_least_class_step`^23 m is 169 m. It also keeps
// a rung in the five bits `atlas_stand_in`'s seed gives it.
constexpr u32 k_most_rungs = 24;

// The edges are the step multiplied out one rung at a time, the same products in the same order
// here and in `rung_middle`, so a class is the same on every compiler: no power, no logarithm.
u32 rung_of(f64 metres, f64 step) {
  u32 rung = 0;
  f64 top = 1.0;
  while (rung < k_most_rungs && metres >= top) {
    top *= step;
    ++rung;
  }
  return rung;
}

f64 rung_middle(u32 rung, f64 step) {
  f64 top = 1.0;
  for (u32 k = 0; k < rung; ++k)
    top *= step;
  return top / std::sqrt(step);
}

// What the star is fitted by: the drawn tree's foot, top and trunk axis, and its farthest reach
// from that axis, over everything its star is baked from (the bark and the finest leaves).
struct Stand {
  D3 axis;
  f64 foot = 0.0;
  f64 top = 0.0;
  f64 reach = 0.0;
};

D3 trunk_axis(const Motion& motion) {
  if (motion.parts.empty()) return D3{};
  return from_f32(motion.parts[k_trunk_part].pivot);
}

f64 reach_from(const D3& axis, const D3& p) {
  const f64 x = p.x - axis.x;
  const f64 z = p.z - axis.z;
  return std::sqrt(x * x + z * z);
}

Stand stand_of(const assets::MeshData& mesh, const TreeLevels& levels, const Motion& motion) {
  Stand out;
  out.axis = trunk_axis(motion);
  out.foot = 1e300;
  out.top = -1e300;
  for (u32 i = 0; i < levels.leaf_index_end; ++i) {
    const D3 p = from_f32(mesh.positions[mesh.indices[i]]);
    out.foot = std::min(out.foot, p.y);
    out.top = std::max(out.top, p.y);
    out.reach = std::max(out.reach, reach_from(out.axis, p));
  }
  return out;
}

// The stand-in's level drawn the same way: the same kind, merged as many orders up its twigs, in
// the same tiles of the same atlas.
const TreeLevel* level_like(const TreeLevels& stand_in, const TreeLevel& level) {
  for (const TreeLevel& candidate : stand_in.levels) {
    if (candidate.kind != level.kind || candidate.merge != level.merge) continue;
    if (candidate.tile_px != level.tile_px || candidate.columns != level.columns ||
        candidate.rows != level.rows || candidate.alpha_cutoff != level.alpha_cutoff ||
        candidate.jobs.size() != level.jobs.size() || level.jobs.empty())
      return nullptr;
    for (u32 j = 0; j < level.jobs.size(); ++j)
      if (candidate.jobs[j].tile != level.jobs[j].tile) return nullptr;
    // A star's planes are carried across corner by corner; a branch card keeps its own corners.
    if (level.kind == ImpostorKind::tree && candidate.indices.size() != level.indices.size())
      return nullptr;
    return &candidate;
  }
  return nullptr;
}

// The stand-in's star on this tree: heights scaled foot to top, the level plane about the trunk's
// axis by the two reaches. The tile's picture is stretched by the same two numbers, so the trunk
// painted in it stays on the trunk in all four directions, which a tile stretched over this tree's
// own slices would not do (`tree_star` stands its planes on the axis for the same reason).
struct StarFit {
  Stand from;
  Stand to;
  f64 across = 1.0;
  f64 up = 1.0;
  D3 at(const D3& p) const {
    return D3{to.axis.x + (p.x - from.axis.x) * across, to.foot + (p.y - from.foot) * up,
              to.axis.z + (p.z - from.axis.z) * across};
  }
};

// Moves `level`'s cards to the fitted planes and measures its error again as `tree_star` does: the
// farthest any vertex a plane stands for lies from it, or half a texel, and above the level below.
void refit_star(const assets::MeshData& mesh, const StarFit& fit, const TreeLevel& stand_in,
                f64 below, TreeLevel& level) {
  f64 parallax = 0.0;
  f64 texel = 0.0;
  const f64 inner = static_cast<f64>(level.tile_px) - 2.0;
  for (u32 j = 0; j < level.jobs.size(); ++j) {
    BakeJob& job = level.jobs[j];
    const BakeView& source = stand_in.jobs[j].card;
    const D3 origin = fit.at(from_f32(source.origin));
    BakeView card = source;
    card.origin = detail::to_f32(origin);
    card.u_min = static_cast<f32>(static_cast<f64>(source.u_min) * fit.across);
    card.u_max = static_cast<f32>(static_cast<f64>(source.u_max) * fit.across);
    card.v_min = static_cast<f32>(static_cast<f64>(source.v_min) * fit.up);
    card.v_max = static_cast<f32>(static_cast<f64>(source.v_max) * fit.up);
    job.card = card;
    const D3 normal = from_f32(card.normal);
    for (const BakeRange& range : job.ranges) {
      for (u32 i = range.first_index; i < range.first_index + range.index_count; ++i) {
        const f64 off = detail::dot(from_f32(mesh.positions[mesh.indices[i]]) - origin, normal);
        parallax = std::max(parallax, off < 0.0 ? -off : off);
      }
    }
    const f64 wide = static_cast<f64>(card.u_max) - static_cast<f64>(card.u_min);
    const f64 high = static_cast<f64>(card.v_max) - static_cast<f64>(card.v_min);
    texel = std::max(texel, 0.5 * std::max(wide, high) / inner);
  }
  level.parallax_m = static_cast<f32>(parallax);
  level.texel_m = static_cast<f32>(texel);
  f64 error = std::max(parallax, texel);
  if (error <= below) error = below * (1.0 + 1.0 / 1024.0);
  level.error = static_cast<f32>(error);
}

}  // namespace

CrownSize measure_crown(const assets::MeshData& mesh, const TreeLevels& levels,
                        const Motion& motion) {
  CrownSize out;
  if (levels.leaf_index_end <= levels.leaf_first_index) return out;
  const D3 axis = trunk_axis(motion);
  f64 lo = 1e300;
  f64 hi = -1e300;
  f64 reach = 0.0;
  for (u32 i = levels.leaf_first_index; i < levels.leaf_index_end; ++i) {
    const D3 p = from_f32(mesh.positions[mesh.indices[i]]);
    lo = std::min(lo, p.y);
    hi = std::max(hi, p.y);
    reach = std::max(reach, reach_from(axis, p));
  }
  out.clear_m = std::max(lo, 0.0);
  out.length_m = hi - lo;
  out.width_m = 2.0 * reach;
  return out;
}

bool class_step_in_range(f64 step, std::string& error) {
  // Written so that a NaN, which compares false with everything, is refused.
  if (step >= k_least_class_step && step <= k_most_class_step) return true;
  error = "engine.flora.FloraFile.atlas_class_step is out of range (1.25 to 4)";
  return false;
}

CrownClass crown_class(const CrownSize& size, f64 step) {
  return CrownClass{rung_of(size.clear_m, step), rung_of(size.length_m, step),
                    rung_of(size.width_m, step)};
}

CrownSize crown_class_size(const CrownClass& of, f64 step) {
  return CrownSize{rung_middle(of.clear, step), rung_middle(of.length, step),
                   rung_middle(of.width, step)};
}

bool atlas_stand_in(const FloraFile& file, const CrownClass& of, FloraFile& out) {
  out = FloraFile{};
  std::string refused;
  if (!class_step_in_range(file.atlas_class_step, refused)) return false;
  out.species = file.species;
  out.materials = file.materials;
  const CrownSize size = crown_class_size(of, file.atlas_class_step);
  const f64 height = size.clear_m + size.length_m;
  Tree& tree = out.tree;
  // The class in one number: five bits a measure, never zero. Classes of two steps may share a
  // seed; the middle sizes below are what tells their trees apart.
  tree.seed = 1u + static_cast<u64>(of.clear) + (static_cast<u64>(of.length) << 5) +
              (static_cast<u64>(of.width) << 10);
  tree.height_m = static_cast<f32>(std::clamp(height, 0.35, 60.0));
  tree.crown_base = static_cast<f32>(std::clamp(size.clear_m / height, 0.1, 0.8));
  tree.card_bake_px = file.tree.card_bake_px;
  tree.impostor_px = file.tree.impostor_px;
  tree.triangle_budget = file.tree.triangle_budget;
  // The species' own reach at this height is what a crown scale of one draws.
  f32 radius = 0.0f;
  f32 reach = 0.0f;
  if (!detail::tree_root_dimensions(out.species, tree, radius, reach, refused) || !(reach > 0.0f))
    return false;
  tree.crown_scale =
      static_cast<f32>(std::clamp(0.5 * size.width_m / static_cast<f64>(reach), 0.5, 1.5));
  return detail::tree_in_range(out.species, tree, refused);
}

bool share_atlases(const FloraFile& file, const BakeLook& look, const Motion& motion,
                   assets::MeshData& mesh, TreeLevels& chain, Vector<SharedLevel>& shared,
                   TreeReport* report, std::string& error) {
  shared.clear();
  // A recipe read from text was refused there; one built in code is refused here.
  if (!class_step_in_range(file.atlas_class_step, error)) return false;
  shared.resize(chain.levels.size());
  const CrownClass of = crown_class(measure_crown(mesh, chain, motion), file.atlas_class_step);
  if (report != nullptr) {
    report->crown_clear_class = of.clear;
    report->crown_length_class = of.length;
    report->crown_width_class = of.width;
    report->shared_levels = 0;
  }
  FloraFile stand;
  if (!atlas_stand_in(file, of, stand)) return true;
  assets::MeshData stand_mesh;
  Motion stand_motion;
  TreeLevels stand_chain;
  std::string solve_error;
  if (!solve_flora(stand, stand_mesh, stand_motion, nullptr, nullptr, solve_error, &stand_chain)) {
    error = "the tree standing for this crown's size class did not solve: " + solve_error;
    return false;
  }
  StarFit fit;
  fit.from = stand_of(stand_mesh, stand_chain, stand_motion);
  fit.to = stand_of(mesh, chain, motion);
  const f64 stand_height = fit.from.top - fit.from.foot;
  if (!(stand_height > 0.0) || !(fit.from.reach > 0.0)) return true;
  fit.up = (fit.to.top - fit.to.foot) / stand_height;
  fit.across = fit.to.reach / fit.from.reach;

  for (u32 k = 0; k < chain.levels.size(); ++k) {
    const TreeLevel* like = level_like(stand_chain, chain.levels[k]);
    if (like == nullptr) continue;
    TreeLevel source = *like;
    TreeLevel level = chain.levels[k];
    const bool star = level.kind == ImpostorKind::tree;
    if (star) {
      const f64 below = k > 0 ? static_cast<f64>(chain.levels[k - 1].error) : 0.0;
      refit_star(mesh, fit, source, below, level);
    }
    // The atlas is the stand-in's alone, fitted to the stand-in's own leaves, so it is the same
    // bytes for every tree of the class; what this tree measures against it never reaches it.
    SharedLevel into;
    (void)bake_matched(stand_mesh, stand_chain, source, look, into.atlas);
    LevelMeasure measure;
    into.difference = measure_level(mesh, chain, level, look, into.atlas, &measure);
    if (!(measure.kept >= 1.0 - k_shared_kept_tolerance &&
          measure.kept <= 1.0 + k_shared_kept_tolerance))
      continue;
    into.used = true;
    if (star) {
      for (u32 i = 0; i < level.indices.size(); ++i)
        mesh.positions[level.indices[i]] =
            detail::to_f32(fit.at(from_f32(stand_mesh.positions[source.indices[i]])));
    }
    chain.levels[k] = std::move(level);
    shared[k] = std::move(into);
    if (report != nullptr) ++report->shared_levels;
  }
  return true;
}

}  // namespace engine::flora
