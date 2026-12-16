// A scene file's one grammar (scene_text.h; F55; docs/subsystems/scene_gen.md, "A scene file's one
// grammar"). The one place in the tree that reads `engine.scene.Scene` from text: tools/lint.ps1's
// `scene-read` rule refuses a read of one anywhere else.

#include <domain/scene_gen/scene_text.h>

#include <domain/scene_gen/water_channel.h>

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <core/schema/json_text.h>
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
// reading out**: this function and its row in `read_scene_text`'s table below, and nothing else,
// since every reader of a scene file reads it here.
bool prepare_live_water(JsonValue& value, schema::ReadContext&, void*) {
  if (value.is_object()) {
    JsonValue list = JsonValue::array();
    list.push_back(std::move(value));
    value = std::move(list);
  }
  return true;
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
