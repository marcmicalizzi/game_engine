// A scene file's one grammar (scene_text.h; F55; docs/subsystems/scene_gen.md, "A scene file's one
// grammar"). The one place in the tree that reads `engine.scene.Scene` from text: tools/lint.ps1's
// `scene-read` rule refuses a read of one anywhere else.

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <core/schema/json_text.h>
#include <domain/scene_gen/scene_text.h>
#include <domain/scene_gen/water_channel.h>
#include <foundation/io/vfs.h>

#include <schemas/scene.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::scene_gen {

namespace {

// The file's `water_channels`, read as a tree before it is mapped: dropped for the water's cook,
// which writes them (W120), and a block of versions 3 to 5 read through `WaterChannel`'s migration
// — a scene stores no version, so the block itself says which it is (water_channel.h).
bool prepare_water_channels(JsonValue& value, schema::ReadContext& ctx, void* without) {
  if (*static_cast<const bool*>(without)) value = JsonValue::array();
  JsonValue root = JsonValue::object();
  root.set("water_channels", std::move(value));
  const bool ok = migrate_scene_water_channels(root, ctx);
  value = std::move(*root.find("water_channels"));
  return ok;
}

// The file's `live_water`, read as a tree before it is mapped (W252): since `Scene` version 16 a
// list of areas; one object is version 15's one block, read as a list of one. A scene stores no
// version, so the block's shape says which it is (water_live.md, "A mixed area"). **W313 takes this
// reading out**: the object's first block of this function, and nothing else, since every reader of
// a scene file reads it here.
//
// Each area's edges (W279): since `LiveWater` version 4 an area names each edge's kind and value
// (`west`, a `LiveWaterEdge`, and its three); version 2's `open_west` and its three named an edge
// open or not. An area that names `open_<side>` was written before version 4, so the key says
// which: true reads as that side `Open`, false as a `Wall` (the default), and the old key is gone
// before the schema reads the area. An area that names a side both ways, or the old key as
// anything but a bool, is refused naming the key (water_live.md, "An edge's kind").
bool prepare_live_water(JsonValue& value, schema::ReadContext& ctx, void*) {
  if (value.is_object()) {
    JsonValue list = JsonValue::array();
    list.push_back(std::move(value));
    value = std::move(list);
  }
  if (!value.is_array()) return true;  // the schema's read refuses it, naming the field
  static constexpr const char* k_sides[4] = {"west", "east", "south", "north"};
  static constexpr const char* k_open_keys[4] = {"open_west", "open_east", "open_south",
                                                 "open_north"};
  // `LiveWaterEdgeKind`'s names in its order (schemas/scene.schema), 0 to 5.
  static constexpr const char* k_edge_kinds[6] = {"Wall", "Open",  "Outflow",
                                                  "Flux", "Stage", "Critical"};
  static constexpr const char* k_edge_kinds_said =
      "one of Wall, Open, Outflow, Flux, Stage, Critical (0 to 5)";
  bool ok = true;
  JsonValue::Array& areas = value.as_array();
  for (u32 i = 0; i < areas.size(); ++i) {
    JsonValue& area = areas[i];
    if (!area.is_object()) continue;
    for (u32 s = 0; s < 4; ++s) {
      const JsonValue* open = area.find(k_open_keys[s]);
      if (open == nullptr) continue;
      bool is_open = false;
      const char* refusal = nullptr;
      if (!open->get_bool(is_open))
        refusal = "expected a bool (an edge open or not, before LiveWater version 4)";
      else if (area.contains(k_sides[s]))
        refusal = "names its edge twice, by the open flag and by its kind: name the kind alone";
      if (refusal != nullptr) {
        ctx.push_field("live_water");
        ctx.push_index(i);
        ctx.push_field(k_open_keys[s]);
        ctx.error(refusal);
        ctx.pop();
        ctx.pop();
        ctx.pop();
        ok = false;
        continue;
      }
      area.as_object().erase(std::string(k_open_keys[s]));
      if (is_open) {
        JsonValue side = JsonValue::object();
        side.set("kind", JsonValue(std::string("Open")));
        area.set(k_sides[s], std::move(side));
      }
    }
    // A kind the step does not have is refused here, naming the key and what was written: the
    // schema reads an enumerator by number too and takes any byte, which the step would run as a
    // wall while the meets and the inflows took it for something else (W279).
    for (u32 s = 0; s < 4; ++s) {
      const JsonValue* side = area.find(k_sides[s]);
      const JsonValue* kind = side != nullptr && side->is_object() ? side->find("kind") : nullptr;
      if (kind == nullptr) continue;
      std::string refusal;
      std::string_view name;
      i64 number = 0;
      if (kind->get_string(name)) {
        bool known = false;
        for (const char* k : k_edge_kinds)
          known = known || name == k;
        if (!known) refusal = "unknown edge kind '" + std::string(name) + "': " + k_edge_kinds_said;
      } else if (kind->get_i64(number) && (number < 0 || number > 5)) {
        refusal =
            "edge kind " + std::to_string(number) + " is not one of 0 to 5: " + k_edge_kinds_said;
      }
      if (refusal.empty()) continue;
      ctx.push_field("live_water");
      ctx.push_index(i);
      ctx.push_field(k_sides[s]);
      ctx.push_field("kind");
      ctx.error(refusal);
      ctx.pop();
      ctx.pop();
      ctx.pop();
      ctx.pop();
      ok = false;
    }
  }
  return ok;
}

// The schema's diagnostics as one sentence, each `<field path>: <message>`.
std::string schema_errors(const schema::ReadContext& ctx) {
  std::string text;
  for (const schema::Diagnostic& d : ctx.diagnostics) {
    if (!text.empty()) text += "; ";
    text += d.path.empty() ? d.message : d.path + ": " + d.message;
  }
  return text.empty() ? std::string("not a valid scene") : text;
}

}  // namespace

bool read_scene_text(std::string_view text, const std::string& path,
                     const SceneTextOptions& options, scene::Scene& out, std::string& error) {
  // One grammar, and it is the schema's: an unknown field is refused with its path rather than
  // skipped, because a misspelt `"ground"` that quietly did nothing would float a building. Read
  // straight from the text, with no tree of the whole file (D40; core/schema/json_text.h): a forest
  // staging's file is 172 MB, and the tree path's verdicts are kept word for word.
  bool without = options.without_water_channels;
  const schema::TreeField trees[2] = {{"water_channels", &prepare_water_channels, &without},
                                      {"live_water", &prepare_live_water, nullptr}};
  schema::TextReadOptions read_options;
  read_options.tree_fields = std::span<const schema::TreeField>(trees, 2);
  // **Strictly** (C64; renderer.md, "Content classes at load"): a key given twice anywhere refuses
  // the file, naming the key, because the parser's ordinary rule (the last one wins) would let a
  // text merge or an append lose an instance's raise, or anything else the file says.
  read_options.parse.refuse_duplicate_keys = true;
  schema::ReadContext ctx;
  JsonParseResult parsed;
  const bool read = schema::read_json_text(out, text, ctx, parsed, read_options);
  if (!parsed.ok) {
    error = path + ":" + std::to_string(parsed.line) + ": " + parsed.message;
    if (!parsed.duplicate_key.empty())
      error += " ('" + parsed.duplicate_key + "' is given twice in one object)";
    return false;
  }
  if (!read || !ctx.ok()) {
    error = path + ": " + schema_errors(ctx);
    return false;
  }
  if (!out.format.empty() && out.format != "engine.scene.v1") {
    error = path + ": format is '" + out.format + "', not engine.scene.v1";
    return false;
  }
  return true;
}

bool read_scene_file_text(const std::string& path, const SceneTextOptions& options,
                          scene::Scene& out, std::string& error, std::string* text) {
  std::string bytes;
  const io::Status status = io::read_file(path, bytes);
  if (status != io::Status::Ok) {
    error = "cannot read " + path + ": " + std::string(io::status_name(status));
    return false;
  }
  const bool read = read_scene_text(bytes, path, options, out, error);
  if (text != nullptr) *text = std::move(bytes);
  return read;
}

}  // namespace engine::scene_gen
