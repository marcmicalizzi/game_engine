// Wet ground's scene half (roadmap S99; docs/subsystems/water.md, "Channels"): a channel's bank
// records as the renderer's reader writes them — the fringe of the bank's material from the pinned
// table, the spray band of the stretch's regime — and the banks' tree, which must find at every
// point what testing every stretch finds. No device.

#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/wet_ground.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// The saturation of every stretch tested one by one, with the traversal's own formula: the tree's
// answer must be this.
f32 every_stretch(const Vector<gfx::WaterShore>& leaves, Vec3 local) {
  f32 best = 0.0f;
  for (const gfx::WaterShore& leaf : leaves) {
    Vector<gfx::WaterShore> one;
    one.push_back(leaf);
    best = std::max(best, gfx::bank_tree_saturation(one, local, 0));
  }
  return best;
}

}  // namespace

TEST_CASE("water banks: a channel's stretches carry its bank's fringe and its regime's spray") {
  const test::TempDir tmp("water_banks_records");
  const std::string path = tmp.path() + "/scene.json";
  {
    std::ofstream out(path, std::ios::binary);
    // The brook of channel_scene_tests, solved by the same closed forms (S106): the first stretch
    // from Froude 0.93 to the critical crest (not past 1 at either end), the second ending at
    // Froude 1.73 (the steep reach's normal depth, 0.35 m at a slope of 0.067), and a third that
    // falls 3 m: its lip the steep reach's last station, its foot Rand's drop for h = 3 m and
    // y_c = (1.124^2 / g)^(1/3) = 0.505 m, 4.30 h (y_c / h)^0.81 = 3.05 m on, 0.167 m deep at
    // 6.73 m/s.
    out << R"({
  "format": "engine.scene.v1",
  "name": "banks-test",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0},
  "water_channels": [{"name": "brook",
    "points": [[-12, 2.0, 4], [0, 1.8, 4], [12, 1.0, 4], [15.05, -2.0, 4]],
    "width_m": [3, 3, 2.74, 2.74], "depth_m": [0.5, 0.4755, 0.35, 0.167],
    "slope": [0.017, 0.03, 0.067, 0.067], "discharge_m3s": [3.08, 3.08, 3.08, 3.08],
    "speed_mps": [2.053, 2.159, 3.213, 6.73], "froude": [0.927, 1.0, 1.734, 5.26],
    "wet_left_m": [1.5, 1.5, 1.37, 1.37], "wet_right_m": [1.5, 1.5, 1.37, 1.37],
    "flags": [0, 1, 32, 64], "seed": 3}]
}
)";
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  const SceneWater* channel = nullptr;
  u32 instance = ~0u;
  for (u32 i = 0; i < desc.instances.size(); ++i) {
    const u32 m = desc.instances[i].mesh;
    if (m < desc.mesh_info.size() && desc.mesh_info[m].water.has_value() &&
        desc.mesh_info[m].water->channel) {
      channel = &*desc.mesh_info[m].water;
      instance = i;
    }
  }
  REQUIRE(channel != nullptr);
  REQUIRE(channel->banks.size() == 3u);
  const f32 fringe = gfx::capillary_fringe_m(gfx::k_bank_default);
  CHECK(fringe == doctest::Approx(0.428));  // fine sand, Lane and Washburn via Lohman
  CHECK(channel->banks[0].wet_m == fringe);
  CHECK(channel->banks[1].wet_m == fringe + gfx::k_spray_rapid_m);
  CHECK(channel->banks[2].wet_m == doctest::Approx(fringe + std::min(gfx::k_spray_fall_share * 3.0f,
                                                                     gfx::k_spray_fall_max_m)));
  // Local to where the instance stands: its origin plus its offset.
  const SceneInstance& at = desc.instances[instance];
  const f64 x0 = at.origin.x + static_cast<f64>(at.transform.position.x);
  const f64 y0 = at.origin.y + static_cast<f64>(at.transform.position.y);
  const f64 z0 = at.origin.z + static_cast<f64>(at.transform.position.z);
  CHECK(static_cast<f64>(channel->banks[0].stretch_a.x) == doctest::Approx(-12.0 - x0));
  CHECK(static_cast<f64>(channel->banks[0].stretch_a.y) == doctest::Approx(4.0 - z0));
  CHECK(static_cast<f64>(channel->banks[0].stretch_a.z) == doctest::Approx(2.0 - y0));
  CHECK(channel->banks[0].stretch_a.w == 1.5f);
  CHECK(channel->banks[1].stretch_b.w == 1.37f);  // half the solved wet reach
  for (const gfx::WaterShore& bank : channel->banks) {
    CHECK(bank.material == 0xffffffffu);  // never a body's record
    CHECK(bank.run_up_m == 0.0f);         // no swash
  }
}

TEST_CASE("water banks: the fringe table is Lane and Washburn's, by the pack's role") {
  CHECK(gfx::capillary_fringe_m(gfx::BankMaterial::Gravel) == 0.025f);
  CHECK(gfx::capillary_fringe_m(gfx::BankMaterial::CoarseSand) == 0.135f);
  CHECK(gfx::capillary_fringe_m(gfx::BankMaterial::Sand) == 0.246f);
  CHECK(gfx::capillary_fringe_m(gfx::BankMaterial::FineSand) == 0.428f);
  CHECK(gfx::capillary_fringe_m(gfx::BankMaterial::Silt) == 1.055f);
  CHECK(gfx::bank_material_of_role("gravel") == gfx::BankMaterial::Gravel);
  CHECK(gfx::bank_material_of_role("sand") == gfx::BankMaterial::Sand);
  CHECK(gfx::bank_material_of_role("soil") == gfx::k_bank_default);
  CHECK(gfx::bank_material_of_role("silt") == gfx::BankMaterial::Silt);
  // Finer grains hold water higher.
  for (u8 m = 1; m < 5; ++m)
    CHECK(gfx::k_capillary_fringe_m[m] > gfx::k_capillary_fringe_m[m - 1]);
}

TEST_CASE("water banks: the tree finds what testing every stretch finds, and little far away") {
  // A meandering channel of 3,000 stretches 3 m long falling 1 m in 100, and a second crossing it.
  Vector<gfx::WaterShore> leaves;
  const auto add = [&](Vec3 a, Vec3 b, f32 half, f32 fringe) {
    gfx::WaterShore r;
    r.wet_m = fringe;
    r.material = 0xffffffffu;
    r.stretch_a = Vec4{a.x, a.z, a.y, half};
    r.stretch_b = Vec4{b.x, b.z, b.y, half};
    const f32 grow = half + gfx::k_bank_run * fringe;  // as channel_bank_records grows it
    r.lo = Vec2{std::min(a.x, b.x) - grow, std::min(a.z, b.z) - grow};
    r.hi = Vec2{std::max(a.x, b.x) + grow, std::max(a.z, b.z) + grow};
    leaves.push_back(r);
  };
  Vec3 p{0.0f, 50.0f, 0.0f};
  for (u32 i = 0; i < 3000; ++i) {
    const f32 heading = 0.6f * std::sin(0.013f * static_cast<f32>(i));
    const Vec3 q{p.x + 3.0f * std::cos(heading), p.y - 0.03f, p.z + 3.0f * std::sin(heading)};
    add(p, q, 1.5f, i % 7 == 0 ? 0.678f : 0.428f);
    p = q;
  }
  for (u32 i = 0; i < 200; ++i) {
    const Vec3 a{4000.0f, 20.0f, -300.0f + 3.0f * static_cast<f32>(i)};
    add(a, Vec3{a.x, a.y - 0.02f, a.z + 3.0f}, 1.0f, 0.246f);
  }
  Vector<gfx::WaterShore> buffer;
  gfx::WaterShore body;  // a body's record first, as the GPU scene writes them
  buffer.push_back(body);
  Vector<gfx::WaterShore> sorted = leaves;
  gfx::build_bank_tree(sorted, 7u, 3u, buffer);
  CHECK(buffer.size() == 1u + 2u * leaves.size() - 1u);
  u32 mismatches = 0, wet = 0, far_visits = 0, far_points = 0;
  u32 state = 12345u;
  const auto next = [&]() {
    state = state * 1664525u + 1013904223u;
    return static_cast<f32>(state >> 8) / 16777216.0f;
  };
  for (u32 k = 0; k < 4000; ++k) {
    // Half the points near the channel's line (heights about its surface), half anywhere.
    const u32 at = static_cast<u32>(next() * 3199.0f);
    const gfx::WaterShore& s = leaves[at];
    Vec3 local;
    if (k % 2 == 0) {
      local = Vec3{s.stretch_a.x + (next() - 0.5f) * 12.0f, s.stretch_a.z + (next() - 0.3f) * 1.5f,
                   s.stretch_a.y + (next() - 0.5f) * 12.0f};
    } else {
      local = Vec3{(next() - 0.25f) * 9000.0f, (next() - 0.5f) * 200.0f, (next() - 0.5f) * 3000.0f};
    }
    u32 visits = 0;
    const f32 tree = gfx::bank_tree_saturation(buffer, local, 1u, &visits);
    const f32 brute = every_stretch(leaves, local);
    if (tree != brute) ++mismatches;
    if (brute > 0.0f) ++wet;
    if (k % 2 == 1 && brute == 0.0f) {
      far_visits += visits;
      ++far_points;
    }
  }
  MESSAGE("banks' tree: " << wet << " wet points of 4000; far points visit "
                          << (far_points ? far_visits / far_points : 0) << " records on average");
  CHECK(mismatches == 0u);
  CHECK(wet > 500u);
  REQUIRE(far_points > 0u);
  CHECK(far_visits / far_points < 64u);  // of 6,399 records
}

// **The wet ground's mask** (R324; water.md, "The wet ground's mask"): every point inside a
// record's box reaches the mask, at the box's edges and corners included: a box whose low edges sit
// just past a cell's edge and whose high edges lie on one, and a bank's square across four cells'
// corner. The mask leaves the cells no box touches clear. Fails when the touch test is narrowed by
// one cell at either end (the low corner falls in a clear cell, or the high one does).
TEST_CASE("water banks: the wet ground's mask reaches every point a record's box holds") {
  // Two small boxes far apart set the grid: 2 m cells (the floor; 400.5 m over 2047 is less), its
  // corner at (-0.25, -0.25), the low box's corner less the margin.
  Vector<gfx::WetMaskBox> boxes;
  boxes.push_back(gfx::WetMaskBox{Vec2{0.0f, 0.0f}, Vec2{4.0f, 4.0f}});
  boxes.push_back(gfx::WetMaskBox{Vec2{396.0f, 396.0f}, Vec2{400.0f, 400.0f}});
  // A body's box: low edges half a metre past cell 40's edge, high edges on cell 60's.
  boxes.push_back(gfx::WetMaskBox{Vec2{80.25f, 80.25f}, Vec2{119.75f, 119.75f}});
  // A bank's square, a metre a side round the corner of cells 99 and 100 on both axes.
  boxes.push_back(gfx::WetMaskBox{Vec2{199.25f, 199.25f}, Vec2{200.25f, 200.25f}});
  gfx::WetMask mask;
  Vector<u32> bits;
  gfx::build_wet_mask(boxes, 5u, false, mask, bits);
  REQUIRE(mask.inv_cell == 0.5f);
  CHECK(mask.origin.x == -0.25f);
  CHECK(mask.origin.y == -0.25f);
  CHECK(mask.reference == 5u);
  CHECK(mask.width == 201u);
  CHECK(mask.height == 201u);
  CHECK(bits.size() == (201u * 201u + 31u) / 32u);
  // The edges land where the case says (the shader's arithmetic).
  CHECK(gfx::wet_mask_cell(80.25f, mask.origin.x, mask.inv_cell) == 40.0f);
  CHECK(gfx::wet_mask_cell(119.75f, mask.origin.x, mask.inv_cell) == 60.0f);
  CHECK(gfx::wet_mask_cell(199.25f, mask.origin.x, mask.inv_cell) == 99.0f);
  CHECK(gfx::wet_mask_cell(200.25f, mask.origin.x, mask.inv_cell) == 100.0f);
  u32 missed = 0, points = 0;
  for (const gfx::WetMaskBox& b : boxes) {
    f32 xs[9], zs[9];
    for (u32 k = 0; k < 9; ++k) {
      const f32 t = static_cast<f32>(k) / 8.0f;
      xs[k] = k == 8 ? b.hi.x : b.lo.x + (b.hi.x - b.lo.x) * t;
      zs[k] = k == 8 ? b.hi.y : b.lo.y + (b.hi.y - b.lo.y) * t;
    }
    for (const f32 x : xs) {
      for (const f32 z : zs) {
        ++points;
        if (!gfx::wet_mask_reaches(mask, bits, Vec2{x, z})) ++missed;
      }
    }
  }
  CHECK(points == 4u * 81u);
  CHECK(missed == 0u);
  // Tight: a cell and a half past the body's box, and between the boxes, nothing reaches; most
  // cells are clear. The body's box touches cells 40 to 60 on each axis.
  CHECK_FALSE(gfx::wet_mask_reaches(mask, bits, Vec2{123.0f, 100.0f}));
  CHECK_FALSE(gfx::wet_mask_reaches(mask, bits, Vec2{100.0f, 76.0f}));
  CHECK_FALSE(gfx::wet_mask_reaches(mask, bits, Vec2{300.0f, 300.0f}));
  CHECK_FALSE(gfx::wet_mask_reaches(mask, bits, Vec2{-5.0f, 2.0f}));  // off the grid
  CHECK(mask.cells_set == 3u * 3u + 3u * 3u + 21u * 21u + 2u * 2u);
  // `empty` (a measurement): the same grid, every cell clear.
  gfx::WetMask none;
  Vector<u32> clear;
  gfx::build_wet_mask(boxes, 5u, true, none, clear);
  CHECK(none.width == mask.width);
  CHECK(none.cells_set == 0u);
  CHECK_FALSE(gfx::wet_mask_reaches(none, clear, Vec2{100.0f, 100.0f}));
  // No box, no mask: every point walks.
  gfx::WetMask empty_set;
  Vector<u32> no_bits;
  gfx::build_wet_mask(Vector<gfx::WetMaskBox>{}, 0u, false, empty_set, no_bits);
  CHECK(empty_set.width == 0u);
  CHECK(gfx::wet_mask_reaches(empty_set, no_bits, Vec2{1e6f, -1e6f}));
}

// A body's box is moved into the mask's frame by its instance's place (`wet_mask_boxes`): a point
// inside the body's box, seen from the reference instance three cells and 10.5 m away, reaches; the
// banks' tree's nodes mark nothing; and the buffer carries the records, the header and the words.
TEST_CASE("water banks: the wet ground's mask holds a body in another instance's frame") {
  Vector<gfx::InstanceDesc> instances(2);
  instances[1].cell = Vec3i{3, 0, -2};
  instances[1].rows[0].w = 10.5f;
  instances[1].rows[2].w = -7.25f;
  Vector<gfx::WaterShore> shores;
  gfx::WaterShore body;
  body.instance = 1;
  body.lo = Vec2{-6.0f, -6.0f};
  body.hi = Vec2{6.0f, 6.0f};
  shores.push_back(body);
  gfx::WaterShore node;  // a tree node over all the world: steers, marks nothing
  node.lo = Vec2{-5000.0f, -5000.0f};
  node.hi = Vec2{5000.0f, 5000.0f};
  node.stretch_a = Vec4{0.0f, 1.0f, 0.0f, -1.0f};
  shores.push_back(node);
  gfx::WaterShore leaf;
  leaf.lo = Vec2{-30.0f, 40.0f};
  leaf.hi = Vec2{-20.0f, 50.0f};
  leaf.stretch_a = Vec4{-25.0f, 45.0f, 0.0f, 1.5f};
  shores.push_back(leaf);
  Vector<gfx::WetMaskBox> boxes;
  gfx::wet_mask_boxes(shores, instances, 0u, boxes);
  REQUIRE(boxes.size() == 2u);
  const f32 dx = 3.0f * 64.0f + 10.5f, dz = -2.0f * 64.0f - 7.25f;
  CHECK(boxes[0].lo.x == -6.0f + dx);
  CHECK(boxes[0].hi.y == 6.0f + dz);
  gfx::WetMask mask;
  Vector<u32> bits;
  gfx::build_wet_mask(boxes, 0u, false, mask, bits);
  for (const f32 x : {-6.0f, 0.0f, 6.0f})
    for (const f32 z : {-6.0f, 0.0f, 6.0f})
      CHECK(gfx::wet_mask_reaches(mask, bits, Vec2{x + dx, z + dz}));
  CHECK(gfx::wet_mask_reaches(mask, bits, Vec2{-20.0f, 50.0f}));
  CHECK_FALSE(gfx::wet_mask_reaches(mask, bits, Vec2{0.0f, 0.0f}));  // the node's middle
  Vector<u8> bytes;
  gfx::shore_buffer_bytes(shores, mask, bits, bytes);
  REQUIRE(bytes.size() == 3u * sizeof(gfx::WaterShore) + sizeof(gfx::WetMask) + bits.size() * 4u);
  gfx::WetMask back;
  std::memcpy(&back, bytes.data() + 3u * sizeof(gfx::WaterShore), sizeof(back));
  CHECK(back.width == mask.width);
  CHECK(back.cells_set == mask.cells_set);
  CHECK(std::memcmp(bytes.data() + 3u * sizeof(gfx::WaterShore) + sizeof(gfx::WetMask), bits.data(),
                    bits.size() * 4u) == 0);
}
