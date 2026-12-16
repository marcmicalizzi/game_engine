// A scene file's one grammar (scene_text.h; F55; scene_gen.md, "A scene file's one grammar"), the
// function alone: the fields read by their shape (a one-object `live_water`, an old water channel
// block), the water cook's option, the strict parse, the schema's refusal, the format and the file.
// What every reader of a scene file gets from it is held in engine-view's tests
// (apps/engine_view/tests/scene_grammar_tests.cpp), where the readers can all be linked.
#include <domain/scene_gen/scene_text.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <schemas/scene.h>
#include <string>

using namespace engine;
using namespace engine::scene_gen;

namespace {

constexpr const char* k_area = R"({"name":"pool","origin":[0,0,0],"size":[8,8]})";
// A solved channel of two stations as the current version writes it, and the same block as
// versions 3 to 5 wrote it: with `fit`, which version 6 removed (water_channel.h).
constexpr const char* k_channel =
    R"({"name":"run","points":[[0,0,0],[10,0,0]],"width_m":[2,2],"depth_m":[0.5,0.5],)"
    R"("slope":[0.001,0.001],"discharge_m3s":[1,1],"speed_mps":[1,1],"froude":[0.4,0.4]})";
constexpr const char* k_old_channel =
    R"({"name":"run","points":[[0,0,0],[10,0,0]],"width_m":[2,2],"depth_m":[0.5,0.5],)"
    R"("slope":[0.001,0.001],"discharge_m3s":[1,1],"speed_mps":[1,1],"froude":[0.4,0.4],)"
    R"("fit":{"narrowed":true}})";

std::string scene_with(const std::string& live_water, const std::string& channel) {
  return R"({"format":"engine.scene.v1","name":"grammar","live_water":)" + live_water +
         R"(,"water_channels":[)" + channel + "]}";
}

}  // namespace

TEST_CASE("scene text: one live_water object reads as a list of one, as the list does") {
  scene::Scene object;
  scene::Scene list;
  std::string error;
  REQUIRE_MESSAGE(read_scene_text(scene_with(k_area, k_channel), "object.json", {}, object, error),
                  error);
  REQUIRE_MESSAGE(read_scene_text(scene_with(std::string("[") + k_area + "]", k_channel),
                                  "list.json", {}, list, error),
                  error);
  REQUIRE(object.live_water.size() == 1);
  CHECK(object.live_water[0].name == "pool");
  CHECK(object == list);
}

TEST_CASE("scene text: an old water channel block reads through its migration, as the new one") {
  scene::Scene old_block;
  scene::Scene new_block;
  std::string error;
  REQUIRE_MESSAGE(
      read_scene_text(scene_with(k_area, k_old_channel), "old.json", {}, old_block, error), error);
  REQUIRE_MESSAGE(
      read_scene_text(scene_with(k_area, k_channel), "new.json", {}, new_block, error), error);
  REQUIRE(old_block.water_channels.size() == 1);
  CHECK(old_block.water_channels[0].points.size() == 2);
  CHECK(old_block == new_block);
}

TEST_CASE("scene text: the water cook's option leaves the channels unread, a broken block too") {
  const std::string text = scene_with(k_area, R"({"name":"run","not_a_field":1})");
  scene::Scene file;
  std::string error;
  CHECK_FALSE(read_scene_text(text, "cook.json", {}, file, error));
  CHECK_MESSAGE(error.find("not_a_field") != std::string::npos, error);
  SceneTextOptions cook;
  cook.without_water_channels = true;
  REQUIRE_MESSAGE(read_scene_text(text, "cook.json", cook, file, error), error);
  CHECK(file.water_channels.empty());
  CHECK(file.live_water.size() == 1);
}

TEST_CASE("scene text: a key given twice refuses the text, naming the key") {
  scene::Scene file;
  std::string error;
  CHECK_FALSE(read_scene_text("{\n\"name\":\"a\",\n\"name\":\"b\"\n}", "twice.json", {}, file,
                              error));
  CHECK_MESSAGE(error.rfind("twice.json:", 0) == 0, error);
  CHECK_MESSAGE(error.find("'name' is given twice in one object") != std::string::npos, error);
}

TEST_CASE("scene text: a field the scene does not have and a format not v1 are refused") {
  scene::Scene file;
  std::string error;
  CHECK_FALSE(read_scene_text(R"({"name":"a","grond":1})", "field.json", {}, file, error));
  CHECK_MESSAGE(error.rfind("field.json: ", 0) == 0, error);
  CHECK_MESSAGE(error.find("grond") != std::string::npos, error);
  CHECK_FALSE(read_scene_text(R"({"format":"engine.scene.v2"})", "format.json", {}, file, error));
  CHECK(error == "format.json: format is 'engine.scene.v2', not engine.scene.v1");
  // No format at all is the default's, and reads.
  REQUIRE_MESSAGE(read_scene_text(R"({"name":"a"})", "none.json", {}, file, error), error);
  CHECK(file.name == "a");
}

TEST_CASE("scene text: a file is read whole, its bytes kept, and a missing one refused") {
  const test::TempDir tmp("scene_gen_scene_text");
  const std::string path = tmp.file("scene.json");
  const std::string text = scene_with(k_area, k_channel);
  REQUIRE(io::write_file(path, text) == io::Status::Ok);
  scene::Scene file;
  std::string error;
  std::string bytes;
  REQUIRE_MESSAGE(read_scene_file_text(path, {}, file, error, &bytes), error);
  CHECK(bytes == text);
  CHECK(file.live_water.size() == 1);
  CHECK_FALSE(read_scene_file_text(tmp.file("missing.json"), {}, file, error));
  CHECK_MESSAGE(error.rfind("cannot read ", 0) == 0, error);
}
