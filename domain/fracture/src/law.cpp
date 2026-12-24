// The laws by material: every number here has its source on docs/experiments/fracture-grounding.md,
// and a number with none is not here.

#include <core/math/deterministic.h>
#include <domain/fracture/fracture.h>

namespace engine::fracture {

namespace {

// D, the exponent of the number of fragments larger than a size. Read in Carpinteri and Pugno's
// "Scaling laws for fragmentation energy dissipation in impacts and explosions", which gives
// concrete, crushed, from its own test, and basalt struck by a projectile at second hand, as
// tabulated there from Turcotte's book of 1992, not read.
constexpr f32 k_dimension_basalt_struck = 2.56f;
constexpr f32 k_dimension_concrete_crushed = 2.48f;

// The modular brick with its 3/8 in. joint: nominal 8 by 2 2/3 by 4 in., three courses to 8 in.
// (Brick Industry Association, Technical Note 10, 2009, table 1).
constexpr f32 k_inch = 0.0254f;
constexpr Vec3 k_modular_brick{8.0f * k_inch, 8.0f / 3.0f * k_inch, 4.0f * k_inch};

}  // namespace

FractureLaw law_of(FractureMaterial material) noexcept {
  FractureLaw law;
  switch (material) {
    case FractureMaterial::ungrounded: break;
    case FractureMaterial::stone: law.dimension = k_dimension_basalt_struck; break;
    case FractureMaterial::concrete: law.dimension = k_dimension_concrete_crushed; break;
    case FractureMaterial::brickwork:
      law.kind = SiteLaw::units;
      law.unit_m = k_modular_brick;
      break;
    case FractureMaterial::annealed_glass:
      law.kind = SiteLaw::radial;
      law.up = Vec3{0.0f, 0.0f, 1.0f};
      break;
    case FractureMaterial::timber:
      // Cracks run along the grain; how much longer than wide a splinter is has no source.
      law.grain_stretch = 0.0f;
      break;
    case FractureMaterial::metal: law.kind = SiteLaw::none; break;
  }
  return law;
}

f64 split_chance(f64 dimension) noexcept {
  // N(> r) ~ r^-D over halvings: a generation has 8p times the blocks of the last at half the size,
  // so 8p = 2^D.
  return det::exp(det::detail::k_ln2 * (dimension - 3.0));
}

f64 graded_blocks_per_top(f64 dimension, u32 levels) noexcept {
  const f64 p = split_chance(dimension);
  f64 generation = 1.0;  // the blocks of this size, broken or not
  f64 whole = 0.0;
  for (u32 m = 0; m < levels; ++m) {
    whole += generation * (1.0 - p);
    generation *= 8.0 * p;
  }
  return whole + generation;
}

const char* refusal_text(Refusal refusal) noexcept {
  switch (refusal) {
    case Refusal::none: return "broken";
    case Refusal::empty_mesh: return "the solid has no triangles, or a stream of another length";
    case Refusal::bad_index: return "an index names no vertex";
    case Refusal::not_finite: return "a position or the law's frame is not a finite number";
    case Refusal::open_mesh: return "the solid is not closed: an edge has one side";
    case Refusal::inside_out: return "the solid encloses no volume, or its triangles face inwards";
    case Refusal::not_convex: return "the solid is not convex: decompose it into convex pieces";
    case Refusal::far_from_origin:
      return "the solid stands too far from its own origin for its size: move it there";
    case Refusal::too_many_facets: return "the solid has more flat faces than max_facets";
    case Refusal::split_attributes:
      return "a flat face carries more than one map of UVs, normals or materials";
    case Refusal::bad_law: return "a field of the law is outside its range";
    case Refusal::law_incomplete:
      return "a field the law needs is zero: no source gives it, so the caller must";
    case Refusal::not_brittle: return "the material bends and tears: it has no brittle law";
    case Refusal::centre_outside: return "the radial law's centre is not inside the solid";
    case Refusal::too_many_chunks:
      return "the law asks for more chunks than max_chunks, or than the kernel's own ceiling";
    case Refusal::too_thin: return "no site can stand min_half_thickness_m inside the solid";
    case Refusal::chunk_too_detailed: return "a chunk has more corners than max_chunk_vertices";
    case Refusal::inconsistent: return "a check of the kernel's own failed";
  }
  return "unknown";
}

}  // namespace engine::fracture
