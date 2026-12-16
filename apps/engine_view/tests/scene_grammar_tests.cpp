// Every reader of a scene file gives one answer (F55; scene_gen.md, "A scene file's one grammar"):
// the scene's load (`renderer::read_scene_file`, whose first stage is the grammar,
// `scene_gen::read_scene_file_text`), the props read before the load (`renderer::read_scene_props`),
// engine-view's actor read on a `--game` launch (`view::read_scene_actors`) and, where the build has
// the capability, the world sound's (`world_sound::read_scene_sound`). Each text carries one field
// read by its shape or one fault, and each was answered two ways before F55: a one-object
// `live_water` refused by the actor read and the sound stage ("live_water: expected an array"); an
// old water channel block refused by every reader but the load; a key given twice taken by the
// actor read and the sound stage, the last one winning, and refused by the load; a format other
// than engine.scene.v1 taken by every reader but the load. Here, in
// engine-view's tests, because they are the one target that links the renderer, the game runner's
// reads and the world sound together.

#include "../game_props.h"

#include <domain/scene_gen/scene_text.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>
#if ENGINE_VIEW_WORLD_SOUND
#include <systems/world_sound/world_sound.h>
#endif

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <schemas/scene.h>
#include <string>

using namespace engine;

namespace engine::view_test {
bool write_box_glb(const std::string& path);  // game_props_tests.cpp
}

namespace {

// A scene every reader can take: one mesh and one instance (the load refuses a scene with nothing
// to draw), then the fields the case is about.
std::string scene_text(const std::string& rest) {
  return R"({"format":"engine.scene.v1","name":"grammar",)"
         R"("meshes":[{"name":"box","path":"box.glb"}],)"
         R"("instances":[{"mesh":0,"translation":[0,0,0]}])" +
         rest + "}";
}

constexpr const char* k_area = R"({"name":"pool","origin":[0,0,0],"size":[8,8]})";
// A solved channel of two stations as the current version writes it, and as versions 3 to 5 wrote
// it, with `fit` (water_channel.h).
constexpr const char* k_channel =
    R"({"name":"run","points":[[0,0,0],[10,0,0]],"width_m":[2,2],"depth_m":[0.5,0.5],)"
    R"("slope":[0.001,0.001],"discharge_m3s":[1,1],"speed_mps":[1,1],"froude":[0.4,0.4]})";
constexpr const char* k_old_channel =
    R"({"name":"run","points":[[0,0,0],[10,0,0]],"width_m":[2,2],"depth_m":[0.5,0.5],)"
    R"("slope":[0.001,0.001],"discharge_m3s":[1,1],"speed_mps":[1,1],"froude":[0.4,0.4],)"
    R"("fit":{"narrowed":true}})";

// What each reader said of one file, and why, for the message.
struct Answers {
  bool grammar = false;
  bool props = false;
  bool actors = false;
  bool sound = false;
  scene::Scene file;
  std::string why;
};

Answers read_all(const std::string& path) {
  Answers a;
  std::string error;
  a.grammar = scene_gen::read_scene_file_text(path, scene_gen::SceneTextOptions{}, a.file, error);
  a.why += "grammar: " + error + "\n";
  Vector<renderer::SceneProp> props;
  error.clear();
  a.props = renderer::read_scene_props(path, props, error);
  a.why += "props: " + error + "\n";
  Vector<view::DeclaredActor> actors;
  error.clear();
  a.actors = view::read_scene_actors(path, false, actors, error);
  a.why += "actors: " + error + "\n";
#if ENGINE_VIEW_WORLD_SOUND
  scene::Sound sound;
  bool present = false;
  error.clear();
  a.sound = world_sound::read_scene_sound(path, sound, present, &error);
  a.why += "sound: " + error + "\n";
#else
  a.sound = a.grammar;  // a build with no sound stage: nothing of it to ask
#endif
  return a;
}

}  // namespace

TEST_CASE("scene grammar: every reader of a scene file gives one answer") {
  const test::TempDir tmp("engine_view_scene_grammar");
  REQUIRE(view_test::write_box_glb(tmp.file("box.glb")));
  const std::string object_path = tmp.file("object.json");
  const std::string list_path = tmp.file("list.json");
  const std::string old_path = tmp.file("old.json");
  const std::string new_path = tmp.file("new.json");
  const std::string twice_path = tmp.file("twice.json");
  const std::string list = std::string("[") + k_area + "]";
  REQUIRE(io::write_file(object_path, scene_text(std::string(",\"live_water\":") + k_area)) ==
          io::Status::Ok);
  REQUIRE(io::write_file(list_path, scene_text(",\"live_water\":" + list)) == io::Status::Ok);
  REQUIRE(io::write_file(old_path, scene_text(",\"live_water\":" + list +
                                              ",\"water_channels\":[" + k_old_channel + "]")) ==
          io::Status::Ok);
  REQUIRE(io::write_file(new_path, scene_text(",\"live_water\":" + list +
                                              ",\"water_channels\":[" + k_channel + "]")) ==
          io::Status::Ok);
  REQUIRE(io::write_file(twice_path, scene_text(",\"name\":\"again\"")) == io::Status::Ok);
  // A format this build does not read: the load alone refused it before F55.
  const std::string v2_path = tmp.file("v2.json");
  std::string v2 = scene_text("");
  const std::string v1_name = "engine.scene.v1";
  v2.replace(v2.find(v1_name), v1_name.size(), "engine.scene.v2");
  REQUIRE(io::write_file(v2_path, v2) == io::Status::Ok);

  // Accepted by all: the one-object `live_water` (Scene version 15) and the list (16), an old
  // channel block (WaterChannel 3 to 5, read through its migration) and the current one.
  const Answers object = read_all(object_path);
  const Answers listed = read_all(list_path);
  const Answers old_block = read_all(old_path);
  const Answers new_block = read_all(new_path);
  for (const Answers* a : {&object, &listed, &old_block, &new_block}) {
    const bool all_take = a->grammar && a->props && a->actors && a->sound;
    CHECK_MESSAGE(all_take, a->why);
  }
  // The same areas and the same channels from either shape.
  REQUIRE(object.file.live_water.size() == 1);
  CHECK(object.file.live_water == listed.file.live_water);
  REQUIRE(old_block.file.water_channels.size() == 1);
  CHECK(old_block.file.water_channels == new_block.file.water_channels);
  CHECK(old_block.file.live_water == object.file.live_water);
  // The load itself, on the texts it reads no further than the areas (a channel is the water
  // capability's to build, past the grammar): the same areas, carried as the file gave them.
  for (const std::string* path : {&object_path, &list_path}) {
    renderer::SceneDesc desc;
    std::string error;
    const bool loaded = renderer::read_scene_file(*path, desc, error);
    CHECK_MESSAGE(loaded, error);
    CHECK(desc.live_water == object.file.live_water);
  }

  // Refused by all: a key given twice, named by each in the grammar's words.
  const Answers twice = read_all(twice_path);
  const bool none_take = !twice.grammar && !twice.props && !twice.actors && !twice.sound;
  CHECK_MESSAGE(none_take, twice.why);
  renderer::SceneDesc desc;
  std::string error;
  CHECK_FALSE(renderer::read_scene_file(twice_path, desc, error));
  CHECK_MESSAGE(error.find("'name' is given twice in one object") != std::string::npos, error);

  // Refused by all: a format other than engine.scene.v1, in the load's words.
  const Answers other_format = read_all(v2_path);
  const bool none_read_v2 = !other_format.grammar && !other_format.props && !other_format.actors &&
                            !other_format.sound;
  CHECK_MESSAGE(none_read_v2, other_format.why);
  renderer::SceneDesc v2_desc;
  std::string v2_error;
  CHECK_FALSE(renderer::read_scene_file(v2_path, v2_desc, v2_error));
  CHECK_MESSAGE(v2_error.find("format is 'engine.scene.v2', not engine.scene.v1") !=
                    std::string::npos,
                v2_error);
}
