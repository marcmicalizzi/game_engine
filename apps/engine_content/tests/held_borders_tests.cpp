// `engine-content build` over a glTF whose node asks for its open borders to be held (geometry.md,
// "A module's open borders, held when its file asks"; roadmap G348): the summary's `held_borders`
// and `--no-hold-borders`. What the builder then keeps is content_build's and geometry's own tests.
#include <core/json/json.h>
#include <core/platform/process.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

struct Output {
  i32 exit_code = -1;
  std::string text;
};

Output run(std::vector<std::string> args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output out;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
    FAIL("cannot spawn engine-content: " << error);
    return out;
  }
  p.close_stdin();
  p.read_all(out.text);
  out.exit_code = p.wait();
  return out;
}

// A unit quad of two triangles, its node carrying `extras`.
bool write_quad(const std::string& dir, const std::string& stem, const std::string& extras) {
  const f32 positions[12] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
  const u32 indices[6] = {0, 1, 2, 0, 2, 3};
  std::ofstream bin(dir + "/" + stem + ".bin", std::ios::binary);
  bin.write(reinterpret_cast<const char*>(positions), sizeof(positions));
  bin.write(reinterpret_cast<const char*>(indices), sizeof(indices));
  std::ofstream gltf(dir + "/" + stem + ".gltf", std::ios::binary);
  gltf << "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
       << "\"nodes\":[{\"mesh\":0,\"extras\":" << extras << "}],"
       << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
       << "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
       << "\"min\":[0,0,0],\"max\":[1,1,0]},"
       << "{\"bufferView\":1,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}],"
       << "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
       << "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":24}],"
       << "\"buffers\":[{\"uri\":\"" << stem << ".bin\",\"byteLength\":72}]}";
  return bin.good() && gltf.good();
}

u64 held(const JsonValue& summary, const char* key) {
  const JsonValue* borders = summary.find("held_borders");
  REQUIRE(borders != nullptr);
  const JsonValue* value = borders->find(key);
  REQUIRE(value != nullptr);
  u64 number = 0;
  REQUIRE(value->get_u64(number));
  return number;
}

}  // namespace

TEST_CASE("engine-content: build says which open borders a file asked to have held") {
  const test::TempDir tmp("engine_content_held_borders");
  REQUIRE(tmp.ok());
  struct Case {
    const char* stem;
    const char* extras;
    bool refuse;  // --no-hold-borders
    u64 parts;
    u64 edges;
    u64 ignored;
  };
  // The quad's four sides are open and its diagonal is not; each corner is one vertex.
  const Case cases[] = {{"asks", "{\"hold_borders\":true}", false, 1, 4, 0},
                        {"refused", "{\"hold_borders\":true}", true, 0, 0, 0},
                        {"silent", "{\"note\":1}", false, 0, 0, 0},
                        {"one", "{\"hold_borders\":1}", false, 1, 4, 0},
                        {"wrong", "{\"hold_borders\":\"yes\"}", false, 0, 0, 1}};
  for (const Case& c : cases) {
    CAPTURE(c.stem);
    REQUIRE(write_quad(tmp.path(), c.stem, c.extras));
    std::vector<std::string> args{"build", tmp.file(std::string(c.stem) + ".gltf"),
                                  tmp.file(std::string(c.stem) + ".clusters")};
    if (c.refuse) args.push_back("--no-hold-borders");
    const Output built = run(args);
    REQUIRE_MESSAGE(built.exit_code == 0, built.text);
    JsonValue summary;
    REQUIRE(parse_json(built.text, summary).ok);
    CHECK(held(summary, "parts") == c.parts);
    CHECK(held(summary, "edges") == c.edges);
    CHECK(held(summary, "vertices") == c.edges);
    CHECK(held(summary, "ignored") == c.ignored);
  }
}
