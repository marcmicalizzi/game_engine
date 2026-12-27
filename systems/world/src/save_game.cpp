#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <core/schema/materialize.h>
#include <core/schema/type_info.h>
#include <foundation/io/vfs.h>
#include <foundation/store/event_log.h>
#include <systems/world/door_events.h>
#include <systems/world/layer_switches.h>
#include <systems/world/save_game.h>
#include <systems/world/state_hash.h>

#include <algorithm>
#include <filesystem>
#include <schemas/doc.h>
#include <schemas/world.h>
#include <schemas/world_layers.h>
#include <schemas/world_tiles.h>
#include <string>
#include <utility>

namespace engine::world {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_world_save, "world.save");

std::string io_message(std::string_view what, std::string_view path, io::Status status) {
  return std::string(what) + " '" + std::string(path) + "': " + io::status_name(status);
}

bool within(const std::string& path, const std::string& dir) {
  return path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 &&
                         path[dir.size()] == '/');
}

// An empty or absent directory, made; anything else is refused, so a save never lands on top of
// another one's files or a load on top of a document.
bool fresh_directory(const std::string& dir, const char* what, std::string& error) {
  if (io::exists(dir)) {
    Vector<io::DirEntry> entries;
    const io::Status listed = io::list_directory(dir, entries);
    if (listed != io::Status::Ok) {
      error = io_message(std::string("cannot read the ") + what + " directory", dir, listed);
      return false;
    }
    if (!entries.empty()) {
      error = std::string("the ") + what + " directory '" + dir +
              "' is not empty: it is written into a new directory, never over one";
      return false;
    }
    return true;
  }
  const io::Status made = io::make_directories(dir);
  if (made != io::Status::Ok) {
    error = io_message(std::string("cannot create the ") + what + " directory", dir, made);
    return false;
  }
  return true;
}

// **A save's file is read where its manifest names it, through no link** (T191). A manifest path
// passes a lexical check (relative, no `..`), but `document/layers` may be a symbolic link or a
// junction to anywhere the host can read, and every read below followed it: the hash check gave a
// client the size of any file it named, and the restore copied it into the world. A save is files
// `write_save` wrote, never a link, so the rule is stricter than the document store's (which
// follows a link that stays inside): the file's resolved path must be the save's resolved directory
// with the manifest's path appended, component for component, so a link anywhere below the save's
// directory — even one back inside it — is refused. The save's own directory is resolved, so a save
// that is itself reached through a link (a mounted drive, a linked saves folder) is not.
class SaveRoot {
 public:
  explicit SaveRoot(const std::string& root) : root_(root) {}

  // True when `relative` (a manifest path, '/'-separated, already held to the lexical rule) is
  // reached from the save's directory through no link. Asked before whether the file exists, so a
  // link's target is never told apart by "missing": each component is looked at without following
  // it (a dangling link is still a link), and what exists is resolved and compared whole, which
  // catches any other redirection the platform has.
  bool in_place(std::string_view relative) const {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!resolved_) {
      resolved_ = true;
      real_root_ = fs::canonical(native(root_), ec);
      if (ec) real_root_.clear();
    }
    if (real_root_.empty()) return false;
    fs::path walked = native(root_);
    fs::path expected = real_root_;
    usize start = 0;
    for (usize i = 0; i <= relative.size(); ++i) {
      if (i < relative.size() && relative[i] != '/') continue;
      // An empty component is refused, never skipped: the walk and `save_path_admissible` must
      // name the same file, and a skipped one let `document//abs` pass here and be written there.
      if (i == start) return false;
      {
        const fs::path name = native(relative.substr(start, i - start));
        walked /= name;
        expected /= name;
        const fs::file_status st = fs::symlink_status(walked, ec);
        if (ec || !fs::exists(st)) return true;  // missing from here on: the caller says so
        if (fs::is_symlink(st)) return false;
#ifdef _MSC_VER
        if (st.type() == fs::file_type::junction) return false;
#endif
      }
      start = i + 1;
    }
    const fs::path real = fs::canonical(walked, ec);
    return !ec && real == expected;
  }

 private:
  // Native paths are UTF-8 (foundation/io), not the narrow code page a std::string means on
  // Windows.
  static std::filesystem::path native(std::string_view s) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
  }

  std::string root_;
  mutable bool resolved_ = false;
  mutable std::filesystem::path real_root_;
};

std::string outside_itself(std::string_view path) {
  return "the save names a file outside itself: '" + std::string(path) + "'";
}

std::string through_link(std::string_view path) {
  return "the save's file " + std::string(path) +
         " is reached through a link (a symbolic link or a junction), which a save may not hold";
}

// A directory tree, file by file. At the top of a document directory the store's own files are
// left out: the store is backed up, never copied while it may be open. Writing a save only: the
// document is the session's own directory. A restore copies the files the manifest lists, never a
// tree (`restore_save_files`).
bool copy_tree(const std::string& from, const std::string& to, bool skip_store,
               std::string& error) {
  const io::Status made = io::make_directories(to);
  if (made != io::Status::Ok) {
    error = io_message("cannot create", to, made);
    return false;
  }
  Vector<io::DirEntry> entries;
  const io::Status listed = io::list_directory(from, entries);
  if (listed != io::Status::Ok) {
    error = io_message("cannot read", from, listed);
    return false;
  }
  std::string bytes;
  for (const io::DirEntry& entry : entries) {
    if (skip_store && is_store_file(entry.name)) continue;
    const std::string source = io::join_path(from, entry.name);
    const std::string target = io::join_path(to, entry.name);
    if (entry.is_directory) {
      if (!copy_tree(source, target, false, error)) return false;
      continue;
    }
    io::Status status = io::read_file(source, bytes);
    if (status != io::Status::Ok) {
      error = io_message("cannot read", source, status);
      return false;
    }
    status = io::write_file(target, bytes);
    if (status != io::Status::Ok) {
      error = io_message("cannot write", target, status);
      return false;
    }
  }
  return true;
}

// Every file under `root`, as paths relative to it with forward slashes, in the order a
// name-sorted walk visits them — the same on every machine for the same tree.
bool list_files(const std::string& root, const std::string& relative, Vector<std::string>& out,
                std::string& error) {
  const std::string dir = relative.empty() ? root : io::join_path(root, relative);
  Vector<io::DirEntry> entries;
  const io::Status listed = io::list_directory(dir, entries);
  if (listed != io::Status::Ok) {
    error = io_message("cannot read", dir, listed);
    return false;
  }
  for (const io::DirEntry& entry : entries) {
    const std::string path = relative.empty() ? entry.name : relative + "/" + entry.name;
    if (entry.is_directory) {
      if (!list_files(root, path, out, error)) return false;
    } else {
      out.push_back(path);
    }
  }
  return true;
}

bool hash_file(const std::string& path, u64& bytes, u64& hash, std::string& error) {
  std::string content;
  const io::Status status = io::read_file(path, content);
  if (status != io::Status::Ok) {
    error = io_message("cannot read", path, status);
    return false;
  }
  bytes = content.size();
  hash = hash_bytes(content.data(), content.size());
  return true;
}

void add_version(Vector<SaveVersion>& out, std::string_view name, u32 version) {
  for (const SaveVersion& v : out) {
    if (v.name == name) return;
  }
  SaveVersion v;
  v.name = std::string(name);
  v.version = version;
  out.push_back(std::move(v));
}

template <class T>
void add_type(Vector<SaveVersion>& out) {
  add_version(out, schema::type_of<T>().qualified_name, schema::type_of<T>().version);
}

// Whether the store's log holds a client's edit (store.md, "Edits made to a live session"). They
// are the recorded door's entries, all under its one tile, so no other tile's events are read.
store::Status holds_agent_edit(store::Database& db, bool& out) {
  struct Look {
    u32 type = 0;
    bool found = false;
  };
  Look look;
  look.type = schema::stable_type_id(schema::type_of<doc::AgentEdit>().qualified_name);
  store::EventLog log(db);
  const store::Status status = log.replay(
      k_door_tile, 0,
      [](const store::EventRecord& row, void* user) {
        auto* l = static_cast<Look*>(user);
        l->found = l->found || row.type == l->type;
      },
      &look);
  out = look.found;
  return status;
}

// Every format the save's pieces are written in, sorted by name so the manifest's bytes are a
// function of what it holds. Fails only when the store's log cannot be read.
store::Status collect_versions(const SaveInputs& inputs, const SaveManifest& manifest,
                               Vector<SaveVersion>& out) {
  out.clear();
  add_type<SaveManifest>(out);
  add_type<SaveFile>(out);
  add_type<SaveVersion>(out);
  add_type<SaveRngStream>(out);
  if (manifest.ring.has_value()) {
    add_type<SaveRing>(out);
    add_type<SaveObserver>(out);
    add_type<SaveTile>(out);
    if (manifest.ring->player.has_value()) {
      add_type<SavePlayer>(out);
      // The version `InputLog::save` writes (1); a journal's 2 is never in a save (T216).
      add_version(out, k_input_log_format, input::k_saved_log_version);
    }
  }
  // The document's own files, and every record type it holds: a record type newer than a build's
  // is refused on load, an older one materializes with the defaults of the fields it gained.
  add_type<doc::DocumentManifest>(out);
  add_type<doc::LayerFile>(out);
  add_type<doc::Patch>(out);
  if (inputs.document != nullptr) {
    for (const Id128& id : inputs.document->objects()) {
      const std::string_view type = inputs.document->type_of(id);
      const schema::TypeInfo* info = schema::Registry::global().find(type);
      if (info != nullptr) add_version(out, info->qualified_name, info->version);
    }
  }
  // The store: its tables, and the two payloads a world writes into them. A client's edit is named
  // only where the log holds one: logging them is off by default (`host.log_agent_edits`, roadmap
  // D35), and a save of a world that logged none is the bytes it was before the type existed.
  if (inputs.store != nullptr) {
    add_version(out, k_store_tables, static_cast<u32>(store::EventLog::schema_version()));
    add_type<TileProjection>(out);
    add_type<WriteBack>(out);
    bool edits = false;
    const store::Status status = holds_agent_edit(*inputs.store, edits);
    if (status != store::Status::Ok) return status;
    if (edits) add_type<doc::AgentEdit>(out);
    // And the two a switched layer leaves (W412), by the same rule: only once a game switched one.
    u64 switches = 0;
    const store::Status counted =
        store::EventLog(*inputs.store).count_projections(k_layer_switch_tile, switches);
    if (counted != store::Status::Ok) return counted;
    if (switches != 0) {
      add_type<LayerSwitchState>(out);
      add_type<LayerSwitched>(out);
    }
  }
  std::sort(out.begin(), out.end(),
            [](const SaveVersion& a, const SaveVersion& b) { return a.name < b.name; });
  return store::Status::Ok;
}

// ---- @since, for a save written at an older version -------------------------------------------

struct StoredVersions {
  Vector<std::pair<std::string, u32>> entries;
  bool find(std::string_view name, u32& out) const {
    for (const auto& [n, v] : entries) {
      if (n == name) {
        out = v;
        return true;
      }
    }
    return false;
  }
};

bool check_since_ref(const schema::TypeRef& ref, const JsonValue& json,
                     const StoredVersions& stored, const std::string& path, std::string& error);

// The schema language's rule for an older object (schemas/README.md, "Evolution rules"): a field
// introduced after the version the object was written at cannot be in it — refused, naming the
// field — and one that is absent takes its default when the object is read. Nested structs are held
// to the version the save names for their own type; one it does not name is held to this build's.
bool check_since(const schema::TypeInfo& type, const JsonValue& json, const StoredVersions& stored,
                 const std::string& path, std::string& error) {
  if (!json.is_object()) return true;  // the reader says what is wrong with it
  u32 version = type.version;
  // The save may name the type, and the object its fields, by names they had before a rename
  // (`@alias`, schemas/README.md): the version is the one written under whichever name it used.
  if (!stored.find(type.qualified_name, version)) {
    for (const char* former : type.aliases) {
      if (stored.find(former, version)) break;
    }
  }
  for (const schema::FieldInfo& field : type.fields) {
    const char* name = field.name;
    const JsonValue* value = json.find(name);
    if (value == nullptr) {
      const auto index = static_cast<u32>(&field - type.fields.data());
      for (const schema::FieldAlias& a : type.field_aliases) {
        if (a.field != index) continue;
        value = json.find(a.former_name);
        if (value != nullptr) {
          name = a.former_name;
          break;
        }
      }
    }
    if (value == nullptr) continue;
    const std::string where = path.empty() ? std::string(name) : path + "." + name;
    if (field.since_version > version) {
      error = where + " was added to " + type.qualified_name + " in version " +
              std::to_string(field.since_version) + ", after the version " +
              std::to_string(version) + " the save says it was written at";
      return false;
    }
    if (!check_since_ref(field.type, *value, stored, where, error)) return false;
  }
  return true;
}

bool check_since_ref(const schema::TypeRef& ref, const JsonValue& json,
                     const StoredVersions& stored, const std::string& path, std::string& error) {
  switch (ref.kind) {
    case schema::Kind::Struct:
      return ref.type == nullptr || check_since(*ref.type, json, stored, path, error);
    case schema::Kind::Optional:
      return json.is_null() || ref.element == nullptr ||
             check_since_ref(*ref.element, json, stored, path, error);
    case schema::Kind::Array:
    case schema::Kind::FixedArray: {
      if (!json.is_array() || ref.element == nullptr) return true;
      for (usize i = 0; i < json.size(); ++i) {
        if (!check_since_ref(*ref.element, json[i], stored, path + "[" + std::to_string(i) + "]",
                             error)) {
          return false;
        }
      }
      return true;
    }
    default: return true;
  }
}

}  // namespace

bool save_path_admissible(std::string_view path) noexcept {
  if (path.empty()) return false;
  usize start = 0;
  for (usize i = 0; i <= path.size(); ++i) {
    if (i < path.size()) {
      const auto c = static_cast<unsigned char>(path[i]);
      if (c == '\\' || c == ':' || c < 0x20 || c == 0x7F) return false;
      if (c != '/') continue;
    }
    const std::string_view part = path.substr(start, i - start);
    if (part.empty() || part == "." || part == "..") return false;
    start = i + 1;
  }
  return true;
}

std::string restore_destination(std::string_view to, std::string_view relative) {
  if (!save_path_admissible(relative) || io::is_absolute_path(relative)) return {};
  const std::string base = io::normalize_path(to);
  std::string out = io::join_path(base, relative);
  // Strictly under `to`, by whole components.
  const bool slash = !base.empty() && base.back() == '/';
  if (out.size() <= base.size() || out.compare(0, base.size(), base) != 0 ||
      (!slash && out[base.size()] != '/'))
    return {};
  return out;
}

bool is_store_file(std::string_view name) noexcept {
  return name == k_save_store_file || (name.size() > 9 && name.compare(0, 9, "world.db-") == 0);
}

bool current_version(std::string_view name, u32& out) {
  if (name == k_store_tables) {
    out = static_cast<u32>(store::EventLog::schema_version());
    return true;
  }
  if (name == k_input_log_format) {
    out = input::k_saved_log_version;  // what a save holds, not the journal's version (T216)
    return true;
  }
  // A save written before a type was renamed names it by the name it had then (`@alias`).
  const schema::TypeInfo* type = schema::Registry::global().resolve(name);
  if (type == nullptr || type->kind != schema::Kind::Struct) return false;
  out = type->version;
  return true;
}

bool write_save(std::string_view dir, const SaveInputs& inputs, SaveManifest& manifest,
                std::string& error) {
  const std::string root = io::normalize_path(dir);
  const std::string document = io::normalize_path(inputs.document_dir);
  if (inputs.document_dir.empty()) {
    error = "the session has no document directory to save";
    return false;
  }
  if (within(root, document)) {
    error = "a save cannot go inside the document it saves ('" + root + "' is in '" + document +
            "'): the next save would copy the last one into itself";
    return false;
  }
  if (!fresh_directory(root, "save", error)) return false;

  // The document, as its store wrote it: the session saves every commit before it answers, so the
  // files are the document.
  if (!copy_tree(document, io::join_path(root, k_save_document_dir), true, error)) return false;
  manifest.document = k_save_document_dir;

  // The store: a consistent, canonical backup, never a copy of a file a connection has open.
  manifest.store.clear();
  if (inputs.store != nullptr) {
    const std::string target = io::join_path(root, k_save_store_file);
    const store::Status status = inputs.store->backup_to(target);
    if (status != store::Status::Ok) {
      error = "the store could not be backed up to '" + target +
              "': " + store::status_name(status) + " " + std::string(inputs.store->last_error());
      return false;
    }
    manifest.store = k_save_store_file;
  }

  // The player: the log up to the save's tick — the input that happened — and its map.
  if (manifest.ring.has_value() && manifest.ring->player.has_value()) {
    if (inputs.player == nullptr || !inputs.player->bound()) {
      error = "the manifest names a player the world does not have";
      return false;
    }
    input::InputLog log;
    inputs.player->recorded(manifest.tick, log);
    const std::string log_path = io::join_path(root, k_save_input_log);
    io::Status status = log.save(log_path);
    if (status != io::Status::Ok) {
      error = io_message("cannot write", log_path, status);
      return false;
    }
    const std::string map_path = io::join_path(root, k_save_input_map);
    std::string map_text = write_json(inputs.player->map().to_json());
    map_text.push_back('\n');
    status = io::write_file(map_path, map_text);
    if (status != io::Status::Ok) {
      error = io_message("cannot write", map_path, status);
      return false;
    }
    manifest.ring->player->log = k_save_input_log;
    manifest.ring->player->map = k_save_input_map;
  }

  manifest.format = k_save_format;
  manifest.version = SaveManifest::k_schema_version;
  const store::Status versions = collect_versions(inputs, manifest, manifest.versions);
  if (versions != store::Status::Ok) {
    error = std::string("the store's log could not be read for the types it holds: ") +
            store::status_name(versions) + " " + std::string(inputs.store->last_error());
    return false;
  }

  // Every file, then the manifest that names them, last.
  Vector<std::string> paths;
  if (!list_files(root, "", paths, error)) return false;
  manifest.files.clear();
  for (const std::string& path : paths) {
    if (path == k_save_manifest_file) continue;
    SaveFile file;
    file.path = path;
    u64 hash = 0;
    if (!hash_file(io::join_path(root, path), file.bytes, hash, error)) return false;
    file.hash = hash_hex(hash);
    manifest.files.push_back(std::move(file));
  }
  std::string text = write_json(schema::to_json(manifest));
  text.push_back('\n');
  const std::string manifest_path = io::join_path(root, k_save_manifest_file);
  const io::Status status = io::write_file_atomic(manifest_path, text);
  if (status != io::Status::Ok) {
    error = io_message("cannot write", manifest_path, status);
    return false;
  }
  ENGINE_LOG_INFO(log_world_save, "saved", log::field("path", root),
                  log::field("tick", manifest.tick), log::field("files", manifest.files.size()),
                  log::field("state_hash", manifest.state_hash));
  return true;
}

bool read_save(std::string_view dir, SaveManifest& out, SaveCheck& check, std::string& error) {
  const std::string root = io::normalize_path(dir);
  check = SaveCheck{};
  const std::string manifest_path = io::join_path(root, k_save_manifest_file);
  if (!io::exists(manifest_path)) {
    error = "'" + root + "' is not a save: it has no " + k_save_manifest_file +
            " (a save that did not finish has none either)";
    return false;
  }
  std::string text;
  const io::Status read = io::read_file(manifest_path, text);
  if (read != io::Status::Ok) {
    error = io_message("cannot read", manifest_path, read);
    return false;
  }
  JsonValue json;
  const JsonParseResult parsed = parse_json(text, json);
  if (!parsed.ok || !json.is_object()) {
    error = manifest_path + " is not a JSON object" +
            (parsed.ok ? std::string() : std::string(": ") + parsed.message);
    return false;
  }
  std::string_view format;
  const JsonValue* format_value = json.find("format");
  if (format_value == nullptr || !format_value->get_string(format) || format != k_save_format) {
    error =
        manifest_path + " is not a save's manifest: its format is not \"" + k_save_format + "\"";
    return false;
  }

  // The versions first, raw: they say how to read everything else, the manifest included.
  StoredVersions stored;
  if (const JsonValue* versions = json.find("versions"); versions != nullptr) {
    if (!versions->is_array()) {
      error = manifest_path + ": versions is not an array";
      return false;
    }
    for (usize i = 0; i < versions->size(); ++i) {
      const JsonValue& entry = (*versions)[i];
      std::string_view name;
      u64 version = 0;
      const JsonValue* n = entry.find("name");
      const JsonValue* v = entry.find("version");
      if (n == nullptr || !n->get_string(name) || v == nullptr || !v->get_u64(version) ||
          version > 0xFFFFFFFFull) {
        error = manifest_path + ": versions[" + std::to_string(i) + "] is not a name and a version";
        return false;
      }
      stored.entries.push_back({std::string(name), static_cast<u32>(version)});
    }
  }
  u64 manifest_version = 0;
  const JsonValue* version_value = json.find("version");
  if (version_value == nullptr || !version_value->get_u64(manifest_version) ||
      manifest_version == 0) {
    error = manifest_path + " has no version";
    return false;
  }
  bool named = false;
  for (const auto& entry : stored.entries) {
    if (entry.first == schema::type_of<SaveManifest>().qualified_name) named = true;
  }
  if (!named) {
    stored.entries.push_back(
        {schema::type_of<SaveManifest>().qualified_name, static_cast<u32>(manifest_version)});
  }
  for (const auto& [name, version] : stored.entries) {
    u32 current = 0;
    if (!current_version(name, current)) {
      error = "the save was written with " + name + ", which this build does not have";
      return false;
    }
    if (version > current) {
      error = "the save's " + name + " is version " + std::to_string(version) +
              ", newer than this build's " + std::to_string(current) +
              ": it was written by a newer engine";
      return false;
    }
    if (version < current) {
      check.migrations.push_back(name + " " + std::to_string(version) + " -> " +
                                 std::to_string(current));
    }
  }

  // The manifest under the version it was written at: nothing newer than it, defaults for what it
  // lacks, and nothing this build does not know.
  if (!check_since(schema::type_of<SaveManifest>(), json, stored, "", error)) {
    error = manifest_path + ": " + error;
    return false;
  }
  SaveManifest manifest;
  schema::ReadContext ctx;
  if (!schema::from_json(manifest, json, ctx) || !ctx.ok()) {
    error = manifest_path + ": " +
            (ctx.diagnostics.empty() ? std::string("not a SaveManifest")
                                     : ctx.diagnostics[0].path + ": " + ctx.diagnostics[0].message);
    return false;
  }

  // Every file the manifest names, as it names it, where it names it.
  const SaveRoot save(root);
  for (const SaveFile& file : manifest.files) {
    if (!save_path_admissible(file.path)) {
      error = outside_itself(file.path);
      return false;
    }
    if (!save.in_place(file.path)) {
      error = through_link(file.path);
      return false;
    }
    const std::string path = io::join_path(root, file.path);
    if (!io::exists(path)) {
      error = "the save's file " + file.path + " is missing";
      return false;
    }
    u64 bytes = 0;
    u64 hash = 0;
    if (!hash_file(path, bytes, hash, error)) return false;
    if (bytes != file.bytes) {
      error = "the save's file " + file.path + " is " + std::to_string(bytes) +
              " bytes where the manifest says " + std::to_string(file.bytes) +
              ": it changed after the save was written";
      return false;
    }
    if (hash_hex(hash) != file.hash) {
      error = "the save's file " + file.path + " hashes " + hash_hex(hash) +
              " where the manifest says " + file.hash + ": it changed after the save was written";
      return false;
    }
    check.bytes += bytes;
  }
  // And the pieces the rest of the manifest names are among them — the document a directory of
  // listed files inside the save, never a path a load would copy from somewhere else.
  auto listed = [&](std::string_view path) {
    for (const SaveFile& file : manifest.files) {
      if (file.path == path) return true;
    }
    return false;
  };
  bool document_listed = false;
  for (const SaveFile& file : manifest.files) {
    document_listed = document_listed ||
                      (file.path.size() > manifest.document.size() + 1 &&
                       file.path.compare(0, manifest.document.size(), manifest.document) == 0 &&
                       file.path[manifest.document.size()] == '/');
  }
  if (!save_path_admissible(manifest.document) || !document_listed) {
    error = "the save's document '" + manifest.document + "' is not a directory of its files";
    return false;
  }
  if (!manifest.store.empty() && !listed(manifest.store)) {
    error = "the save's store " + manifest.store + " is not among its files";
    return false;
  }
  if (manifest.ring.has_value() && manifest.ring->player.has_value()) {
    const SavePlayer& player = *manifest.ring->player;
    if (!listed(player.log) || !listed(player.map)) {
      error = "the save's player names a log or a map that is not among its files";
      return false;
    }
  }
  out = std::move(manifest);
  return true;
}

bool restore_save_files(std::string_view dir, const SaveManifest& manifest, std::string_view target,
                        std::string& error) {
  const std::string root = io::normalize_path(dir);
  const std::string to = io::normalize_path(target);
  // **Exactly the files the manifest lists** (T191): a save is the set its manifest names and
  // hashes, so a file under `document/` it does not list is left behind, not copied and not
  // refused. Refusing would be as safe, but a copy tool or the platform may leave a file of its own
  // in a save someone moved (`Thumbs.db`, `.DS_Store`, a sync client's marker), and that save is
  // still whole; copying it, as the tree copy did, brought an unhashed file — or, through a link,
  // any file the host can read — into the restored world. Each listed file is read where the
  // manifest names it, through no link (`SaveRoot`), and checked against its size and hash again,
  // so what is written is what `read_save` checked. Every save this engine wrote lists every file
  // of its document (`write_save`), so the migration corpus's saves restore whole.
  const std::string document =
      manifest.document.empty() ? std::string(k_save_document_dir) : manifest.document;
  const std::string prefix = document + "/";
  const SaveRoot save(root);
  io::Status status = io::make_directories(to);
  if (status != io::Status::Ok) {
    error = io_message("cannot create", to, status);
    return false;
  }
  std::string bytes;
  for (const SaveFile& file : manifest.files) {
    if (file.path.size() <= prefix.size() || file.path.compare(0, prefix.size(), prefix) != 0) {
      continue;
    }
    const std::string relative = file.path.substr(prefix.size());
    // The store's own files at the document's top are backed up, never copied (as `write_save`).
    if (relative.find('/') == std::string::npos && is_store_file(relative)) continue;
    // The destination is checked for itself (the stack's mend of T191): `document//<an absolute
    // path>` once passed the text checks and the walk, and `join_path` returned the absolute half.
    const std::string out = restore_destination(to, relative);
    if (!save_path_admissible(file.path) || out.empty()) {
      error = outside_itself(file.path);
      return false;
    }
    if (!save.in_place(file.path)) {
      error = through_link(file.path);
      return false;
    }
    const std::string source = io::join_path(root, file.path);
    status = io::read_file(source, bytes);
    if (status != io::Status::Ok) {
      error = io_message("cannot read", source, status);
      return false;
    }
    if (bytes.size() != file.bytes ||
        hash_hex(hash_bytes(bytes.data(), bytes.size())) != file.hash) {
      error = "the save's file " + file.path + " changed after the save was checked";
      return false;
    }
    const std::string_view parent = io::parent_path(out);
    if (!parent.empty()) {
      status = io::make_directories(parent);
      if (status != io::Status::Ok) {
        error = io_message("cannot create", std::string(parent), status);
        return false;
      }
    }
    status = io::write_file(out, bytes);
    if (status != io::Status::Ok) {
      error = io_message("cannot write", out, status);
      return false;
    }
  }
  if (manifest.store.empty()) return true;
  // The store is a listed file (`read_save`), so it is held to the rule and checked against its
  // size and hash again like every other file copied here.
  const SaveFile* store_file = nullptr;
  for (const SaveFile& file : manifest.files) {
    if (file.path == manifest.store) store_file = &file;
  }
  if (store_file == nullptr || !save_path_admissible(manifest.store)) {
    error = outside_itself(manifest.store);
    return false;
  }
  if (!save.in_place(manifest.store)) {
    error = through_link(manifest.store);
    return false;
  }
  const std::string from = io::join_path(root, manifest.store);
  status = io::read_file(from, bytes);
  if (status != io::Status::Ok) {
    error = io_message("cannot read", from, status);
    return false;
  }
  if (bytes.size() != store_file->bytes ||
      hash_hex(hash_bytes(bytes.data(), bytes.size())) != store_file->hash) {
    error = "the save's file " + manifest.store + " changed after the save was checked";
    return false;
  }
  const std::string store_path = io::join_path(to, k_save_store_file);
  status = io::write_file(store_path, bytes);
  if (status != io::Status::Ok) {
    error = io_message("cannot write", store_path, status);
    return false;
  }
  return true;
}

bool read_save_player(std::string_view dir, const SavePlayer& player, input::ActionMap& map,
                      input::InputLog& log, std::string& error) {
  const std::string root = io::normalize_path(dir);
  const std::string map_path = io::join_path(root, player.map);
  std::string text;
  io::Status status = io::read_file(map_path, text);
  if (status != io::Status::Ok) {
    error = io_message("cannot read", map_path, status);
    return false;
  }
  JsonValue json;
  std::string why;
  if (!parse_json(text, json).ok || !map.from_json(json, &why)) {
    error = map_path + " is not an action map" + (why.empty() ? "" : ": " + why);
    return false;
  }
  const std::string log_path = io::join_path(root, player.log);
  status = log.load(log_path, &why);
  if (status != io::Status::Ok) {
    error =
        io_message("cannot read the input log", log_path, status) + (why.empty() ? "" : ": " + why);
    return false;
  }
  return true;
}

}  // namespace engine::world
