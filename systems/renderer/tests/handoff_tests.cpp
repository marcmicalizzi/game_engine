// The hand-off by distance (docs/subsystems/renderer.md, "The hand-off by distance"; roadmap G136).
// A sward patch near the camera is placed as its near form and its card, and the two hand over
// across a band of distance: the cull pass draws each only on its side of the band, and inside it
// the pool pass keeps a share of each form's parts. These cases hold the share's arithmetic (the
// CPU mirror the shader follows operation for operation) and the cull pass's band on every path:
// an instance outside its band draws nothing, inside it everything it drew with no role, and every
// rasterizer and the ray path agree to the id. Where the flora capability is built, the field
// kind's half too: a sward patch's near form keeps every blade short of its band, none past it and
// fewer as the band slides over it, and a patch with a role draws the same ids read whole and
// streamed.

#include "shadow_fixture.h"

#include <domain/gfx/cluster_cull.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#if ENGINE_RENDERER_TESTS_FLORA
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/seat.h>
#endif

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::shadow_fixture;

namespace {

constexpr u32 k_cube = 1;  // the fixture's cube: the instance given a role

struct Ids {
  Vector<u32> ids;
  bool available = true;
  std::string why;
};

// The fixture's cube drawn by `raster` with the role, band and stamp given; the ids, one word a
// pixel (the instance).
Ids draw(const gfx::Device& device, RasterMode raster, u32 role, u32 band) {
  Ids out;
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(make_scene(Caster::cube, data, error), error);
  gfx::set_instance_handoff(data.instances[k_cube], role, band, 0);
  RenderSettings settings;
  settings.raster = raster;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  if (availability != RenderAvailability::Ok) {
    out.available = false;
    out.why = unavailable_reason(availability, device);
    return out;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc desc;
  desc.width = k_width;
  desc.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, desc, &error), error);
  const Mat4 rotation = fixture_frame();
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), to_world(rotation, k_eye_local));
  frame.camera.target = absolute(WorldPos::origin(), to_world(rotation, k_target_local));
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame captured;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, captured, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, captured, &error), error);
  for (u32 px = 0; px < k_width * k_height; ++px)
    out.ids.push_back(captured.ids[px * k_id_words]);
  renderer.destroy();
  scene.destroy();
  return out;
}

bool same_ids(const Ids& a, const Ids& b) {
  if (a.ids.size() != b.ids.size()) return false;
  for (u32 i = 0; i < a.ids.size(); ++i)
    if (a.ids[i] != b.ids[i]) return false;
  return true;
}

// Every id word of two captures the same.
[[maybe_unused]] bool same_ids_of(const CapturedFrame& a, const CapturedFrame& b) {
  if (a.ids.size() != b.ids.size()) return false;
  for (u32 i = 0; i < a.ids.size(); ++i)
    if (a.ids[i] != b.ids[i]) return false;
  return true;
}

u32 cube_pixels(const Ids& p) {
  u32 n = 0;
  for (const u32 id : p.ids)
    n += id == k_cube ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("renderer: the hand-off's share is whole short of the band, none past it, monotone") {
  const u32 band = gfx::pack_handoff_band(21.0f, 29.0f);
  // `to` in the high half and the width below it in 2 cm steps (G272: the low half's top five bits
  // are the density share's; G278: the bit below them the edge's), so an even width keeps `from`
  // the whole centimetre it was.
  CHECK(band == (400u | (2900u << 16)));
  CHECK(gfx::handoff_from_m(band) == 21.0f);
  CHECK(gfx::handoff_to_m(band) == 29.0f);
  const u32 settled = gfx::k_handoff_ramp_frames;
  f32 last_near = 2.0f, last_far = -1.0f;
  for (f32 d = 15.0f; d <= 35.0f; d += 0.25f) {
    const f32 near = gfx::handoff_keep(gfx::k_instance_handoff_near, band, d, settled);
    const f32 far = gfx::handoff_keep(gfx::k_instance_handoff_far, band, d, settled);
    CAPTURE(d);
    CHECK(near <= last_near);  // the near form thins out with distance
    CHECK(far >= last_far);    // and the card thickens in
    CHECK(near + far == doctest::Approx(1.0f).epsilon(1e-5));  // between them, the whole patch
    if (d <= 21.0f) CHECK(near == 1.0f);
    if (d >= 29.0f) CHECK(near == 0.0f);
    if (d <= 21.0f) CHECK(far == 0.0f);
    if (d >= 29.0f) CHECK(far == 1.0f);
    last_near = near;
    last_far = far;
  }
  // The load-in: a near form grows from nothing over the ramp, and while it does its card keeps
  // every part at any distance, so the pair never shows less than the card did.
  for (u32 age = 0; age <= settled; ++age) {
    const f32 grown = static_cast<f32>(age) / static_cast<f32>(settled);
    CHECK(gfx::handoff_keep(gfx::k_instance_handoff_near, band, 10.0f, age) ==
          doctest::Approx(grown));
    CHECK(gfx::handoff_keep(gfx::k_instance_handoff_far, band, 10.0f, age) ==
          doctest::Approx(1.0f - grown));
  }
  // A stamp is counted modulo 2^22, and 0 is settled.
  CHECK(gfx::handoff_age(0, 12345) == settled);
  CHECK(gfx::handoff_age(5, 9) == 4);
  CHECK(gfx::handoff_age(gfx::k_instance_stamp_mask, 3) == 4);
  // No role: everything, and a record with no role carries no band.
  gfx::InstanceDesc plain;
  gfx::set_instance_handoff(plain, 0, band, 7);
  CHECK(plain.band == 0);
  CHECK((plain.flags & gfx::k_instance_handoff_mask) == 0);
  CHECK(gfx::handoff_keep(0, band, 1000.0f, 0) == 1.0f);
  gfx::InstanceDesc near;
  near.flags = gfx::k_instance_uniform_scale | gfx::k_instance_untraced;
  gfx::set_instance_handoff(near, gfx::k_instance_handoff_near, band, 77);
  CHECK((near.flags & gfx::k_instance_untraced) != 0);  // the caster policy's bits stay
  CHECK(((near.flags >> gfx::k_instance_stamp_shift) & gfx::k_instance_stamp_mask) == 77);
}

// **The density share** (G272; grass-sward.md, "Classes that meet within a cell"): one more factor
// of the keep, in the band's word. Code 0 is a share of exactly one, so every keep it multiplies
// is the bits it was; code c keeps (31 - c) / 31 at any distance, with a role or without, and a
// record with no role keeps the code alone. A band wider than the width's ten bits of 2 cm steps
// (G278) moves `from` up to meet it.
TEST_CASE("renderer: the density share multiplies the keep, and a share of one changes no bit") {
  const u32 band = gfx::pack_handoff_band(21.0f, 29.0f);
  const u32 settled = gfx::k_handoff_ramp_frames;
  CHECK(gfx::handoff_thinning(band) == 0);
  CHECK(gfx::handoff_density(band) == 1.0f);
  CHECK(gfx::with_handoff_thinning(band, 0) == band);
  for (u32 code = 1; code <= gfx::k_band_thin_max; ++code) {
    CAPTURE(code);
    const u32 thinned = gfx::with_handoff_thinning(band, code);
    CHECK(gfx::handoff_thinning(thinned) == code);
    CHECK(gfx::handoff_from_m(thinned) == 21.0f);  // the band is untouched
    CHECK(gfx::handoff_to_m(thinned) == 29.0f);
    const f32 density = gfx::handoff_density(thinned);
    CHECK(density == static_cast<f32>(31 - code) * (1.0f / 31.0f));
    for (const u32 role : {0u, gfx::k_instance_handoff_near, gfx::k_instance_handoff_far}) {
      for (const f32 d : {10.0f, 22.0f, 25.0f, 28.5f, 40.0f}) {
        for (const u32 age : {0u, 7u, settled}) {
          CHECK(gfx::handoff_keep(role, thinned, d, age) ==
                gfx::handoff_keep(role, band, d, age) * density);
        }
      }
    }
  }
  CHECK(gfx::handoff_density(gfx::with_handoff_thinning(0, 31)) == 0.0f);
  CHECK(gfx::handoff_thinning(gfx::with_handoff_thinning(0, 99)) == gfx::k_band_thin_max);
  // A record with no role keeps the share alone, and its keep is the share at any distance.
  gfx::InstanceDesc plain;
  gfx::set_instance_handoff(plain, 0, gfx::with_handoff_thinning(band, 9), 7);
  CHECK(plain.band == gfx::with_handoff_thinning(0, 9));
  CHECK(gfx::handoff_keep(0, plain.band, 1000.0f, 0) == 22.0f * (1.0f / 31.0f));
  // The width's limit: 20.46 m (G278: 1023 steps of 2 cm), `to` kept.
  const u32 wide = gfx::pack_handoff_band(0.0f, 30.0f);
  CHECK(gfx::handoff_to_m(wide) == 30.0f);
  CHECK(gfx::handoff_from_m(wide) == static_cast<f32>(3000u - 2046u) * 0.01f);
  CHECK(gfx::handoff_thinning(wide) == 0);
  CHECK(gfx::handoff_from_m(gfx::pack_handoff_band(4.0f, 16.0f)) == 4.0f);  // 12 m: whole
}

// **G278: the painted edge** (grass-sward.md, "A painted edge that is not the cell grid"): bit 10
// of the band's word reads the code as an edge across the patch's 1 m square instead of an even
// share: bit 4 the amplitude (whole or two thirds), bit 3 the line's direction (the patch's +x, or
// its diagonal +x+z), bits 0-2 the line's place, and a part keeps that amplitude where its root
// stands past the line, nothing a quarter metre short of it, and a ramp between. The bit leaves the
// band and the code alone, rides with no role, and without it every root reads the even share, to
// the bit; the placement's shape (`scene_gen::edge_share`) is the one the keep draws.
TEST_CASE("renderer: an edge cell's share is a feathered line across its square (G278)") {
  const u32 band = gfx::pack_handoff_band(21.0f, 29.0f);
  const u32 settled = gfx::k_handoff_ramp_frames;
  CHECK(gfx::with_handoff_edge(band, false) == band);
  const u32 edged = gfx::with_handoff_edge(band, true);
  CHECK(edged != band);
  CHECK(gfx::handoff_from_m(edged) == 21.0f);
  CHECK(gfx::handoff_to_m(edged) == 29.0f);
  CHECK(gfx::handoff_thinning(edged) == 0);
  CHECK(gfx::with_handoff_edge(edged, false) == band);
  gfx::InstanceDesc plain;
  gfx::set_instance_handoff(plain, 0, gfx::with_handoff_thinning(edged, 15), 3);
  CHECK(plain.band == (gfx::k_band_edge | gfx::with_handoff_thinning(0, 15)));
  CHECK(gfx::handoff_thinned(edged));
  CHECK_FALSE(gfx::handoff_thinned(band));
  for (u32 code = 0; code <= gfx::k_band_thin_max; ++code) {
    CAPTURE(code);
    const u32 even = gfx::with_handoff_thinning(band, code);
    const u32 laid = gfx::with_handoff_edge(even, true);
    const f32 s = gfx::handoff_density(even);
    const f32 amplitude = (code & 16u) != 0 ? 1.0f : 0.6666667f;
    for (u32 j = 0; j < 32; ++j) {
      for (u32 i = 0; i < 32; ++i) {
        const f32 x = (static_cast<f32>(i) + 0.5f) / 32.0f - 0.5f;
        const f32 z = (static_cast<f32>(j) + 0.5f) / 32.0f - 0.5f;
        CHECK(gfx::handoff_density_at(even, x, z) == s);
        const f32 at = gfx::handoff_density_at(laid, x, z);
        CHECK(at >= 0.0f);
        CHECK(at <= amplitude);
        CHECK(gfx::handoff_keep(gfx::k_instance_handoff_near, laid, 22.0f, settled, x, z) ==
              gfx::handoff_keep(gfx::k_instance_handoff_near, band, 22.0f, settled) * at);
#if ENGINE_RENDERER_TESTS_FLORA
        CHECK(at == scene_gen::edge_share(code, x, z));
#endif
      }
    }
    // The kept side is the line's +x (+x+z on the diagonal) side, and half the amplitude stands on
    // the line itself.
    const bool diagonal = (code & 8u) != 0;
    const f32 reach = diagonal ? 0.70710678f : 0.5f;
    const f32 line = reach * (static_cast<f32>(2u * (code & 7u)) - 7.0f) * 0.125f;
    if (diagonal) {
      CHECK(gfx::handoff_density_at(laid, 0.45f, 0.45f) >=
            gfx::handoff_density_at(laid, -0.45f, -0.45f));
      CHECK(gfx::handoff_density_at(laid, -0.45f, 0.45f) ==
            gfx::handoff_density_at(laid, 0.45f, -0.45f));
    } else {
      CHECK(gfx::handoff_density_at(laid, 0.45f, 0.0f) >
            gfx::handoff_density_at(laid, -0.45f, 0.0f));
      CHECK(gfx::handoff_density_at(laid, line, -0.4f) == amplitude * 0.5f);
      CHECK(gfx::handoff_density_at(laid, line + 0.3f, 0.3f) == amplitude);
      CHECK(gfx::handoff_density_at(laid, line - 0.3f, 0.1f) == 0.0f);
    }
  }
}

#if ENGINE_RENDERER_TESTS_FLORA
// **G308 stage 2: the paint pool reads back each block as the sward laid it** (cluster_cull.h,
// "the paint block"; sward-brush-paint.md, "Stage 2 as built"). Two blocks, an 8 x 8 and a 16 x 16
// of hashed shares, laid for instances 1 and 3 of five: `gfx::paint_pool_share`, the pool pass's
// mirror, gives `scene_gen::paint_block_share`'s value to the bit at every point of a grid over
// and past each square, and `otherwise` for an instance the pool names no block for, one past its
// table, a second block for one instance, and no pool at all.
TEST_CASE("renderer: the paint pool gives each block's share to the bit, and none elsewhere") {
  scene_gen::PaintBlock eight, sixteen, again;
  eight.instance = 1;
  eight.half_m = 0.5f;
  eight.side = 8;
  sixteen.instance = 3;
  sixteen.half_m = 1.0f;
  sixteen.side = 16;
  u32 h = 0x9e3779b9u;
  for (u32 t = 0; t < 256; ++t) {
    h = h * 1664525u + 1013904223u;
    eight.share[t] = static_cast<u8>(h >> 24);
    sixteen.share[t] = static_cast<u8>(h >> 16);
  }
  again = eight;
  again.share[0] = static_cast<u8>(eight.share[0] ^ 0xffu);
  const scene_gen::PaintBlock blocks[3] = {eight, again, sixteen};
  Vector<u32> pool;
  paint_pool_words(std::span<const scene_gen::PaintBlock>(blocks, 3), 5, pool);
  REQUIRE(pool.size() == 1u + 5u + gfx::paint_block_words(8) + gfx::paint_block_words(16));
  CHECK(pool[0] == 5u);
  u32 mismatched = 0;
  for (const scene_gen::PaintBlock* block : {&eight, &sixteen}) {
    for (i32 j = -12; j <= 12; ++j) {
      for (i32 i = -12; i <= 12; ++i) {
        const f32 x = static_cast<f32>(i) * block->half_m / 10.0f + 0.0137f;
        const f32 z = static_cast<f32>(j) * block->half_m / 10.0f - 0.0091f;
        const f32 want = scene_gen::paint_block_share(*block, x, z);
        const f32 got = gfx::paint_pool_share(pool.data(), block->instance, x, z, -1.0f);
        mismatched += std::bit_cast<u32>(want) != std::bit_cast<u32>(got) ? 1u : 0u;
      }
    }
  }
  CHECK(mismatched == 0u);
  for (u32 index : {0u, 2u, 4u, 5u, 99u})
    CHECK(gfx::paint_pool_share(pool.data(), index, 0.1f, 0.2f, 0.25f) == 0.25f);
  CHECK(gfx::paint_pool_share(nullptr, 1, 0.1f, 0.2f, 0.25f) == 0.25f);
  Vector<u32> none;
  paint_pool_words({}, 5, none);
  CHECK(none.empty());
}
#endif

// **The band's width has no hidden limit** (G272): the width's bits hold 20.46 m (G278: ten bits
// of 2 cm steps; eleven of centimetres before), so `renderer.flora.sward_fade_m` refuses a width
// the word cannot hold (it took 100 m, and a band past the word's width was drawn narrower with no
// word said), and at its largest, 20.46 m, the packed width is the two ends' own whole centimetres,
// to the 2 cm step below, at every centre the near tunable takes: the pack's clamp is never what
// decides a band the tunables set.
TEST_CASE("renderer: the hand-off band's width tunable refuses what the word cannot hold") {
  tunables::Tunable* fade = tunables::find("renderer.flora.sward_fade_m");
  tunables::Tunable* centre = tunables::find("renderer.flora.sward_near_m");
  REQUIRE(fade != nullptr);
  REQUIRE(centre != nullptr);
  struct Restore {
    tunables::Tunable* tunable;
    std::string value;
    explicit Restore(tunables::Tunable* t) : tunable(t) { tunable->append_value(value); }
    ~Restore() { (void)tunable->set_from_text(value); }
  };
  const Restore keep_fade(fade);
  const Restore keep_centre(centre);
  std::string before;
  fade->append_value(before);
  CHECK_FALSE(fade->set_from_text("20.47"));
  CHECK_FALSE(fade->set_from_text("100"));
  std::string after;
  fade->append_value(after);
  CHECK(after == before);  // a refused value leaves the tunable as it was
  REQUIRE(fade->set_from_text("20.46"));
  const auto cm = [](f32 m) {
    const f32 c = m * 100.0f + 0.5f;
    return c <= 0.0f ? 0u : static_cast<u32>(c);
  };
  const f32 half = 0.5f * static_cast<f32>(20.46);
  for (u32 i = 0; i <= 620; ++i) {
    const f64 at = static_cast<f64>(i) * 0.9677;  // 0 to 600 m, off the centimetre grid
    CAPTURE(at);
    REQUIRE(centre->set_from_text(std::to_string(at)));
    const u32 band = sward_handoff_band_tunable();
    const f32 middle = static_cast<f32>(std::stod(std::to_string(at)));
    const u32 from = cm(middle - half > 0.0f ? middle - half : 0.0f);
    const u32 to = cm(middle + half);
    CHECK((band >> 16) == to);
    CHECK(2 * (band & gfx::k_band_width_mask) == (to - from) / 2 * 2);  // not the clamp's
    CHECK(gfx::handoff_thinning(band) == 0);
  }
}

TEST_CASE("renderer: an instance outside its hand-off band draws nothing, inside it everything") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  // The cube is about 6.8 m from the eye; a band 100 m out holds it in the near side, one 2 m
  // out holds it past the near side's end and short of the far side's start.
  const u32 inside_near = gfx::pack_handoff_band(90.0f, 100.0f);
  const u32 outside_near = gfx::pack_handoff_band(1.0f, 2.0f);
  const u32 outside_far = gfx::pack_handoff_band(90.0f, 100.0f);
  const u32 inside_far = gfx::pack_handoff_band(1.0f, 2.0f);
  const Ids plain = draw(gpu.device, RasterMode::Hardware, 0, 0);
  REQUIRE(plain.available);
  const u32 drawn = cube_pixels(plain);
  REQUIRE(drawn > 500);
  for (const RasterMode raster :
       {RasterMode::Hardware, RasterMode::Vertex, RasterMode::Software, RasterMode::RayTrace}) {
    CAPTURE(static_cast<u32>(raster));
    const Ids none = draw(gpu.device, raster, 0, 0);
    if (!none.available) {
      MESSAGE("path " << static_cast<u32>(raster) << " unavailable here: " << none.why);
      continue;
    }
    const Ids near_in = draw(gpu.device, raster, gfx::k_instance_handoff_near, inside_near);
    const Ids near_out = draw(gpu.device, raster, gfx::k_instance_handoff_near, outside_near);
    const Ids far_in = draw(gpu.device, raster, gfx::k_instance_handoff_far, inside_far);
    const Ids far_out = draw(gpu.device, raster, gfx::k_instance_handoff_far, outside_far);
    MESSAGE("path " << static_cast<u32>(raster) << ": cube " << cube_pixels(none) << " px; near "
                    << cube_pixels(near_in) << " in, " << cube_pixels(near_out) << " out; far "
                    << cube_pixels(far_in) << " in, " << cube_pixels(far_out) << " out");
    // Inside the band: the bytes it drew with no role. Outside: nothing.
    CHECK(same_ids(near_in, none));
    CHECK(same_ids(far_in, none));
    CHECK(cube_pixels(near_out) == 0);
    CHECK(cube_pixels(far_out) == 0);
    // Each path is held to its own no-role draw above; the rasterizers and the ray path are held
    // to one another by their own tests (the ray path differs from the hardware rasterizer in a
    // silhouette pixel here, with no role in play), so no cross-path equality is asserted.
  }
}

#if ENGINE_RENDERER_TESTS_FLORA

// ---- the field kind's thinning (the pool pass's half of the hand-off) ---------------------------

namespace {

// A sward patch as a field mesh, the recipe engine-view's field test cooks
// (authored_view_tests.cpp).
constexpr const char* k_sward =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
    R"("tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,"seed":8801,)"
    R"("triangle_budget":2400,"card_px":32}})";

constexpr u32 k_field_width = 256;
constexpr u32 k_field_height = 192;
// The eye stands 6 m from the patch's root, at a little over knee height, looking down at it.
const Vec3 k_field_eye{0.0f, 0.7f, 0.8f};
const Vec3 k_field_target{0.0f, 0.05f, 0.0f};
constexpr f32 k_field_d = 1.063f;  // the patch's distance from the eye, near enough

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A tunable set for the length of a scope and put back after it (rt_capacity_tests.cpp's).
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// The patch at the origin, and an anchor patch of no role well behind the eye, so the prefix is
// never empty and the patch is the second instance in both reads.
SceneInstance patch(u8 role, f32 yaw = 0.0f) {
  SceneInstance p;
  p.mesh = 0;
  p.handoff = role;
  if (yaw != 0.0f) p.transform.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, yaw);
  return p;
}
SceneInstance anchor() {
  SceneInstance a;
  a.mesh = 0;
  a.transform.position = Vec3{0.0f, 0.0f, 60.0f};
  return a;
}

struct FieldShot {
  CapturedFrame frame;
  u32 patch_pixels = 0;  // the patch's (instance 1's)
};

// The field drawn on the hardware rasterizer: the patch read whole (`streamed` false: in the
// prefix, `role` and `band` set on its record after the load when `band` is not 0, else the
// tunable's) or streamed (in a tail of its own, its band the tunable's, its stamp the first
// fill's), turned `yaw` about +y (G278's edge).
// G301: `lift` the ground's rise past the cap on the read-whole patch, `culled` false with the
// occlusion and the cone tests off.
// G308: `block`, the read-whole patch's paint block (its `instance` set here).
bool draw_field(const gfx::Device& device, const test::TempDir& tmp, bool streamed, u8 role,
                u32 band, FieldShot& out, std::string& error, f32 yaw = 0.0f,
                scene_gen::GroundSlope lift = {}, bool culled = true,
                const scene_gen::PaintBlock* block = nullptr) {
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.instances.push_back(anchor());
  if (!streamed) {
    desc.instances.push_back(patch(role, yaw));
    desc.instances.back().lift = lift;
    if (block != nullptr) {
      desc.paint_blocks.push_back(*block);
      desc.paint_blocks.back().instance = 1;
    }
  }
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  if (!streamed && band != 0) {
    const u8 named = scene_gen::handoff_role(role);
    const u32 bits = named == scene_gen::k_handoff_near  ? gfx::k_instance_handoff_near
                     : named == scene_gen::k_handoff_far ? gfx::k_instance_handoff_far
                                                         : 0u;
    gfx::set_instance_handoff(data.instances[1], bits, band, 0);
  }
  data.dynamic = streamed;
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  settings.occlusion = culled;
  settings.cone = culled;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    error = "the hardware rasterizer is unavailable here";
    return false;
  }
  if (!resolved.flora_motion) {
    error = "the field is not posed here";
    return false;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_field_width;
  rd.height = k_field_height;
  if (!renderer.create(device, scene, resolved, rd, &error)) return false;
  if (streamed) {
    const SceneInstance tail = patch(role, yaw);
    if (!renderer.set_dynamic_instances(std::span<const SceneInstance>(&tail, 1), &error))
      return false;
  }
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_field_eye);
  frame.camera.target = absolute(WorldPos::origin(), k_field_target);
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  bool ok = renderer.capture(frame, channels, out.frame, &error) &&
            renderer.capture(frame, channels, out.frame, &error);
  if (ok) {
    for (u32 px = 0; px < k_field_width * k_field_height; ++px)
      out.patch_pixels += out.frame.ids[u64{px} * k_id_words] == 1u ? 1u : 0u;
  }
  renderer.destroy();
  scene.destroy();
  return ok;
}

}  // namespace

// **G301: a lifted patch draws the same ids culled and unculled** (sward-on-steep-slopes.md). The
// patch near the eye, at a share of the wind of 1, its record sheared by a rise of 0.45 along x
// and -0.2 along z past the cap, which the pool stands back up blade by blade (deform_tests.cpp
// holds the pool's words to the CPU mirror): with the occlusion and cone tests on it draws the ids
// it draws with them off, so the record's spheres hold the blades the pool stood up. Not vacuous:
// the lifted patch draws other ids than the flat one.
TEST_CASE("renderer: a lifted field patch draws the same ids culled and unculled (G301)") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_lift");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  FieldShot flat;
  if (!draw_field(gpu.device, tmp, false, 0, 0, flat, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  const scene_gen::GroundSlope lift = scene_gen::quantize_slope(0.45, -0.2);
  FieldShot culled;
  FieldShot open;
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, 0, 0, culled, error, 0.0f, lift, true), error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, 0, 0, open, error, 0.0f, lift, false), error);
  MESSAGE("the patch's pixels flat, lifted and culled, lifted and not: "
          << flat.patch_pixels << ", " << culled.patch_pixels << ", " << open.patch_pixels);
  REQUIRE(culled.patch_pixels > 500);
  CHECK(!same_ids_of(culled.frame, flat.frame));
  CHECK(same_ids_of(culled.frame, open.frame));
}

TEST_CASE("renderer: the field's near form keeps every blade short of its band, none past it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_field");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  FieldShot plain;
  if (!draw_field(gpu.device, tmp, false, 0, 0, plain, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  REQUIRE(plain.patch_pixels > 500);
  // The band slid over the patch, 0.4 m wide: past every root (every blade kept), centred 0.1 m
  // past the patch, on it, 0.1 m short of it (three quarters, a half, a quarter of the blades), and
  // short of every root (none). The share is a nested set — a blade kept at a smaller share is kept
  // at every larger one (its own hash against the share) — so the pixels can only fall.
  const f32 centres[] = {k_field_d + 0.5f, k_field_d + 0.1f, k_field_d, k_field_d - 0.1f,
                         k_field_d - 0.5f};
  u32 pixels[5] = {};
  for (u32 i = 0; i < 5; ++i) {
    FieldShot shot;
    const u32 band = gfx::pack_handoff_band(centres[i] - 0.2f, centres[i] + 0.2f);
    REQUIRE_MESSAGE(
        draw_field(gpu.device, tmp, false, scene_gen::k_handoff_near, band, shot, error), error);
    pixels[i] = shot.patch_pixels;
    if (i == 0) {
      // Short of the band the near form is exactly what it draws with no role.
      CHECK(same_ids_of(shot.frame, plain.frame));
    }
  }
  MESSAGE(
      "the near form's pixels with the band past it, centred +0.1 m, on it, -0.1 m, short of it: "
      << pixels[0] << ", " << pixels[1] << ", " << pixels[2] << ", " << pixels[3] << ", "
      << pixels[4] << " (no role " << plain.patch_pixels << ")");
  CHECK(pixels[0] == plain.patch_pixels);
  CHECK(pixels[1] < pixels[0]);  // the pool pass thins it inside the band...
  CHECK(pixels[2] < pixels[1]);
  CHECK(pixels[3] < pixels[2]);
  CHECK(pixels[3] > 0);  // ...without dropping it whole
  CHECK(pixels[4] == 0);
}

// **G272: the density share thins a patch by the same order** (grass-sward.md, "Classes that meet
// within a cell"). The cooked patch with no role, its placement's thinning code 10, 20 and 31 in
// the byte (`scene_gen::k_handoff_thin_mask`): fewer pixels as the share falls, a nested set, and
// none at code 31; read streamed it draws the ids it draws whole; and a near form whose band lies
// past it, thinned by code 20, draws exactly what the patch with no role does at code 20 — the
// share is one factor of the keep, the band's another.
TEST_CASE("renderer: the density share thins a patch by the hand-off's order, whole and streamed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_share");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  FieldShot plain;
  if (!draw_field(gpu.device, tmp, false, 0, 0, plain, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  REQUIRE(plain.patch_pixels > 500);
  const auto coded = [](u32 code) {
    return static_cast<u8>(code << scene_gen::k_handoff_thin_shift);
  };
  FieldShot shots[3];
  const u32 codes[3] = {10, 20, 31};
  for (u32 i = 0; i < 3; ++i)
    REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, coded(codes[i]), 0, shots[i], error), error);
  FieldShot streamed;
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, true, coded(20), 0, streamed, error), error);
  FieldShot near;
  const u32 band =
      gfx::with_handoff_thinning(gfx::pack_handoff_band(k_field_d + 0.3f, k_field_d + 0.7f), 20);
  REQUIRE_MESSAGE(
      draw_field(gpu.device, tmp, false, static_cast<u8>(scene_gen::k_handoff_near | coded(20)),
                 band, near, error),
      error);
  MESSAGE("the patch's pixels at codes 0, 10, 20, 31: "
          << plain.patch_pixels << ", " << shots[0].patch_pixels << ", " << shots[1].patch_pixels
          << ", " << shots[2].patch_pixels);
  CHECK(shots[0].patch_pixels < plain.patch_pixels);
  CHECK(shots[1].patch_pixels < shots[0].patch_pixels);
  CHECK(shots[1].patch_pixels > 0);
  CHECK(shots[2].patch_pixels == 0);
  CHECK(same_ids_of(streamed.frame, shots[1].frame));
  CHECK(same_ids_of(near.frame, shots[1].frame));
}

// **G278: an edge cell keeps the parts on its painted side** (grass-sward.md, "A painted edge that
// is not the cell grid"). The cooked patch with no role, evenly at code 15 (a share of 16/31) and
// with the edge bit at code 16 | 3 (whole past a line 6 cm short of the patch's middle, along its
// +x): the eye looks down -z, so unturned the patch's +x side is the picture's right half, and
// turned half a turn its left. The edge keeps the parts on its own side of its own frame, so the
// right half draws more than it did evenly and the left less, and turning the patch moves what it
// keeps to the left half. Read streamed it draws the ids it draws whole.
TEST_CASE("renderer: an edge cell keeps the parts on its painted side, whole and streamed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_edge");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  const u8 even = static_cast<u8>(15u << scene_gen::k_handoff_thin_shift);
  const u8 edge =
      static_cast<u8>(((16u | 3u) << scene_gen::k_handoff_thin_shift) | scene_gen::k_handoff_edge);
  FieldShot flat;
  if (!draw_field(gpu.device, tmp, false, even, 0, flat, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  FieldShot laid, turned, streamed;
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, edge, 0, laid, error), error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, edge, 0, turned, error, 3.14159265f), error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, true, edge, 0, streamed, error), error);
  const auto halves = [](const FieldShot& shot, u32& left, u32& right) {
    left = right = 0;
    for (u32 y = 0; y < k_field_height; ++y) {
      for (u32 x = 0; x < k_field_width; ++x) {
        if (shot.frame.ids[(u64{y} * k_field_width + x) * k_id_words] != 1u) continue;
        (x < k_field_width / 2 ? left : right) += 1;
      }
    }
  };
  u32 flat_left = 0, flat_right = 0, laid_left = 0, laid_right = 0, turned_left = 0,
      turned_right = 0;
  halves(flat, flat_left, flat_right);
  halves(laid, laid_left, laid_right);
  halves(turned, turned_left, turned_right);
  MESSAGE("the patch's pixels, left and right: evenly at code 15 "
          << flat_left << ", " << flat_right << "; laid " << laid_left << ", " << laid_right
          << "; laid and turned " << turned_left << ", " << turned_right);
  REQUIRE(flat.patch_pixels > 200);
  CHECK(laid_right > flat_right);
  CHECK(laid_left < flat_left);
  CHECK(turned_left > laid_left);
  CHECK(turned_right < laid_right);
  CHECK(same_ids_of(streamed.frame, laid.frame));
}

// **G308 stage 2: a paint block keeps the parts by where the paint lies** (sward-brush-paint.md,
// "Stage 2 as built"). The cooked patch with no role, read whole with a block of 8 x 8 shares that
// is full past a line along its +x and none short of it, its code the block's mean (as the sward
// writes it): the eye looks down -z, so unturned the block keeps the picture's right half and drops
// its left, and turned half a turn the other way. The line moved a quarter of the patch to +x keeps
// less of the right half (the line's place, not only its side). With no pool (the same patch
// streamed, whose tail has none) the band's code alone is read: it draws what the even code draws.
TEST_CASE("renderer: a paint block keeps the parts by the paint's place in the patch (G308)") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_block");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  // Full where a texel's centre is past `line` metres along the patch's x, none short of it.
  const auto block_past = [](f32 line) {
    scene_gen::PaintBlock block;
    block.half_m = 0.5f;
    block.side = 8;
    for (u32 j = 0; j < 8; ++j)
      for (u32 i = 0; i < 8; ++i)
        block.share[8 * j + i] =
            static_cast<u8>((static_cast<f32>(i) + 0.5f) * 0.125f - 0.5f > line ? 255 : 0);
    return block;
  };
  const scene_gen::PaintBlock middle = block_past(0.0f);
  const scene_gen::PaintBlock quarter = block_past(0.25f);
  const u8 half_code = static_cast<u8>(16u << scene_gen::k_handoff_thin_shift);  // 15/31 kept
  FieldShot even;
  if (!draw_field(gpu.device, tmp, false, half_code, 0, even, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  FieldShot laid, turned, moved, streamed;
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, half_code, 0, laid, error, 0.0f, {}, true,
                             &middle),
                  error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, half_code, 0, turned, error, 3.14159265f, {},
                             true, &middle),
                  error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, half_code, 0, moved, error, 0.0f, {}, true,
                             &quarter),
                  error);
  REQUIRE_MESSAGE(draw_field(gpu.device, tmp, true, half_code, 0, streamed, error), error);
  const auto halves = [](const FieldShot& shot, u32& left, u32& right) {
    left = right = 0;
    for (u32 y = 0; y < k_field_height; ++y) {
      for (u32 x = 0; x < k_field_width; ++x) {
        if (shot.frame.ids[(u64{y} * k_field_width + x) * k_id_words] != 1u) continue;
        (x < k_field_width / 2 ? left : right) += 1;
      }
    }
  };
  u32 even_left = 0, even_right = 0, laid_left = 0, laid_right = 0, turned_left = 0,
      turned_right = 0, moved_left = 0, moved_right = 0;
  halves(even, even_left, even_right);
  halves(laid, laid_left, laid_right);
  halves(turned, turned_left, turned_right);
  halves(moved, moved_left, moved_right);
  MESSAGE("the patch's pixels, left and right: evenly at code 16 "
          << even_left << ", " << even_right << "; the block " << laid_left << ", " << laid_right
          << "; turned " << turned_left << ", " << turned_right << "; its line moved "
          << moved_left << ", " << moved_right);
  REQUIRE(even.patch_pixels > 200);
  CHECK(laid_right > even_right);
  CHECK(laid_left < even_left);
  CHECK(turned_left > laid_left);
  CHECK(turned_right < laid_right);
  CHECK(moved_right < laid_right);
  CHECK(moved_left <= laid_left);
  CHECK(same_ids_of(streamed.frame, even.frame));
}

namespace {

// **A part of a block is as old as the block** (G205; `DynamicBlock::age_of`, renderer.md, "The
// hand-off by distance"). A streamed tail of two blocks: a patch with no role far out of the
// picture, handed first and alone, and then the near form in view under a key of its own, naming
// the first block or not. `pixels` are the ones the second block's arrival changed, in the second
// frame after it came (the first that draws it).
bool draw_part(const gfx::Device& device, const test::TempDir& tmp, bool part_of_first, u32& pixels,
               std::string& error) {
  SceneDesc desc;
  desc.meshes.push_back(tmp.file("sward.flora.json"));
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.instances.push_back(anchor());
  SceneData data;
  if (!load_scene(desc, data, error)) return false;
  data.dynamic = true;
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;
  settings.lights = false;
  settings.lod_fade = 0.0f;  // no cross-fade of an arriving block: the load-in alone is measured
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    error = "the hardware rasterizer is unavailable here";
    return false;
  }
  if (!resolved.flora_motion) {
    error = "the field is not posed here";
    return false;
  }
  GpuScene scene;
  if (!scene.create(device, data, resolved, &error)) return false;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_field_width;
  rd.height = k_field_height;
  if (!renderer.create(device, scene, resolved, rd, &error)) return false;
  SceneInstance tail[2] = {patch(0), patch(scene_gen::k_handoff_near)};
  tail[0].origin.x += 4096.0;
  DynamicBlock blocks[2];
  blocks[0].key = 11;
  blocks[0].first = 0;
  blocks[0].count = 1;
  blocks[0].version = 1;
  blocks[1].key = 12;
  blocks[1].first = 1;
  blocks[1].count = 1;
  blocks[1].version = 1;
  blocks[1].age_of = part_of_first ? blocks[0].key : 0;
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_field_eye);
  frame.camera.target = absolute(WorldPos::origin(), k_field_target);
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  FieldShot before;
  FieldShot after;
  // The first block is the tail's first fill; two frames pass; then the second block comes.
  bool ok = renderer.set_dynamic_instances(std::span<const SceneInstance>(tail, 1),
                                           std::span<const DynamicBlock>(blocks, 1), &error) &&
            renderer.capture(frame, channels, before.frame, &error) &&
            renderer.capture(frame, channels, before.frame, &error) &&
            renderer.set_dynamic_instances(std::span<const SceneInstance>(tail, 2),
                                           std::span<const DynamicBlock>(blocks, 2), &error) &&
            // Twice, as `draw_field` does: the frame a block comes in draws none of it yet.
            renderer.capture(frame, channels, after.frame, &error) &&
            renderer.capture(frame, channels, after.frame, &error);
  pixels = 0;
  if (ok) {
    for (u32 px = 0; px < k_field_width * k_field_height; ++px) {
      pixels +=
          after.frame.ids[u64{px} * k_id_words] != before.frame.ids[u64{px} * k_id_words] ? 1u : 0u;
    }
  }
  renderer.destroy();
  scene.destroy();
  return ok;
}

}  // namespace

TEST_CASE("renderer: a block that names the block it is part of is as old as it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_part");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string error;
  // The near form short of its band, where a settled one keeps every blade. Part of the block the
  // tail was first filled with, it is settled the frame it comes: its tile held it all along. A
  // block of its own age is new, and its blades are still to grow in over the load-in's frames.
  u32 part = 0;
  u32 alone = 0;
  if (!draw_part(gpu.device, tmp, true, part, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  REQUIRE_MESSAGE(draw_part(gpu.device, tmp, false, alone, error), error);
  MESSAGE("the near form's pixels in the first frame that draws it: " << part
                                                                      << " as a part of the first "
                                                                         "block, "
                                                                      << alone
                                                                      << " as a block of "
                                                                         "its own age");
  CHECK(part > 500u);
  CHECK(alone < part / 4u);
}

TEST_CASE("renderer: a patch with a role draws the same ids read whole and streamed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_handoff_field_streamed");
  REQUIRE(tmp.ok());
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  // The tunable's band across the patch, so the share is neither all nor none: both reads place
  // the record with it, the streamed one as its tail's first fill (stamp 0, never faded).
  const ScopedTunable near_m("renderer.flora.sward_near_m", "1.063");
  const ScopedTunable fade_m("renderer.flora.sward_fade_m", "0.4");
  std::string error;
  FieldShot plain;
  if (!draw_field(gpu.device, tmp, false, 0, 0, plain, error)) {
    MESSAGE("field not drawn here: " << error);
    return;
  }
  for (const u8 role : {scene_gen::k_handoff_near, scene_gen::k_handoff_far}) {
    CAPTURE(static_cast<u32>(role));
    FieldShot whole;
    REQUIRE_MESSAGE(draw_field(gpu.device, tmp, false, role, 0, whole, error), error);
    FieldShot streamed;
    REQUIRE_MESSAGE(draw_field(gpu.device, tmp, true, role, 0, streamed, error), error);
    MESSAGE("role " << static_cast<u32>(role) << ": whole " << whole.patch_pixels
                    << " px, streamed " << streamed.patch_pixels << " px, no role "
                    << plain.patch_pixels << " px");
    CHECK(whole.patch_pixels > 0);
    CHECK(whole.patch_pixels < plain.patch_pixels);  // the band thins it in both reads
    CHECK(same_ids_of(whole.frame, streamed.frame));
    CHECK(std::memcmp(whole.frame.depth.data(), streamed.frame.depth.data(),
                      whole.frame.depth.size() * sizeof(whole.frame.depth[0])) == 0);
  }
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
