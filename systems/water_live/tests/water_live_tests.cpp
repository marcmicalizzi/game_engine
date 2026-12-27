// The water_live cases that open no device (docs/subsystems/water_live.md, "Invariants"); the
// reference's cases on the card are tests/water_live_device_tests.cpp.
#include <systems/water_live/device_fall.h>
#include <systems/water_live/device_tiles.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <shaders/water_fall.spv.h>
#include <shaders/water_fall_toe.spv.h>
#include <shaders/water_step.spv.h>
#include <shaders/water_step_wet.spv.h>
#include <shaders/water_tiles.spv.h>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

TEST_CASE("water_live declares a determinism stance") {
  // ADR-0080 decision 11: the card's state is derived until the same bytes are shown across
  // devices, and nothing hashed reads it. One device's same bytes twice is not that.
  CHECK(std::string_view{water_live::k_determinism} == "derived");
}

TEST_CASE("water_live: the mirrored structs keep the shader's offsets") {
  // shaders/water_step.slang reads these fields at these offsets (scalar layout of a push block and
  // of device-address structs).
  CHECK(offsetof(water_live::StepParams, ledger) == 48u);
  CHECK(offsetof(water_live::StepParams, nx) == 56u);
  CHECK(offsetof(water_live::StepParams, flags) == 72u);
  CHECK(offsetof(water_live::StepParams, max_dt) == 92u);
  CHECK(offsetof(water_live::StepParams, source_scale) == 96u);
  CHECK(offsetof(water_live::StepParams, faces_x) == 104u);
  CHECK(offsetof(water_live::StepParams, faces_y) == 112u);
  CHECK(offsetof(water_live::StepParams, edges) == 100u);   // the baked edges' kinds (W251)
  CHECK(offsetof(water_live::StepParams, ghosts) == 120u);  // and their ghosts
  CHECK(offsetof(water_live::WaterPartial, roundoff_m3) == 12u);
  CHECK(offsetof(water_live::WaterPartial, open_m3) == 16u);  // four edges' sums (W228)
  CHECK(offsetof(water_live::WaterLedger, roundoff_hi) == 16u);
  CHECK(offsetof(water_live::WaterLedger, open_hi) == 24u);
  CHECK(offsetof(water_live::WaterLedger, open_lo) == 40u);
  CHECK(offsetof(water_live::WaterLedger, remaining_s) == 56u);
  CHECK(offsetof(water_live::WaterLedger, dt) == 60u);
  CHECK(offsetof(water_live::WaterLedger, steps) == 64u);
  // The carried quantities' block (W193), behind the ledger with room to spare between.
  CHECK(sizeof(water_live::WaterLedger) <= water_live::k_carried_params_at);
  CHECK(water_live::k_carried_params_at == 80u);
  CHECK(offsetof(water_live::CarriedParams, water_density) == 0u);
  CHECK(offsetof(water_live::CarriedParams, front_rise) == 4u);
  CHECK(offsetof(water_live::CarriedParams, pad) == 8u);
  CHECK(offsetof(water_live::CarriedParams, quantity) == 16u);
  CHECK(offsetof(water_live::CarriedQuantity, per_joule) == 0u);
  CHECK(offsetof(water_live::CarriedQuantity, min_speed_m_per_s) == 4u);
  CHECK(offsetof(water_live::CarriedQuantity, decay_s) == 8u);
  CHECK(offsetof(water_live::CarriedQuantity, fronts) == 12u);
  // The shader's own copies of these (water_step.slang, k_carried_fronts, k_carried_standing and
  // k_breaking_rise): a change here is a change there.
  CHECK(water_live::k_carried_fronts == 1u);
  CHECK(water_live::k_carried_standing == 2u);
  CHECK(water_state::k_breaking_rise == 0.65);
  // shaders/water_fall.slang's (W255).
  CHECK(offsetof(water_live::FallParams, side) == 32u);
  CHECK(offsetof(water_live::FallParams, first) == 48u);
  CHECK(offsetof(water_live::FallParams, share) == 64u);
  CHECK(offsetof(water_live::FallParams, per_cell) == 72u);
  CHECK(offsetof(water_live::FallParams, given_m3) == 92u);
  CHECK(offsetof(water_live::FallParams, flags) == 96u);
  CHECK(offsetof(water_live::FallRecord, roundoff_hi) == 48u);
  CHECK(offsetof(water_live::FallRecord, seen_hi) == 56u);
  CHECK(offsetof(water_live::FallRecord, pushes) == 76u);
  // shaders/water_fall_toe.slang's (W377).
  CHECK(offsetof(water_live::FallToeParams, bed) == 32u);
  CHECK(offsetof(water_live::FallToeParams, foot_cells) == 40u);
  CHECK(offsetof(water_live::FallToeParams, toe) == 48u);
  CHECK(offsetof(water_live::FallToeParams, gravity) == 56u);
  CHECK(offsetof(water_live::FallToeParams, per_lip) == 68u);
  CHECK(offsetof(water_live::FallToeParams, direction_x) == 76u);
  // shaders/water_tiles.slang's (W253; its three records' are static_asserts in tile_table.cpp).
  CHECK(offsetof(water_live::TilesParams, list) == 16u);
  CHECK(offsetof(water_live::TilesParams, margin) == 32u);
  CHECK(offsetof(water_live::TilesParams, tick_hi) == 40u);
  CHECK(offsetof(water_live::TilesParams, gravity) == 48u);
  CHECK(offsetof(water_live::TilesParams, settle_floor_m) == 60u);
}

TEST_CASE("water_live: a step that was never created refuses every call") {
  water_live::DeviceStep step;
  std::string error;
  const f64 one[1] = {0.0};
  CHECK_FALSE(step.valid());
  CHECK_FALSE(step.set_bed(one, 0.0, &error));
  CHECK_FALSE(step.run_steps(1, 1.0f, &error));
  CHECK(step.advance(1.0, &error) == 0u);
  CHECK(step.state_hash(&error) == 0u);
  CHECK(step.state_planes() == water_live::k_state_planes);
  f64 out[1] = {0.0};
  CHECK_FALSE(step.write_carried(0, one, &error));
  CHECK_FALSE(step.read_carried(0, out, &error));
  CHECK_FALSE(step.read_dissipation(out, &error));
}

TEST_CASE("water_live: the hash is FNV-1a over the floats' bytes") {
  // FNV-1a's offset basis for no bytes, and a value that moves when one bit does.
  CHECK(water_live::hash_floats({}) == 0xcbf29ce484222325ull);
  const f32 a[2] = {1.0f, 2.0f};
  const f32 b[2] = {1.0f, 2.0000002f};
  CHECK(water_live::hash_floats(a) != water_live::hash_floats(b));
}

static void check_no_contraction(const unsigned char* spirv, usize bytes, const char* module) {
  // `precise` reaches the SPIR-V as NoContraction (decoration 42) on the results it governs, which
  // forbids a driver from fusing a multiply and an add; GLSL.std.450 Fma (instruction 50) would
  // fuse on purpose. Counted over the embedded module (docs/experiments/water-step-on-the-card.md,
  // "The same bytes on every device").
  const usize words = bytes / 4;
  REQUIRE(words > 5);
  auto word = [spirv](usize i) {
    u32 w = 0;
    std::memcpy(&w, spirv + 4 * i, 4);
    return w;
  };
  REQUIRE(word(0) == 0x07230203u);
  u32 no_contraction = 0, float_arith = 0, fma = 0, glsl_set = ~0u;
  std::vector<u32> decorated, results;  // NoContraction targets; float arithmetic results
  for (usize i = 5; i < words;) {
    const u32 head = word(i);
    const u32 count = head >> 16;
    const u32 op = head & 0xffffu;
    if (count == 0 || i + count > words) break;
    if (op == 71 && count >= 3 && word(i + 2) == 42) {  // OpDecorate NoContraction
      ++no_contraction;
      decorated.push_back(word(i + 1));
    }
    // FAdd FSub FMul FDiv, VectorTimesScalar, Dot: each result must carry the decoration.
    if (op == 129 || op == 131 || op == 133 || op == 136 || op == 142 || op == 148) {
      ++float_arith;
      if (count >= 3) results.push_back(word(i + 2));
    }
    if (op == 11) {  // OpExtInstImport: is it GLSL.std.450?
      char name[16] = {};
      std::memcpy(name, spirv + 4 * (i + 2), count > 2 ? 12 : 0);
      if (std::string_view{name}.starts_with("GLSL.std.450")) glsl_set = word(i + 1);
    }
    if (op == 12 && count >= 5 && word(i + 3) == glsl_set && word(i + 4) == 50) ++fma;
    i += count;
  }
  MESSAGE(std::string_view{module} << ": " << float_arith << " float add/sub/mul/div, "
                                   << no_contraction << " NoContraction decorations, " << fma
                                   << " Fma");
  // `-fp-mode precise` decorates every float add, subtract, multiply and divide (and a few more
  // results), so there are at least as many decorations as those operations.
  CHECK(float_arith > 0u);
  CHECK(no_contraction >= float_arith);
  std::sort(decorated.begin(), decorated.end());
  u32 undecorated = 0;
  for (const u32 id : results)
    if (!std::binary_search(decorated.begin(), decorated.end(), id)) ++undecorated;
  CHECK(undecorated == 0u);
  CHECK(fma == 0u);
}

TEST_CASE("water_live: the step's SPIR-V forbids contraction and asks for no fused multiply-add") {
  check_no_contraction(shaders::k_water_step_spirv, shaders::k_water_step_spirv_size,
                       "water_step.spv");
}

TEST_CASE("water_live: the wet workgroups' SPIR-V forbids contraction as the step's does") {
  // The step's lines again in a module of their own (W403), under the same flag.
  check_no_contraction(shaders::k_water_step_wet_spirv, shaders::k_water_step_wet_spirv_size,
                       "water_step_wet.spv");
}

TEST_CASE("water_live: the fall ring's SPIR-V forbids contraction as the step's does") {
  // An entry's split is exact only with no fused multiply-add (W255).
  check_no_contraction(shaders::k_water_fall_spirv, shaders::k_water_fall_spirv_size,
                       "water_fall.spv");
  // And the toe's push is the same bits on every device for the same reason (W377).
  check_no_contraction(shaders::k_water_fall_toe_spirv, shaders::k_water_fall_toe_spirv_size,
                       "water_fall_toe.spv");
}

TEST_CASE("water_live: the tiles' SPIR-V forbids contraction as the step's does") {
  // A check's record is the same bits on every device, and read_tile's on the CPU (W253).
  check_no_contraction(shaders::k_water_tiles_spirv, shaders::k_water_tiles_spirv_size,
                       "water_tiles.spv");
}
