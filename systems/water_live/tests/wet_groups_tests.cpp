// The wet workgroups' rule without a device (roadmap W403; docs/subsystems/water_live.md, "Only the
// wet workgroups"): the rule itself; that it leaves out no workgroup whose cells the reference
// changes; what the two modules hold; and what is refused. The card's list is held to this rule,
// and its bytes to the whole grid's, by tests/wet_groups_device_tests.cpp.
#include "wet_group_scenes.h"

#include <domain/gfx/device.h>
#include <domain/water_state/water_state.h>
#include <foundation/tunables/tunables.h>
#include <systems/water_live/water_live.h>
#include <systems/water_live/wet_groups.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <shaders/water_step.spv.h>
#include <shaders/water_step_wet.spv.h>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::group_runs;
using water_live::k_wet_any;
using water_live::k_wet_east;
using water_live::k_wet_north;
using water_live::k_wet_south;
using water_live::k_wet_west;
using water_live_test::k_scene_dt;
using water_live_test::WetScene;

namespace {

// Each workgroup's occupancy of the reference's state.
std::vector<u32> occupancy(const water_state::Solver& solver, u32 groups) {
  const u32 nx = solver.config().nx;
  const u32 ny = solver.config().ny;
  std::vector<f64> planes(solver.depth().begin(), solver.depth().end());
  planes.insert(planes.end(), solver.momentum_x().begin(), solver.momentum_x().end());
  planes.insert(planes.end(), solver.momentum_y().begin(), solver.momentum_y().end());
  std::vector<u32> bits(groups, 0u);
  water_live::add_occupancy<f64>(nx, ny, planes, bits);
  return bits;
}

// Whether every cell of a workgroup is at rest at zero.
bool zero_group(const water_state::Solver& solver, u32 group) {
  const u32 nx = solver.config().nx;
  const u32 ny = solver.config().ny;
  const u32 across = water_live::wet_groups_along(nx);
  const u32 x0 = group % across * water_live::k_wet_group_side;
  const u32 y0 = group / across * water_live::k_wet_group_side;
  for (u32 y = y0; y < std::min(y0 + water_live::k_wet_group_side, ny); ++y) {
    for (u32 x = x0; x < std::min(x0 + water_live::k_wet_group_side, nx); ++x) {
      const usize i = usize{y} * nx + x;
      if (solver.depth()[i] != 0.0 || solver.momentum_x()[i] != 0.0 ||
          solver.momentum_y()[i] != 0.0)
        return false;
    }
  }
  return true;
}

struct Skips {
  u32 first = 0;         // workgroups due at the first step
  u32 last = 0;          // and at the last
  u64 left_out = 0;      // workgroup-steps the rule left out
  u32 wrong = 0;         // of them, those whose cells were not zero before and after the step
  u32 by_neighbour = 0;  // workgroups dry before a step, wet after it, with no input of their own
};

// The reference over a scene, the rule asked before every step. `ghosts`: a word a workgroup, not
// zero beside a side that brings water in; empty: none.
Skips follow(const WetScene& s, std::span<const u32> ghosts,
             const std::array<f64, water_state::k_edge_count>& level) {
  water_state::Solver solver(s.config);
  std::copy(s.h.begin(), s.h.end(), solver.depth().begin());
  std::copy(s.hu.begin(), s.hu.end(), solver.momentum_x().begin());
  std::copy(s.hv.begin(), s.hv.end(), solver.momentum_y().begin());
  const u32 groups = water_live_test::groups_of(s);
  const u32 across = water_live::wet_groups_along(s.config.nx);
  std::vector<u32> inputs(groups, 0u);
  std::vector<u32> list(groups, 0u);
  Skips out;
  for (u32 step = 0; step < s.steps; ++step) {
    water_state::Inputs in;
    in.bed_m = s.bed;
    in.manning = s.manning;
    in.edge_level_m = level;
    if (!s.source.empty() && step >= s.source_from) {
      in.source_m_per_s = s.source;
      for (usize i = 0; i < s.source.size(); ++i) {
        const u32 x = static_cast<u32>(i % s.config.nx) / water_live::k_wet_group_side;
        const u32 y = static_cast<u32>(i / s.config.nx) / water_live::k_wet_group_side;
        if (!(s.source[i] <= 0.0)) inputs[y * across + x] = 1u;
      }
    }
    const std::vector<u32> here = occupancy(solver, groups);
    // The reference keeps one copy, so there is no older one to write over: `before` is `here`.
    const u32 due = water_live::mark_groups(across, here, here, inputs, ghosts, list);
    std::vector<char> runs(groups, 0);
    for (u32 k = 0; k < due; ++k)
      runs[list[k]] = 1;
    std::vector<char> was_zero(groups, 0);
    for (u32 g = 0; g < groups; ++g)
      was_zero[g] = static_cast<char>(zero_group(solver, g));
    REQUIRE(solver.step(in, k_scene_dt) == k_scene_dt);
    for (u32 g = 0; g < groups; ++g) {
      const bool zero = zero_group(solver, g);
      if (runs[g] == 0) {
        ++out.left_out;
        if (was_zero[g] == 0 || !zero) ++out.wrong;
      } else if (was_zero[g] != 0 && !zero && inputs[g] == 0u) {
        ++out.by_neighbour;
      }
    }
    if (step == 0) out.first = due;
    out.last = due;
  }
  return out;
}

// The names of a module's entry points, in order (OpEntryPoint, 15: model, id, name, interface).
std::vector<std::string> entry_points(const unsigned char* spirv, usize bytes) {
  const usize words = bytes / 4;
  const auto word = [spirv](usize i) {
    u32 w = 0;
    std::memcpy(&w, spirv + 4 * i, 4);
    return w;
  };
  std::vector<std::string> names;
  for (usize i = 5; i < words;) {
    const u32 count = word(i) >> 16;
    if (count == 0 || i + count > words) break;
    if ((word(i) & 0xffffu) == 15u && count > 3) {
      std::string name;
      for (usize b = 4 * (i + 3); b < 4 * (i + count) && spirv[b] != 0; ++b)
        name.push_back(static_cast<char>(spirv[b]));
      names.push_back(name);
    }
    i += count;
  }
  std::sort(names.begin(), names.end());
  return names;
}

// How many ids or members of a module are said to alias nothing: OpDecorate (71) or
// OpMemberDecorate (72) with Restrict (19) or RestrictPointer (5355).
u32 restricted(const unsigned char* spirv, usize bytes) {
  const usize words = bytes / 4;
  const auto word = [spirv](usize i) {
    u32 w = 0;
    std::memcpy(&w, spirv + 4 * i, 4);
    return w;
  };
  u32 found = 0;
  for (usize i = 5; i < words;) {
    const u32 count = word(i) >> 16;
    const u32 op = word(i) & 0xffffu;
    if (count == 0 || i + count > words) break;
    const u32 at = op == 71u ? 2u : op == 72u ? 3u : 0u;
    if (at != 0u && count > at && (word(i + at) == 19u || word(i + at) == 5355u)) ++found;
    i += count;
  }
  return found;
}

}  // namespace

TEST_CASE("water_live: wet workgroups: the rule") {
  // Nothing anywhere: not run. Then each thing that makes a workgroup run, alone.
  CHECK_FALSE(group_runs(0, 0, 0, 0, 0, 0, 0, false));
  CHECK(group_runs(k_wet_any, 0, 0, 0, 0, 0, 0, false));
  CHECK(group_runs(0, k_wet_any, 0, 0, 0, 0, 0, false));  // an older copy to be written over
  CHECK(group_runs(0, 0, water_live::k_flag_source, 0, 0, 0, 0, false));
  CHECK(group_runs(0, 0, water_live::k_flag_feet, 0, 0, 0, 0, false));
  CHECK(group_runs(0, 0, 0, 0, 0, 0, 0, true));
  // A neighbour's water counts where it stands against this workgroup, and nowhere else.
  const u32 facing[4] = {k_wet_east, k_wet_west, k_wet_north, k_wet_south};
  for (u32 side = 0; side < 4; ++side) {
    CAPTURE(side);
    u32 from[4] = {};
    from[side] = k_wet_any | facing[side];
    CHECK(group_runs(0, 0, 0, from[0], from[1], from[2], from[3], false));
    from[side] = water_live::k_wet_all & ~facing[side];
    CHECK_FALSE(group_runs(0, 0, 0, from[0], from[1], from[2], from[3], false));
  }
}

TEST_CASE("water_live: wet workgroups: a value's place gives its workgroup's bits") {
  // 40 by 20 cells: 3 by 2 workgroups, the last column 8 cells wide and the last row 4 high.
  constexpr u32 nx = 40;
  constexpr u32 ny = 20;
  const auto bits_of = [&](u32 x, u32 y, usize plane, f32 value) {
    std::vector<f32> planes(usize{4} * nx * ny, 0.0f);
    planes[plane * nx * ny + usize{y} * nx + x] = value;
    std::vector<u32> bits(6, 0u);
    water_live::add_occupancy<f32>(nx, ny, planes, bits);
    return bits;
  };
  CHECK(bits_of(5, 5, 0, 1.0f) == std::vector<u32>{k_wet_any, 0, 0, 0, 0, 0});
  CHECK(bits_of(15, 15, 0, 1.0f) ==
        std::vector<u32>{k_wet_any | k_wet_east | k_wet_north, 0, 0, 0, 0, 0});
  CHECK(bits_of(16, 16, 0, 1.0f) ==
        std::vector<u32>{0, 0, 0, 0, k_wet_any | k_wet_west | k_wet_south, 0});
  // The last cells of a side that ends inside a workgroup face nothing.
  CHECK(bits_of(39, 19, 0, 1.0f) == std::vector<u32>{0, 0, 0, 0, 0, k_wet_any});
  // A depth too small to be wet is a depth; a momentum or a remainder with no depth keeps its own
  // workgroup and reaches no other; a zero's sign is a bit.
  CHECK(bits_of(15, 5, 0, 1e-20f) == std::vector<u32>{k_wet_any | k_wet_east, 0, 0, 0, 0, 0});
  CHECK(bits_of(15, 5, 1, 1.0f) == std::vector<u32>{k_wet_any, 0, 0, 0, 0, 0});
  CHECK(bits_of(15, 5, 3, 1e-9f) == std::vector<u32>{k_wet_any, 0, 0, 0, 0, 0});
  CHECK(bits_of(5, 5, 2, -0.0f) == std::vector<u32>{k_wet_any, 0, 0, 0, 0, 0});
}

TEST_CASE("water_live: wet workgroups: the rule leaves out no workgroup the reference changes") {
  // The claim the form rests on, in the scheme's own arithmetic and with no card: a workgroup the
  // rule leaves out holds nothing before the step and nothing after it.
  for (const WetScene& s : water_live_test::wet_scenes()) {
    CAPTURE(s.name);
    const Skips k = follow(s, {}, {});
    MESSAGE(std::string(s.name) << ": due " << k.first << " at the first step and " << k.last
                                << " at the last of " << water_live_test::groups_of(s) << "; "
                                << k.left_out << " left out, " << k.by_neighbour
                                << " wetted from beside");
    CHECK(k.wrong == 0u);
    CHECK(k.left_out > 0u);
  }
  // By hand: the dam's water stands in two of five columns of workgroups, three rows of them; it is
  // in more at the end. The rain falls in one workgroup and nothing is due before it.
  const Skips dam = follow(water_live_test::dam_break(), {}, {});
  CHECK(dam.first == 6u);
  CHECK(dam.last > dam.first);
  CHECK(dam.by_neighbour > 0u);
  CHECK(follow(water_live_test::rain_on_dry(), {}, {}).first == 0u);
  // The body drains, and then no workgroup is due.
  const Skips drained = follow(water_live_test::draining(), {}, {});
  CHECK(drained.first > 0u);
  CHECK(drained.last == 0u);
}

TEST_CASE("water_live: wet workgroups: water crosses a workgroup's edge in one step") {
  // One cell of water at (15, 15) of 48 by 48: due are its own workgroup, the one to the east and
  // the one to the north, and not the one across the corner. A rule that asked only after a
  // workgroup's own cells would leave the two dry.
  WetScene s = water_live_test::crossing();
  s.steps = 1;
  const Skips one = follow(s, {}, {});
  CHECK(one.first == 3u);
  CHECK(one.wrong == 0u);
  CHECK(one.by_neighbour == 2u);
}

TEST_CASE("water_live: wet workgroups: a side that brings water in is an input") {
  // A dry floor beside a stage of 0.2 m along the east: the three workgroups against it are due
  // from the first step, and water is in them after it.
  WetScene s = water_live_test::dry_scene("a stage beside dry ground", 48, 48, 40);
  s.config.edges.east = water_state::Edge::stage;
  const std::vector<u32> ghosts{0, 0, 1, 0, 0, 1, 0, 0, 1};
  const Skips in = follow(s, ghosts, {0.0, 0.2, 0.0, 0.0});
  CHECK(in.first == 3u);
  CHECK(in.wrong == 0u);
  CHECK(in.by_neighbour >= 3u);
  CHECK(in.left_out > 0u);
}

TEST_CASE("water_live: wet workgroups: how large a grid the form runs") {
  // An indirect dispatch's x, 65,535 on every device: 4,096 cells a side are 65,536 workgroups, one
  // too many, and that grid steps every cell.
  CHECK(water_live::wet_groups_along(1) == 1u);
  CHECK(water_live::wet_groups_along(16) == 1u);
  CHECK(water_live::wet_groups_along(17) == 2u);
  CHECK(water_live::wet_groups_fit(1024, 1024));
  CHECK(water_live::wet_groups_fit(4080, 4096));
  CHECK_FALSE(water_live::wet_groups_fit(4096, 4096));
}

TEST_CASE("water_live: wet workgroups: the form is off, and what it cannot keep is refused") {
  CHECK_FALSE(water_live::StepOptions{}.wet_groups);
  const tunables::Tunable* named = tunables::find("water_live.step.wet_groups");
  REQUIRE(named != nullptr);
  CHECK(named->is_default());
  // Refused before the device is touched: this one was never opened.
  gfx::Device device;
  water_state::Config config;
  config.nx = 32;
  config.ny = 32;
  water_live::StepOptions options;
  options.wet_groups = true;
  options.stored_faces = true;
  water_live::DeviceStep step;
  std::string error;
  CHECK_FALSE(step.create(device, config, options, &error));
  CHECK(error.find("stored faces") != std::string::npos);
  options.stored_faces = false;
  for (const f64 dry : {0.0, 1e-60, -1.0}) {
    CAPTURE(dry);
    config.dry_depth_m = dry;
    error.clear();
    CHECK_FALSE(step.create(device, config, options, &error));
    CHECK(error.find("dry depth") != std::string::npos);
  }
  CHECK_FALSE(step.runs_wet_groups());
  u32 ran = 7;
  std::vector<u32> words(16, 0u);
  CHECK_FALSE(step.read_wet_groups(words, ran, &error));
  CHECK(ran == 7u);
}

TEST_CASE("water_live: wet workgroups: a module of its own beside the plain one") {
  // The plain module holds the entries it held and nothing of the form; the form's holds the pass
  // that lists the workgroups as well.
  const std::vector<std::string> plain{"dt_main",      "edges_main", "faces_x_main",
                                       "faces_y_main", "prime_main", "update_main"};
  const std::vector<std::string> wet{"dt_main",   "edges_main", "faces_x_main", "faces_y_main",
                                     "mark_main", "prime_main", "update_main"};
  CHECK(entry_points(shaders::k_water_step_spirv, shaders::k_water_step_spirv_size) == plain);
  CHECK(entry_points(shaders::k_water_step_wet_spirv, shaders::k_water_step_wet_spirv_size) == wet);
  // update_main reads back, through a second pointer, planes it may have written through the first:
  // no pointer of the module may be promised to alias nothing.
  CHECK(restricted(shaders::k_water_step_wet_spirv, shaders::k_water_step_wet_spirv_size) == 0u);
}
