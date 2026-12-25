// A placement record's content class (record_classes.h; roadmap C63).
#include <core/json/json.h>
#include <domain/geometry/cluster_file.h>
#include <domain/protocol/record_classes.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace engine::protocol {

namespace {

constexpr std::string_view k_none_level = "none";

// The category's entry in `out`, kept sorted by name.
RecordClass::Category& category_of(RecordClass& out, std::string_view name) {
  u32 at = 0;
  while (at < out.categories.size() && out.categories[at].name < name)
    ++at;
  if (at < out.categories.size() && out.categories[at].name == name) return out.categories[at];
  RecordClass::Category added;
  added.name = std::string(name);
  out.categories.insert(out.categories.begin() + at, std::move(added));
  return out.categories[at];
}

// One `levels` map: category name to level name.
bool read_levels(const JsonValue& levels, RecordClass& out) {
  if (!levels.is_object()) return false;
  for (const auto& [name, level] : levels.as_object()) {
    if (!content_class::Categories::valid_name(name) || !level.is_string()) return false;
    const std::string_view text = level.as_string();
    if (text == k_none_level) continue;
    Vector<std::string>& held = category_of(out, name).levels;
    u32 at = 0;
    while (at < held.size() && held[at] < text)
      ++at;
    if (at < held.size() && held[at] == text) continue;
    held.insert(held.begin() + at, std::string(text));
  }
  return true;
}

bool read_form(const JsonValue& value, RecordClass& out) {
  if (!value.is_object()) return false;
  for (const auto& [member, v] : value.as_object()) {
    if (member == "levels") {
      if (!read_levels(v, out)) return false;
    } else if (member == "materials") {
      if (!v.is_object()) return false;
      for (const auto& [material, own] : v.as_object()) {
        (void)material;
        if (!own.is_object()) return false;
        for (const auto& [inner, levels] : own.as_object()) {
          if (inner != "levels" || !read_levels(levels, out)) return false;
        }
      }
    } else {
      return false;
    }
  }
  return true;
}

const RecordClass::Category* find_category(const RecordClass& c, std::string_view name) {
  for (const RecordClass::Category& category : c.categories)
    if (category.name == name) return &category;
  return nullptr;
}

// The highest of `levels` on the table's ladder; a level the ladder lacks is its top.
u32 rank(const content_class::Categories& table, u32 category, const Vector<std::string>& levels) {
  u32 highest = 0;
  for (const std::string& level : levels) {
    const i32 at = table.level(category, level);
    const u32 r = at < 0 ? table.top(category) : static_cast<u32>(at);
    highest = std::max(highest, r);
  }
  return highest;
}

bool holds(const Vector<std::string>& levels, std::string_view level) {
  for (const std::string& l : levels)
    if (l == level) return true;
  return false;
}

bool ends_with_clusters(std::string_view path) {
  constexpr std::string_view k_suffix = ".clusters";
  if (path.size() < k_suffix.size()) return false;
  for (usize i = 0; i < k_suffix.size(); ++i) {
    char c = path[path.size() - k_suffix.size() + i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (c != k_suffix[i]) return false;
  }
  return true;
}

}  // namespace

void read_record_class(const JsonValue* value, RecordClass& out) {
  out.categories.clear();
  out.unreadable = false;
  out.raw.clear();
  if (value == nullptr || value->is_null()) return;
  if (read_form(*value, out)) {
    // A category every level of which was `none` says nothing.
    for (u32 i = out.categories.size(); i > 0; --i)
      if (out.categories[i - 1].levels.empty())
        out.categories.erase(out.categories.begin() + (i - 1));
    return;
  }
  out.categories.clear();
  out.unreadable = true;
  out.raw = write_json(*value);
}

bool class_falls(const content_class::Categories& table, const RecordClass& before,
                 const RecordClass& after, std::string& category) {
  category.clear();
  if (before.none()) return false;
  if (before.unreadable) return !after.unreadable || after.raw != before.raw;
  if (after.unreadable) {
    // It cannot be shown to hold any category that was there: the first of them is named.
    category = before.categories[0].name;
    return true;
  }
  for (const RecordClass::Category& was : before.categories) {
    const RecordClass::Category* now = find_category(after, was.name);
    const i32 known = table.find(was.name);
    bool falls = false;
    if (now == nullptr) {
      falls = true;
    } else if (known >= 0) {
      falls = rank(table, static_cast<u32>(known), now->levels) <
              rank(table, static_cast<u32>(known), was.levels);
    } else {
      // No ladder to order by: every name that was there must still be.
      for (const std::string& level : was.levels)
        falls = falls || !holds(now->levels, level);
    }
    if (falls) {
      category = was.name;
      return true;
    }
  }
  return false;
}

bool carries_class(const doc::Command& command) noexcept {
  // A null is the absence written out, which is how a typed record says it has none.
  const JsonValue* value = nullptr;
  switch (command.kind) {
    case doc::CommandKind::SetProperty:
      if (command.name == k_content_classes_property) value = &command.value;
      break;
    case doc::CommandKind::CreateObject:
      if (command.value.is_object()) value = command.value.find(k_content_classes_property);
      break;
    case doc::CommandKind::RestoreRecord:
      if (command.record.has_value())
        value = command.record->properties.find_value(k_content_classes_property);
      break;
    default: break;
  }
  return value != nullptr && !value->is_null();
}

JsonValue record_classes_json(const content_class::Categories& table,
                              const content_class::ContentClasses& classes,
                              const Vector<content_class::MaterialClass>* materials) {
  // The module's own rendering by name, without the ladders: a record holds names.
  JsonValue named = content_class::classes_json(table, classes, materials);
  JsonValue out = JsonValue::object();
  bool any = false;
  for (const std::string_view member :
       {std::string_view("levels"), std::string_view("materials")}) {
    JsonValue* v = named.find(member);
    if (v == nullptr || !v->is_object() || v->size() == 0) continue;
    if (member == "materials") {
      // The schema's form: a material's own classes are an object holding `levels`.
      JsonValue wrapped = JsonValue::object();
      for (const auto& [material, levels] : v->as_object()) {
        JsonValue own = JsonValue::object();
        own.set("levels", levels);
        wrapped.set(material, std::move(own));
      }
      out.set(member, std::move(wrapped));
    } else {
      out.set(member, std::move(*v));
    }
    any = true;
  }
  return any ? out : JsonValue();
}

bool read_class_file(const std::string& native, std::string& text, bool& present,
                     std::string& why) {
  std::error_code ec;
  const std::filesystem::path p(
      std::u8string_view(reinterpret_cast<const char8_t*>(native.data()), native.size()));
  const std::filesystem::file_status st = std::filesystem::symlink_status(p, ec);
  present = st.type() != std::filesystem::file_type::not_found;
  if (!present) return true;  // not found is an answer, whatever `ec` says of it
  if (ec || st.type() == std::filesystem::file_type::none) {
    why = "it cannot be looked at";
    return false;
  }
  const io::Status status = io::read_file(native, text);
  if (status == io::Status::Ok) return true;
  why = std::string(io::status_name(status));
  return false;
}

bool join_sidecar_beside(const content_class::Categories& table, std::string_view file,
                         content_class::ContentClasses& classes,
                         Vector<content_class::MaterialClass>* materials, std::string& error) {
  const std::string sidecar = content_class::sidecar_path_of(file);
  std::string text;
  std::string why;
  bool present = false;
  if (!read_class_file(sidecar, text, present, why)) {
    error = "the provenance sidecar beside it cannot be read: " + why;
    return false;
  }
  if (!present) return true;
  content_class::ContentClasses declared;
  Vector<content_class::MaterialClass> declared_materials;
  if (!content_class::read_sidecar_classes(table, text, declared, why, &declared_materials)) {
    error = "the provenance sidecar beside it cannot be read: " + why;
    return false;
  }
  classes = content_class::join(classes, declared);
  if (materials == nullptr) return true;
  for (content_class::MaterialClass& m : declared_materials) {
    bool joined = false;
    for (content_class::MaterialClass& have : *materials) {
      if (have.name != m.name) continue;
      have.classes = content_class::join(have.classes, m.classes);
      joined = true;
    }
    if (!joined) materials->push_back(std::move(m));
  }
  return true;
}

bool read_asset_classes(content_class::Categories& table, std::string_view asset, JsonValue& out,
                        std::string& error) {
  out = JsonValue();
  content_class::ContentClasses classes;
  Vector<content_class::MaterialClass> materials;
  if (ends_with_clusters(asset)) {
    // The header and the section table, then the one section: never the geometry.
    geometry::ClusterFileReader reader;
    std::string why;
    if (!reader.open(asset, nullptr, &why)) {
      // The answer goes to a client, and a file that will not open is named by its native path.
      if (why.find(asset) != std::string::npos) why = "it cannot be opened";
      error = "the container's section table cannot be read: " + why;
      return false;
    }
    const u64 count = reader.element_count(geometry::ClusterSection::ContentClasses);
    if (count != 0) {
      Vector<u8> record;
      u64 offset = 0;
      u64 bytes = 0;
      bool read =
          reader.range(geometry::ClusterSection::ContentClasses, 1u, 0, count, offset, bytes);
      if (read) {
        record.resize(static_cast<u32>(bytes));
        u64 got = 0;
        read = reader.file().read_at(offset, record.data(), bytes, got) == io::Status::Ok &&
               got == bytes;
      }
      if (!read) why = "section 54 could not be read";
      if (!read ||
          !content_class::decode_classes(table, std::span<const u8>(record.data(), record.size()),
                                         classes, why, &materials)) {
        error = "the container's content class cannot be read: " + why;
        return false;
      }
    }
  }
  if (!join_sidecar_beside(table, asset, classes, &materials, error)) return false;
  out = record_classes_json(table, classes, &materials);
  return true;
}

}  // namespace engine::protocol
