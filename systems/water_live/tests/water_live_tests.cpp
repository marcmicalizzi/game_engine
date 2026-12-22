// The water_live cases that open no device (docs/subsystems/water_live.md, "Invariants"); the
// reference's cases on the card are tests/water_live_device_tests.cpp.
#include <systems/water_live/device_fall.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <shaders/water_fall.spv.h>
#include <shaders/water_step.spv.h>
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
  CHECK(offsetof(water_live::StepParams, push_cap_m) == 68u);  // the push's cap (W309)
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

TEST_CASE("water_live: the push's cap at its default is the cell's width to the bit") {
  // W309: the card's cap is the reference's product, rounded once. At one cell it must be the very
  // float the step read before it had a cap of its own (StepParams::cell_m), so no byte of the
  // default moves; without a cap it is the largest float and never an infinity.
  water_state::Config config;
  CHECK(config.push_cap_cells == 1.0);
  for (const f64 cell : {0.25, 0.5, 0.1, 1.0 / 3.0, 0.02, 2.0}) {
    CAPTURE(cell);
    config.cell_m = cell;
    config.push_cap_cells = 1.0;
    const f32 cap = water_live::push_cap_m(config);
    const f32 width = static_cast<f32>(cell);
    CHECK(std::memcmp(&cap, &width, sizeof cap) == 0);
    config.push_cap_cells = 0.57735026918962573;  // tan 30 degrees
    CHECK(water_live::push_cap_m(config) == static_cast<f32>(cell * 0.57735026918962573));
    config.push_cap_cells = 0.0;
    CHECK(water_live::push_cap_m(config) == 0.0f);
    config.push_cap_cells = std::numeric_limits<f64>::infinity();
    CHECK(water_live::push_cap_m(config) == std::numeric_limits<f32>::max());
  }
}

TEST_CASE("water_live: a step refuses what the card does not run before it touches the device") {
  gfx::Device never_opened;  // not const: a const object needs a user-given constructor
  water_state::Config config;
  config.nx = 4;
  config.ny = 4;
  water_live::DeviceStep step;
  std::string error;
  config.friction_full_implicit = true;  // W264's form is the reference's alone
  CHECK_FALSE(step.create(never_opened, config, water_live::StepOptions{}, &error));
  CHECK(error == "water_live: the card runs the reference's default friction only");
  config.friction_full_implicit = false;
  for (const f64 cap : {-1.0, std::numeric_limits<f64>::quiet_NaN()}) {  // W309
    CAPTURE(cap);
    config.push_cap_cells = cap;
    error.clear();
    CHECK_FALSE(step.create(never_opened, config, water_live::StepOptions{}, &error));
    CHECK(error == "water_live: the push's cap is negative or not a number");
  }
  CHECK_FALSE(step.valid());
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

TEST_CASE("water_live: the fall ring's SPIR-V forbids contraction as the step's does") {
  // An entry's split is exact only with no fused multiply-add (W255).
  check_no_contraction(shaders::k_water_fall_spirv, shaders::k_water_fall_spirv_size,
                       "water_fall.spv");
}
