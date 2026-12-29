// The bounce cache's key on the GPU (R463; docs/subsystems/renderer.md, "R463: two rooms and one
// key"): gi_cache.slang's functions against gi_cache.h's, **by value**. gi_cache_key_tests.cpp
// reads the header alone, so a change made in the shader alone would leave its table true of
// nothing; the pictures compare the shader with itself. What is not held here is where the read's
// eight cells start, which has no function of its own in either file, and gi_update.slang's
// `gi_cell_hash`, whose flooring the probe writes out again; nor which distance and scale the
// passes hand to `gi_level`. The levels' steps and the faces' ties are chosen points; a coordinate
// on a cell's edge is met by chance.
#include "raster_path.h"

#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/pipeline.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <random>
#include <shaders/gi_key_probe.spv.h>
#include <string>
#include <vector>

using namespace engine;

namespace {

// gi_key_probe.slang's.
struct KeyCase {
  i32 cell[3] = {};
  f32 distance = 0.0f;
  f32 local[3] = {};
  f32 scale = 0.0f;
  f32 from_eye[3] = {};
  u32 pad0 = 0;
  f32 normal[3] = {};
  u32 pad1 = 0;
};
static_assert(sizeof(KeyCase) == 64);

struct ProbeParams {
  u64 cases = 0;
  u64 words = 0;
  u32 count = 0;
  u32 slots = 0;
};
static_assert(sizeof(ProbeParams) == 24);

constexpr u32 k_words = 10;
constexpr const char* k_word_names[k_words] = {
    "x in mm",  "y in mm",  "z in mm", "the level",  "the cell's size",
    "the face", "the hash", "the key", "the bucket", "a crown's hash"};
// A word's name as a string: doctest prints a `const char*` as its address.
std::string word_name(u32 w) { return k_word_names[w]; }

// What gi_cache.h makes of the case, in the probe's order.
void header_words(const KeyCase& c, u32 slots, i64 (&out)[k_words]) {
  for (u32 a = 0; a < 3; ++a)
    out[a] = gfx::gi_axis_mm(c.cell[a], c.local[a], c.from_eye[a]);
  const u32 level = gfx::gi_level(c.distance, c.scale);
  const i64 size = gfx::gi_cell_mm(level);
  const u32 face = gfx::gi_face(c.normal[0], c.normal[1], c.normal[2]);
  const i64 x = gfx::gi_floor_div(out[0], size);
  const i64 y = gfx::gi_floor_div(out[1], size);
  const i64 z = gfx::gi_floor_div(out[2], size);
  const u64 hash = gfx::gi_hash(x, y, z, level, face);
  out[3] = i64{level};
  out[4] = size;
  out[5] = i64{face};
  out[6] = static_cast<i64>(hash);
  out[7] = i64{gfx::gi_key_of(hash)};
  out[8] = i64{gfx::gi_bucket_of(hash, slots)};
  out[9] = static_cast<i64>(gfx::gi_hash(x, y, z, level, gfx::k_gi_face_crown));
}

}  // namespace

TEST_CASE("gi key probe: the shader makes the header's level and face and key of every point") {
  gfx::Device device;
  std::string error;
  if (!gfx_test::open_device(device)) return;

  const i32 cells[] = {0, -1, 7, -6548, 156250, -1562500};
  const f32 scales[] = {0.004f, 0.1f, 1.0f};
  // Every face, and the ties the dominant axis is settled by.
  const f32 normals[12][3] = {{1, 0, 0},  {-1, 0, 0},  {0, 1, 0},   {0, -1, 0},
                              {0, 0, 1},  {0, 0, -1},  {1, 1, 0},   {-1, 1, 0},
                              {0, 1, -1}, {-1, 0, -1}, {1, -1, -1}, {-1, -1, 1}};
  std::mt19937_64 rng(0x463ull);
  const auto below = [&rng](u64 n) { return rng() % n; };
  // Places are whole 64ths of a metre within a kilometre or so of the eye. The millimetres of one
  // are exact in a float at every step, so a driver that fuses the product and the sum (the pinned
  // Slang's `precise` forbids it nothing: exact_arithmetic_tests.cpp) finds the same ones.
  const auto place = [&](KeyCase& c) {
    for (u32 a = 0; a < 3; ++a) {
      c.cell[a] = cells[below(6)];
      c.local[a] = static_cast<f32>(below(4096)) / 64.0f;
      c.from_eye[a] = static_cast<f32>(static_cast<i64>(below(131072)) - 65536) / 64.0f;
    }
  };
  std::vector<KeyCase> cases;
  // Each level's last distance at each scale, and a float step either side of it.
  for (const f32 scale : scales) {
    for (u32 level = 0; level < gfx::k_gi_levels; ++level) {
      const f32 edge = gfx::k_gi_cell_min_m * static_cast<f32>(1u << level) / scale;
      for (const f32 distance : {std::nextafter(edge, 0.0f), edge, std::nextafter(edge, 1.0e9f)}) {
        KeyCase c;
        place(c);
        c.distance = distance;
        c.scale = scale;
        std::memcpy(c.normal, normals[cases.size() % 12], sizeof(c.normal));
        cases.push_back(c);
      }
    }
  }
  for (u32 i = 0; i < 4096; ++i) {
    KeyCase c;
    place(c);
    c.distance = static_cast<f32>(below(u64{1} << 20)) / 256.0f;
    c.scale = scales[below(3)];
    if (i < 12) {
      std::memcpy(c.normal, normals[i], sizeof(c.normal));
    } else {
      for (u32 a = 0; a < 3; ++a)
        c.normal[a] = static_cast<f32>(static_cast<i64>(below(2001)) - 1000) / 1000.0f;
    }
    cases.push_back(c);
  }

  const u32 count = static_cast<u32>(cases.size());
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource b_cases, b_words;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(KeyCase) * count, k_usage, true, b_cases, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(i64) * k_words * count, k_usage, true, b_words, &error),
      error);
  std::memcpy(b_cases.mapped, cases.data(), sizeof(KeyCase) * count);
  std::memset(b_words.mapped, 0xff, sizeof(i64) * k_words * count);

  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_gi_key_probe_spirv, shaders::k_gi_key_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "gi_key_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);
  ProbeParams params;
  params.cases = b_cases.address;
  params.words = b_words.address;
  params.count = count;
  params.slots = gfx::gi_cell_count(u64{32} << 20);
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList cb) {
                        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                          sizeof(params), &params);
                        cb.dispatch((count + 63) / 64, 1, 1);
                      },
                      &error),
                  error);

  const auto* words = static_cast<const i64*>(b_words.mapped);
  u32 differ[k_words] = {};
  u32 levels_met = 0;
  u32 faces_met = 0;
  for (u32 n = 0; n < count; ++n) {
    i64 want[k_words] = {};
    header_words(cases[n], params.slots, want);
    levels_met |= 1u << static_cast<u32>(want[3]);
    faces_met |= 1u << static_cast<u32>(want[5]);
    for (u32 w = 0; w < k_words; ++w) {
      const i64 got = words[k_words * n + w];
      if (got != want[w] && differ[w]++ < 4) {
        MESSAGE("case " << n << ", " << word_name(w) << ": the shader's " << got
                        << ", the header's " << want[w]);
      }
    }
  }
  for (u32 w = 0; w < k_words; ++w) {
    const std::string word = word_name(w);
    CAPTURE(word);
    CHECK(differ[w] == 0u);
  }
  // The cases reach every level and every face, or their agreement says less than it seems to.
  CHECK(levels_met == (1u << gfx::k_gi_levels) - 1u);
  CHECK(faces_met == (1u << 6) - 1u);

  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  for (gfx::BufferResource* b : {&b_cases, &b_words})
    gfx::destroy_buffer(device, *b);
}
