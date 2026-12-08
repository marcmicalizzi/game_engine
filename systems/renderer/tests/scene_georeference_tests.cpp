// Where on the Earth a scene is, at the scene reader (W186; scene_gen.md, "Where on the Earth a
// scene is"): the file's block carried to the `SceneDesc` as it was given, a malformed one refusing
// the file with its path, and a file with none carrying none. No device.

#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr const char* k_ground = R"("terrain":{"size":17,"extent":16,"seed":1})";

}  // namespace

TEST_CASE("scene georeference: carried by the reader, refused when malformed, absent when absent") {
  const test::TempDir tmp("renderer_scene_georeference");
  const std::string with = tmp.file("with.json");
  REQUIRE(io::write_file(with, std::string(R"({"format":"engine.scene.v1","name":"geo",)") +
                                   k_ground +
                                   R"(,"georeference":{"horizontal_crs":"EPSG:2952",
            "vertical_crs":"EPSG:6647","origin_easting":314400,"origin_northing":4833900,
            "origin_height":76,"east":"PlusX","north":"MinusZ"}})") == io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(with, desc, error), error);
  REQUIRE(desc.georeference.has_value());
  CHECK(desc.georeference->horizontal_crs == "EPSG:2952");
  CHECK(desc.georeference->origin_northing == 4833900.0);
  CHECK(desc.georeference->north == scene::EngineAxis::MinusZ);

  // East and north on one axis: the file is refused, naming itself and the block.
  const std::string bad = tmp.file("bad.json");
  REQUIRE(io::write_file(bad, std::string(R"({"format":"engine.scene.v1","name":"geo",)") +
                                  k_ground +
                                  R"(,"georeference":{"horizontal_crs":"EPSG:2952",
            "vertical_crs":"EPSG:6647","east":"PlusX","north":"MinusX"}})") == io::Status::Ok);
  SceneDesc refused;
  error.clear();
  CHECK_FALSE(read_scene_file(bad, refused, error));
  CHECK_MESSAGE(error.find(bad) == 0, error);
  CHECK_MESSAGE(error.find("georeference") != std::string::npos, error);

  // No block: none carried.
  const std::string plain = tmp.file("plain.json");
  const std::string plain_text =
      std::string(R"({"format":"engine.scene.v1","name":"plain",)") + k_ground + "}";
  REQUIRE(io::write_file(plain, plain_text) == io::Status::Ok);
  SceneDesc none;
  REQUIRE_MESSAGE(read_scene_file(plain, none, error), error);
  CHECK_FALSE(none.georeference.has_value());
}

// W252 (water_live.md, "A mixed area"): since `Scene` version 16 the file's `live_water` is a list of
// areas, carried as the file gave them; a scene stores no version, so one object, version 15's one
// block, is read by its shape as a list of one. Nothing in them is read here.
TEST_CASE("scene live water: a list of areas, and the old block read as a list of one") {
  const test::TempDir tmp("renderer_scene_live_water");
  const std::string head = std::string(R"({"format":"engine.scene.v1","name":"areas",)") + k_ground;
  const std::string list = tmp.file("list.json");
  REQUIRE(io::write_file(list, head + R"(,"live_water":[
      {"name":"pond","tier":"Live","origin":[-4,-1,-4],"size":[8,8]},
      {"name":"brook","tier":"Mixed","origin":[0,-1,0],"size":[4,4],"bed_from_ground":true}]})") ==
          io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(list, desc, error), error);
  REQUIRE(desc.live_water.size() == 2u);
  CHECK(desc.live_water[0].name == "pond");
  CHECK(desc.live_water[1].tier == scene::LiveWaterTier::Mixed);
  const std::string old = tmp.file("old.json");
  REQUIRE(io::write_file(old, head + R"(,"live_water":
      {"name":"pond","tier":"Live","origin":[-4,-1,-4],"size":[8,8]}})") == io::Status::Ok);
  SceneDesc one;
  REQUIRE_MESSAGE(read_scene_file(old, one, error), error);
  REQUIRE(one.live_water.size() == 1u);
  CHECK(one.live_water[0].name == "pond");
  CHECK(one.live_water[0].tier == scene::LiveWaterTier::Live);
  // A shape that is neither is refused as the schema refuses it, naming the file.
  const std::string bad = tmp.file("bad.json");
  REQUIRE(io::write_file(bad, head + R"(,"live_water":"pond"})") == io::Status::Ok);
  SceneDesc refused;
  error.clear();
  CHECK_FALSE(read_scene_file(bad, refused, error));
  CHECK_MESSAGE(error.find(bad) == 0, error);
}