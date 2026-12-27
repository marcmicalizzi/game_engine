// End to end: a streamed world at a mesh room too small for its tiles (world.md, "A tile the room
// refuses draws what it can"; roadmap W449). Every tile has a post, whose mesh the load made, and a
// footbridge, whose mesh arrives with the tile; the smallest room there is takes some bridges and
// refuses the rest. A camera held over the middle sees every tile's post all the same, the frame's
// record counts what was refused, what of it is drawn and what is not, and the summary's `refused`
// says the same of the run. Compiled where the world, the authored placements and the bridges are;
// skips (exit 3) on a machine with no Vulkan device, after its premises.
#include "view_process.h"

#include <core/json/json.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

constexpr i32 k_side = 5;  // tiles a side, the camera over the middle one
constexpr u32 k_tiles = 25;
constexpr f64 k_tile_m = 32.0;
constexpr u32 k_pixels = 480;  // a side
constexpr u32 k_frames = 120;

// The camera: high over the middle tile's centre and a metre off the vertical, so it has an up.
constexpr f64 k_eye_y = 170.0;
constexpr f64 k_eye_z = 17.0;
constexpr f64 k_fov_deg = 55.0;

// The clusters a room of 1 MiB, the smallest `renderer.meshes.budget_mib` there is, can hold
// (`GpuScene::lay_out_mesh_slots`): a cluster of 64 vertices and 124 triangles is its descriptor,
// its LOD record, its material word, a 16-bit position and the attributes a vertex and a packed
// word a triangle, and with ray tracing a float position a vertex and three index bytes a triangle
// more. So the room is between these two whichever device draws it.
constexpr u64 k_room_bytes = 1024 * 1024;
constexpr u64 k_room_least = k_room_bytes / (48 + 48 + 4 + 64 * (6 + 8 + 12) + 124 * (4 + 3));
constexpr u64 k_room_most = k_room_bytes / (48 + 48 + 4 + 64 * (6 + 8) + 124 * 4);

struct Point {
  f64 x = 0;
  f64 y = 0;
  f64 z = 0;
};

f64 tile_centre(i32 tile) { return (static_cast<f64>(tile) + 0.5) * k_tile_m; }

// One clapper bridge a tile, 10 m south of its post, over a gully 12 m deep: its three piers are
// some eighty rough stones, so a bridge is a mesh of thousands of triangles and a few hundred
// clusters at the most. Its banks stand at the ground's height, so it needs steps and no earthwork.
std::string bridges_params() {
  std::string text = R"({"name":"gullies","seed":449,"crossings":[)";
  u32 station = 0;
  for (i32 tz = -k_side / 2; tz <= k_side / 2; ++tz) {
    for (i32 tx = -k_side / 2; tx <= k_side / 2; ++tx) {
      const i64 x_mm = static_cast<i64>(tile_centre(tx) * 1000.0);
      const i64 z_mm = static_cast<i64>(tile_centre(tz) * 1000.0) + 10'000;
      text += station == 0 ? "" : ",";
      text += R"({"route":0,"line":1,"station":)" + std::to_string(station) + R"(,"x_mm":)" +
              std::to_string(x_mm) + R"(,"z_mm":)" + std::to_string(z_mm) +
              R"(,"dir_x":10000,"dir_z":0,"width_mm":8000,"bed_mm":-12000,"water_mm":-11000,)"
              R"("d84_mm":300,"tread_mm":600,"profile_step_mm":2000,)"
              R"("profile_mm":[0,0,0,-6000,-12000,-6000,0,0,0]})";
      ++station;
    }
  }
  return text + "]}";
}

// The post is the committed turned block at a quarter of its size, 6 by 2.5 m and 3 m tall, at the
// tile's centre: the scene's own mesh, resident from the load.
std::string scene_text(const std::string& params) {
  std::string text =
      R"({"format":"engine.scene.v1","name":"refused-tiles",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Waves"},"world":{"tile_size":32,"rings":[{"radius":4}]},)"
      R"("meshes":[{"name":"post","path":"post.gltf"}],"instances":[)";
  bool first = true;
  for (i32 tz = -k_side / 2; tz <= k_side / 2; ++tz) {
    for (i32 tx = -k_side / 2; tx <= k_side / 2; ++tx) {
      text += first ? "" : ",";
      first = false;
      text += R"({"mesh":0,"name":"post )" + std::to_string(tx) + " " + std::to_string(tz) +
              R"(","translation":[)" + std::to_string(tile_centre(tx)) + ",0," +
              std::to_string(tile_centre(tz)) + R"(],"ground":true,"scale":[0.25,0.25,0.25]})";
    }
  }
  return text + R"(],"placements":[{"generator":"bridges","params":)" + params + "}]}";
}

// The held camera's path: one place for its whole length, and a marker at its last frame.
std::string path_text() {
  const std::string key = R"("position":[16,170,17],"target":[16,0,16],"fov_deg":55})";
  return R"({"format":"engine.camera-path.v1","name":"held","fps":10,"keys":[{"time":0,)" + key +
         R"(,{"time":11.9,)" + key + R"(],"markers":[{"frame":119,"name":"held"}]})";
}

// The pixel (row by row from the top) a world point falls on under that camera.
u32 pixel_of(const Point& p) {
  // Forward is target less eye, (0, -170, -1); its right is +x and its up nearly -z.
  const f64 length = std::sqrt(k_eye_y * k_eye_y + 1.0);
  const f64 fy = -k_eye_y / length;
  const f64 fz = -1.0 / length;
  const Point d{p.x - 16.0, p.y - k_eye_y, p.z - k_eye_z};
  const f64 depth = d.y * fy + d.z * fz;
  const f64 up = d.y * -fz + d.z * fy;
  const f64 half = std::tan(k_fov_deg * 0.5 * 3.14159265358979323846 / 180.0);
  const f64 column = (1.0 + d.x / (depth * half)) * 0.5 * k_pixels;
  const f64 row = (1.0 - up / (depth * half)) * 0.5 * k_pixels;
  REQUIRE(column >= 0.0);
  REQUIRE(column < static_cast<f64>(k_pixels));
  REQUIRE(row >= 0.0);
  REQUIRE(row < static_cast<f64>(k_pixels));
  return static_cast<u32>(row) * k_pixels + static_cast<u32>(column);
}

// A count, or a frame that may be -1, as the schema types them. A field that is not there is said
// and read as a number no check here asks for, so the case goes on to the picture.
u64 field_u64(const JsonValue& object, const char* name) {
  const JsonValue* v = object.find(name);
  u64 out = 0;
  const bool read = v != nullptr && v->get_u64(out);
  CHECK_MESSAGE(read, "no whole number named " << name);
  return read ? out : ~u64{0};
}
i64 field_i64(const JsonValue& object, const char* name) {
  const JsonValue* v = object.find(name);
  i64 out = 0;
  const bool read = v != nullptr && v->get_i64(out);
  CHECK_MESSAGE(read, "no whole number named " << name);
  return read ? out : i64{-2};
}

}  // namespace

TEST_CASE("engine-view: tiles the mesh room refuses still show what the load made") {
  const test::TempDir tmp("engine_view_refused_tiles");
  const std::string params = bridges_params();
  const std::string committed = "content/test-scenes/turned-boxes/turned-block.gltf";
  std::string post;
  REQUIRE(io::read_file(test::data_path(ENGINE_SOURCE_DIR "/" + committed, committed), post) ==
          io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("post.gltf"), post) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("scene.json"), scene_text(params)) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("path.json"), path_text()) == io::Status::Ok);

  // The premises, with no device: the bridges, built as the host builds them, against the room.
  const std::string ddc = tmp.file("ddc");
  u64 clusters = 0;
  u64 largest = 0;
  {
    JsonValue layer;
    REQUIRE(parse_json(params, layer).ok);
    const scene_gen::PlacementGeneratorDesc* desc =
        scene_gen::GeneratorRegistry::global().find_placement("bridges");
    REQUIRE(desc != nullptr);
    scene_gen::Context context;
    context.ddc = ddc;
    context.tile_size = static_cast<f32>(k_tile_m);
    void* state = nullptr;
    std::string error;
    REQUIRE_MESSAGE(desc->open(layer, context, &state, &error), error);
    scene_gen::Placements bridges;
    const bool expanded = desc->expand(state, context, bridges, &error);
    desc->close(state);
    REQUIRE_MESSAGE(expanded, error);
    REQUIRE(bridges.meshes.size() == k_tiles);  // a mesh a tile
    renderer::PlacementMeshOptions options;
    options.ddc = ddc;
    for (const scene_gen::PlacementMesh& mesh : bridges.meshes) {
      renderer::PlacementMeshData data;
      REQUIRE_MESSAGE(renderer::load_placement_mesh(mesh, options, data, error), error);
      clusters += data.lod.mesh.clusters.size();
      largest = std::max<u64>(largest, data.lod.mesh.clusters.size());
    }
  }
  MESSAGE(k_tiles << " bridges of " << clusters << " clusters, the largest " << largest
                  << "; the room holds " << k_room_least << " to " << k_room_most);
  // The room cannot hold them all, so a tile is refused, and it holds any one, so a tile is not. A
  // refused tile's post needs none of the room: it is the scene's mesh. Both are expected with
  // room to spare, by an estimate made by reading and not measured (2026-12-27): a bridge is 90 to
  // 170 clusters with its coarser levels, so 25 of them are about 2,200 to 4,200 against 702, and
  // the largest is about 170 against 398.
  REQUIRE(clusters > k_room_most);
  REQUIRE(largest <= k_room_least);

  // The far forest is off (no instance is tall enough for it), so a post the tail does not draw is
  // not in the picture in another form.
  const std::string shots = tmp.file("shots");
  const std::string jsonl = tmp.file("held.jsonl");
  std::string output;
  const i32 exit_code = view_test::run_program(
      test::app_path(ENGINE_APP_PATH),
      {"--scene",       tmp.file("scene.json"),
       "--camera-path", tmp.file("path.json"),
       "--offscreen",   "--width",
       std::to_string(k_pixels), "--height",
       std::to_string(k_pixels), "--frames",
       std::to_string(k_frames), "--shadows",
       "off",           "--repeat",
       "1",             "--benchmark",
       jsonl,           "--marker-captures",
       shots,           "--capture-channels",
       "ids",           "--tunable",
       "renderer.meshes.budget_mib=1", "--tunable",
       "renderer.far_forest.min_height_m=1000", "--ddc",
       ddc},
      output);
  if (exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << output);
    return;
  }
  REQUIRE_MESSAGE(exit_code == 0, output);

  // The run's own premises, before anything is judged: a record a frame, each with its `world`, a
  // summary, and the capture of the marker. From there on every line is a CHECK, so the records'
  // counts, the summary's and the picture's pixels are each looked at whatever the others say.
  std::string text;
  REQUIRE(io::read_file(jsonl, text) == io::Status::Ok);
  std::istringstream lines(text);
  u32 records = 0;
  u64 refused = 0;
  u64 drawn = 0;
  u64 left_out = 0;
  u64 worst_tiles = 0;
  u64 worst_drawn = 0;
  u64 worst_left_out = 0;
  u64 left_out_frames = 0;
  JsonValue summary;
  for (std::string line; std::getline(lines, line);) {
    if (line.empty()) continue;
    JsonValue value;
    REQUIRE_MESSAGE(parse_json(line, value).ok, line);
    if (value.find("format") != nullptr) {
      summary = std::move(value);
      continue;
    }
    const JsonValue* world = value.find("world");
    REQUIRE((world != nullptr && world->is_object()));
    ++records;
    refused = field_u64(*world, "refused_tiles");
    drawn = field_u64(*world, "refused_drawn");
    left_out = field_u64(*world, "refused_left_out");
    worst_tiles = std::max(worst_tiles, refused);
    worst_drawn = std::max(worst_drawn, drawn);
    worst_left_out = std::max(worst_left_out, left_out);
    left_out_frames += left_out > 0 ? 1u : 0u;
  }
  MESSAGE("the last of " << records << " frames: " << refused << " tiles refused, " << drawn
                         << " of their placements drawn and " << left_out << " not");
  REQUIRE(records == k_frames);
  REQUIRE_MESSAGE(summary.is_object(), "the run wrote no summary");
  std::string held;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(shots, ec)) {
    const std::string file = entry.path().generic_string();
    if (std::string_view(file).ends_with("-held.ids.bin")) held = file;
  }
  REQUIRE_MESSAGE(!held.empty(), "no ids capture of the marker `held` in " << shots);
  std::string ids;
  REQUIRE(io::read_file(held, ids) == io::Status::Ok);
  REQUIRE(ids.size() == usize{k_pixels} * k_pixels * 12);  // instance, cluster, triangle: u32 each

  // The counts. A tile is two placements, its post and its bridge, so R refused tiles have 2R: the
  // R posts are drawn and the R bridges are not. Without `admit_meshes`' call of `draw_resident`
  // none of the 2R is drawn: `drawn` is 0 and `left_out` 2R, so the third and fourth checks are red
  // and so are the posts' pixels below, while R stands and a thing is left out in the last frame
  // either way.
  CHECK(refused > 0);
  CHECK(refused < k_tiles);
  CHECK(drawn == refused);     // each one's post
  CHECK(left_out == refused);  // each one's bridge
  const JsonValue* block = summary.find("refused");
  const bool summed = block != nullptr && block->is_object();
  CHECK_MESSAGE(summed, "the summary has no `refused` block");
  if (summed) {
    CHECK(field_u64(*block, "records") == records);
    CHECK(field_u64(*block, "worst_tiles") == worst_tiles);
    CHECK(field_u64(*block, "worst_drawn") == worst_drawn);
    CHECK(field_u64(*block, "worst_left_out") == worst_left_out);
    CHECK(field_u64(*block, "left_out_frames") == left_out_frames);
    // The bridges the room refused are left out still at the end. -1 where no frame left any out.
    CHECK(field_i64(*block, "last_left_out_frame") == static_cast<i64>(k_frames) - 1);
  }

  // The picture after as many frames of holding still: a post at every tile's centre, each an
  // instance of its own and none of them the ground, whose instances are what the tiles' corners
  // show (no post or bridge reaches one).
  const auto instance_at = [&ids](const Point& p) {
    u32 word = 0;
    std::memcpy(&word, ids.data() + usize{pixel_of(p)} * 12, sizeof(word));
    return word;
  };
  std::vector<u32> ground;
  for (i32 tz = -k_side / 2; tz <= k_side / 2 + 1; ++tz)
    for (i32 tx = -k_side / 2; tx <= k_side / 2 + 1; ++tx)
      ground.push_back(instance_at({tx * k_tile_m, 0.0, tz * k_tile_m}));
  std::vector<u32> posts;
  for (i32 tz = -k_side / 2; tz <= k_side / 2; ++tz) {
    for (i32 tx = -k_side / 2; tx <= k_side / 2; ++tx) {
      INFO("tile " << tx << " " << tz);
      const u32 word = instance_at({tile_centre(tx), 3.0, tile_centre(tz)});
      CHECK(word != 0xffffffffu);
      const bool on_ground = std::find(ground.begin(), ground.end(), word) != ground.end();
      CHECK_FALSE(on_ground);
      if (!on_ground) posts.push_back(word);
    }
  }
  std::sort(posts.begin(), posts.end());
  posts.erase(std::unique(posts.begin(), posts.end()), posts.end());
  MESSAGE("the held picture shows " << posts.size() << " of " << k_tiles << " posts");
  CHECK(posts.size() == k_tiles);
}
