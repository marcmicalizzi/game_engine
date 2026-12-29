// The fields a schema marks `@path` and the walk over a value's JSON that reads them
// (core/schema/json_reflect.h; schemas/README.md, "`@path`").
#include <core/json/json.h>
#include <core/schema/json_reflect.h>

#include <doctest/doctest.h>

#include <schemas/features.h>
#include <schemas/paths_test.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::schema;
using namespace engine::schema_test::paths;

namespace {

using Found = std::vector<std::pair<std::string, std::string>>;

void note(void* context, std::string_view where, std::string_view path) {
  static_cast<Found*>(context)->emplace_back(std::string(where), std::string(path));
}

JsonValue parsed(std::string_view text) {
  JsonValue value;
  REQUIRE(parse_json(text, value).ok);
  return value;
}

Found paths_of(const TypeInfo& type, std::string_view text) {
  Found found;
  visit_path_fields(type, parsed(text), PathVisitor{&note, &found});
  return found;
}

}  // namespace

TEST_CASE("schema: @path reaches the field's descriptor as a flag") {
  const TypeInfo& prop = type_of<Prop>();
  CHECK(prop.find_field("mesh")->flags == FieldFlag::path);
  CHECK(prop.find_field("decals")->flags == FieldFlag::path);
  CHECK(prop.find_field("by_slot")->flags == FieldFlag::path);
  CHECK(prop.find_field("name")->flags == 0);
  CHECK(prop.find_field("materials")->flags == 0);  // its struct's fields say, not the field
  CHECK(type_of<Layer>().find_field("normal")->flags == FieldFlag::path);
  CHECK(has_path_fields(prop));
  CHECK(has_path_fields(type_of<Layer>()));
  CHECK(has_path_fields(type_of<Nested>()));  // only through the struct it holds
  CHECK(has_path_fields(type_of<Part>()));    // a type that names itself ends
  CHECK_FALSE(has_path_fields(type_of<Pathless>()));
  // Two fields of its own type and no path: a walk stopped by its depth alone would double at every
  // level and not come back.
  CHECK_FALSE(has_path_fields(type_of<Fork>()));
  CHECK_FALSE(has_path_fields(type_of<engine::schema_test::Everything>()));
  // An enum has no fields.
  CHECK_FALSE(has_path_fields(type_of<engine::schema_test::Color>()));
}

TEST_CASE("schema: the paths a value holds are its marked fields' strings, in field order") {
  const Found found = paths_of(type_of<Prop>(), R"({
    "name": "looks/like/a.png",
    "by_index": [[7, "seven.bin"], [9, ""], [11, "eleven"]],
    "mesh": "props/crate.glb",
    "thumbnail": "thumbs/crate",
    "decals": ["a.png", "", "content://b.an-extension-of-many-letters", "textures/"],
    "faces": ["front.png", "back.png"],
    "by_slot": {"lid": "lid.png", "base": "base.png"},
    "materials": {"layers": [
      {"name": "sand.png", "color": "sand/color.png", "normal": "sand/normal.png"},
      {"name": "rock", "color": "", "normal": "rock/normal"}]},
    "layer_by_name": {"moss": {"name": "moss", "color": "moss.png"}},
    "root": {"file": "root.bin", "parts": [{"file": "arm.bin", "parts": [{"file": "hand.bin"}]}]},
    "image": "image.png",
    "extra": {"mesh": "not/a/field.glb", "deep": ["x.png"]},
    "note": ["see ruins.png"],
    "weight": 2
  })");
  // Declaration order, whatever order the JSON was written in; an empty string is no path; a name
  // with no extension, an extension of any length and a directory are paths because the field
  // says so; `name`, `note` and everything under `extra` are not, whatever they look like.
  const Found expected = {
      {"mesh", "props/crate.glb"},
      {"thumbnail", "thumbs/crate"},
      {"decals[0]", "a.png"},
      {"decals[2]", "content://b.an-extension-of-many-letters"},
      {"decals[3]", "textures/"},
      {"faces[0]", "front.png"},
      {"faces[1]", "back.png"},
      {"by_slot[base]", "base.png"},  // a map's JSON object, in key order
      {"by_slot[lid]", "lid.png"},
      {"by_index[0]", "seven.bin"},  // a map with other keys: its pairs, by index
      {"by_index[2]", "eleven"},
      {"materials.layers[0].color", "sand/color.png"},
      {"materials.layers[0].normal", "sand/normal.png"},
      {"materials.layers[1].normal", "rock/normal"},
      {"layer_by_name[moss].color", "moss.png"},
      {"root.file", "root.bin"},
      {"root.parts[0].file", "arm.bin"},
      {"root.parts[0].parts[0].file", "hand.bin"},
      {"image", "image.png"},
  };
  CHECK(found == expected);
}

TEST_CASE("schema: a value that is not its field's shape holds no path, and nothing is refused") {
  // A number where the string goes, a string where the array goes, a null optional, a member the
  // type does not declare: the walk reads what is there and never validates.
  const Found found = paths_of(type_of<Prop>(), R"({
    "mesh": 4,
    "thumbnail": null,
    "decals": "one.png",
    "faces": ["front.png", 2, ["nested.png"]],
    "by_slot": ["a.png"],
    "materials": "materials.json",
    "root": {"file": {"x": "y.png"}, "parts": "parts.bin"},
    "undeclared": "undeclared.png"
  })");
  CHECK(found == Found{{"faces[0]", "front.png"}});
  CHECK(paths_of(type_of<Prop>(), R"("props/crate.glb")").empty());  // not an object at all
  CHECK(paths_of(type_of<Pathless>(), R"({"name": "a.png", "tags": ["b.png"]})").empty());
  // No visitor: nothing to call.
  visit_path_fields(type_of<Prop>(), parsed(R"({"mesh": "m.glb"})"), PathVisitor{});
}

TEST_CASE("schema: a member under a field's former name is that field's path") {
  CHECK(paths_of(type_of<Prop>(), R"({"texture": "old.png"})") == Found{{"image", "old.png"}});
  // The current name wins when a value carries both (a reader of the value refuses it; the walk
  // does not validate).
  CHECK(paths_of(type_of<Prop>(), R"({"texture": "old.png", "image": "new.png"})") ==
        Found{{"image", "new.png"}});
}

TEST_CASE("schema: one member's paths, for a holder whose members are not one object") {
  const TypeInfo& prop = type_of<Prop>();
  Found found;
  const PathVisitor visitor{&note, &found};
  visit_path_field(prop, "mesh", parsed(R"("props/crate.glb")"), visitor);
  visit_path_field(prop, "name", parsed(R"("props/name.glb")"), visitor);
  visit_path_field(prop, "undeclared", parsed(R"("props/other.glb")"), visitor);
  visit_path_field(prop, "texture", parsed(R"("old.png")"), visitor);  // a former name
  visit_path_field(prop, "materials", parsed(R"({"layers": [{"color": "c.png"}]})"), visitor);
  visit_path_field(prop, "extra", parsed(R"({"mesh": "x.glb"})"), visitor);
  const Found expected = {
      {"mesh", "props/crate.glb"},
      {"image", "old.png"},
      {"materials.layers[0].color", "c.png"},
  };
  CHECK(found == expected);
}
