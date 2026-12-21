// Hearing's arithmetic, with no graph: centimetres, the spreading table, the air, the tiers, the
// hash. The cases over a region graph are in hearing_graph_tests.cpp.

#include <domain/perception/perception.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string_view>

using namespace engine;
using namespace engine::perception;

TEST_CASE("perception: metres become whole centimetres in one place, half away from zero") {
  CHECK(to_cm(0.0f) == 0);
  CHECK(to_cm(1.0f) == 100);
  CHECK(to_cm(-1.0f) == -100);
  CHECK(to_cm(0.125f) == 13);  // 12.5 cm rounds away from zero
  CHECK(to_cm(-0.125f) == -13);
  CHECK(to_cm(0.375f) == 38);
  CHECK(to_cm(31.996f) == 3200);
  CHECK(to_cm(1.0e30f) == (i64{1} << 30));  // clamped, so three squares fit 64 bits
  CHECK(to_cm(-1.0e30f) == -(i64{1} << 30));
  const PointCm p = to_cm(Vec3(1.5f, -2.0f, 0.004f));
  CHECK(p == PointCm{150, -200, 0});
}

TEST_CASE("perception: the straight distance is an exact integer square root") {
  CHECK(distance_cm(PointCm{0, 0, 0}, PointCm{300, 400, 0}) == 500);
  CHECK(distance_cm(PointCm{0, 0, 0}, PointCm{100, 100, 100}) == 173);  // 173.2, rounded down
  CHECK(distance_cm(PointCm{5, 5, 5}, PointCm{5, 5, 5}) == 0);
  CHECK(distance_cm(PointCm{-7, 0, 0}, PointCm{7, 0, 0}) == 14);
  // The far corners of the clamp: 2^31 on each axis, sqrt(3) * 2^31 rounded down.
  const i64 limit = i64{1} << 30;
  CHECK(distance_cm(PointCm{-limit, -limit, -limit}, PointCm{limit, limit, limit}) == 3719550786);
  // Symmetric.
  CHECK(distance_cm(PointCm{12, -3400, 77}, PointCm{-950, 20, 3}) ==
        distance_cm(PointCm{-950, 20, 3}, PointCm{12, -3400, 77}));
}

TEST_CASE("perception: spreading is 20 log10 of the path in metres, to a hundredth of a dB") {
  const Hearing hearing;
  CHECK(hearing.spreading_cdb(0) == 0);
  CHECK(hearing.spreading_cdb(50) == 0);  // inside the first metre: the level is the source's
  CHECK(hearing.spreading_cdb(100) == 0);
  CHECK(hearing.spreading_cdb(1000) == 2000);    // 10 m: 20 dB
  CHECK(hearing.spreading_cdb(10000) == 4000);   // 100 m: 40 dB
  CHECK(hearing.spreading_cdb(100000) == 6000);  // 1 km: 60 dB
  CHECK(hearing.spreading_cdb(200) == 602);      // a doubling: 6.02 dB

  // Against the law itself in double precision, over six decades and awkward lengths: within one
  // hundredth of a decibel everywhere (the table's rounding), and never decreasing.
  f64 worst = 0.0;
  i32 last = 0;
  for (i64 path = 101; path < 200'000'000; path += 1 + path / 97) {
    const i32 got = hearing.spreading_cdb(path);
    const f64 law = 2000.0 * std::log10(static_cast<f64>(path) / 100.0);
    const f64 off = std::abs(static_cast<f64>(got) - law);
    worst = off > worst ? off : worst;
    CHECK(got >= last);
    last = got;
  }
  // Half a unit is the rounding to a whole hundredth; the table's own error is the rest.
  CHECK(worst <= 0.51);
  MESSAGE("spreading table against 20 log10: worst ", worst, " hundredths of a dB");

  // 6 dB a doubling of distance, at every scale.
  for (i64 path = 150; path < 50'000'000; path *= 3) {
    const i32 step = hearing.spreading_cdb(path * 2) - hearing.spreading_cdb(path);
    CHECK(step >= 601);
    CHECK(step <= 603);
  }
}

TEST_CASE("perception: the spreading table is the same integers on every toolchain") {
  // A hash over the table as `spreading_cdb` reads it, pinned: the table is built with
  // `engine::det::log`, so GCC, Clang and MSVC must all reproduce this value.
  const Hearing hearing;
  u64 h = 0x9E3779B97F4A7C15ull;
  for (i64 path = 1; path < 400'000'000; path += 1 + path / 61)
    h = (h ^ static_cast<u64>(hearing.spreading_cdb(path))) * 0x100000001B3ull;
  CHECK(h == 4126094554679878209ull);
}

TEST_CASE("perception: the air takes a constant a kilometre") {
  const Hearing hearing;  // 498 hundredths of a dB a kilometre
  CHECK(hearing.absorption_cdb(0) == 0);
  CHECK(hearing.absorption_cdb(100000) == 498);
  CHECK(hearing.absorption_cdb(20000) == 100);  // 200 m: 1.0 dB at 1 kHz
  CHECK(hearing.absorption_cdb(100) == 0);      // a metre: 0.005 dB, under the unit

  HearingConfig still;
  still.absorption_cdb_per_km = 0;
  const Hearing none(still);
  CHECK(none.absorption_cdb(100000) == 0);
}

TEST_CASE("perception: the level that arrives is the source's less the path's three losses") {
  const Hearing hearing;
  CHECK(hearing.level_after(6000, 100, 0) == 6000);
  CHECK(hearing.level_after(6000, 10000, 0) == 6000 - 4000 - 50);
  CHECK(hearing.level_after(6000, 10000, 2) == 6000 - 4000 - 50 - 2000);
  // Farther is never louder, and an opening never helps.
  i32 last = hearing.level_after(9000, 1, 0);
  for (i64 path = 1; path < 10'000'000; path += 1 + path / 13) {
    const i32 level = hearing.level_after(9000, path, 0);
    CHECK(level <= last);
    CHECK(hearing.level_after(9000, path, 1) == level - 1000);
    last = level;
  }
}

TEST_CASE("perception: LOD policy: listeners at the farthest tiers are not asked") {
  const Hearing hearing;
  CHECK(hearing.asks(0));
  CHECK(hearing.asks(1));
  CHECK_FALSE(hearing.asks(2));
  CHECK_FALSE(hearing.asks(3));
  CHECK_FALSE(hearing.asks(200));
  // A nearer tier is never left out while a farther one is asked.
  bool asked_farther = false;
  for (u32 tier = 4; tier-- > 0;) {
    if (asked_farther) CHECK(hearing.asks(static_cast<u8>(tier)));
    asked_farther = asked_farther || hearing.asks(static_cast<u8>(tier));
  }
}

TEST_CASE("perception: the stance, and the config a host reads from the tunables") {
  const std::string_view determinism{k_determinism};
  CHECK(determinism == "hashed");
  const HearingConfig config = config_from_tunables();
  CHECK(config.max_visits == 256u);
  CHECK(config.absorption_cdb_per_km == 498);
  CHECK(config.opening_loss_cdb == 1000);
  CHECK(config.lod_tiers == k_lod_tiers);
}

TEST_CASE("perception: an opening is an edge the graph shows to be a link") {
  nav::RegionNode a;
  nav::RegionNode b;
  a.coord = nav::TileCoord{3, 4};
  b.coord = nav::TileCoord{3, 4};
  b.component = 1;
  CHECK(is_opening(a, b));  // two components of one tile: no border joins them
  b.coord = nav::TileCoord{4, 4};
  CHECK_FALSE(is_opening(a, b));  // neighbouring tiles: a border, or open ground
  b.coord = nav::TileCoord{3, 3};
  CHECK_FALSE(is_opening(a, b));
  b.coord = nav::TileCoord{4, 5};
  CHECK(is_opening(a, b));  // tiles that share no border
  b.coord = nav::TileCoord{9, 4};
  CHECK(is_opening(a, b));
}

TEST_CASE("perception: the hash reads the event and every heard listener") {
  SoundSource source;
  source.position = Vec3(1.0f, 2.0f, 3.0f);
  source.loudness_cdb = 6000;
  source.budget_cm = 5000;
  HearingResult result;
  const Heard heard[2] = {Heard{1, 5000, 300}, Heard{2, 4000, 900}};
  const u64 base = hash_heard(7, source, result, heard);
  CHECK(base == hash_heard(7, source, result, heard));
  CHECK(base != hash_heard(8, source, result, heard));

  SoundSource moved = source;
  moved.position.x = 1.01f;  // a centimetre
  CHECK(base != hash_heard(7, moved, result, heard));
  SoundSource same_cm = source;
  same_cm.position.x = 1.001f;  // under the unit: the same event
  CHECK(base == hash_heard(7, same_cm, result, heard));
  SoundSource louder = source;
  louder.loudness_cdb = 6001;
  CHECK(base != hash_heard(7, louder, result, heard));
  SoundSource wider = source;
  wider.budget_cm = 5001;
  CHECK(base != hash_heard(7, wider, result, heard));

  HearingResult capped = result;
  capped.capped = true;
  CHECK(base != hash_heard(7, source, capped, heard));
  const Heard quieter[2] = {Heard{1, 5000, 300}, Heard{2, 3999, 900}};
  CHECK(base != hash_heard(7, source, result, quieter));
  const Heard farther[2] = {Heard{1, 5000, 300}, Heard{2, 4000, 901}};
  CHECK(base != hash_heard(7, source, result, farther));
  CHECK(base != hash_heard(7, source, result, std::span<const Heard>(heard, 1)));
}
