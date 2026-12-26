// A scene's facts, a derived node (scene_facts.h; roadmap R378; renderer.md, "The scene's facts at
// the content build"; docs/experiments/pipelines-before-the-first-frame.md, section 2).
#include "renderer_log.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/platform/process.h>
#include <core/profiling/startup_trace.h>  // a stage for the input's walk: timing, never logic
#include <domain/geometry/cluster_file.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

namespace {

constexpr std::string_view k_format = "engine.scene_facts/1";
// In the order of the bits, which is the order of the names.
constexpr const char* k_fact_names[k_scene_fact_count] = {"foliage",    "masked",   "morphed",
                                                          "projection", "reflect",  "specular",
                                                          "stochastic", "transmit", "water"};

std::atomic<u64> g_facts_reads{0};
std::atomic<u64> g_facts_writes{0};

std::string hex16(u64 v) {
  char text[17];
  for (i32 i = 15; i >= 0; --i, v >>= 4)
    text[i] = "0123456789abcdef"[v & 15u];
  text[16] = '\0';
  return text;
}

JsonValue fact_list(u32 bits) {
  JsonValue out = JsonValue::array();
  for (u32 i = 0; i < k_scene_fact_count; ++i) {
    if ((bits & (1u << i)) != 0) out.push_back(JsonValue(k_fact_names[i]));
  }
  return out;
}

// A list of names as bits: absent is none, a name this build does not know is ignored (the format
// is append-only), and anything but a list of strings is no record.
bool read_fact_list(const JsonValue* value, u32& out) {
  out = 0;
  if (value == nullptr) return true;
  if (!value->is_array()) return false;
  for (const JsonValue& name : value->as_array()) {
    if (!name.is_string()) return false;
    for (u32 i = 0; i < k_scene_fact_count; ++i) {
      if (name.as_string() == k_fact_names[i]) out |= 1u << i;
    }
  }
  return true;
}

// An optional unsigned field: absent leaves `out` alone; present, it must fit.
bool read_count(const JsonValue* value, u64 limit, u64& out) {
  if (value == nullptr) return true;
  u64 v = 0;
  if (!value->get_u64(v) || v > limit) return false;
  out = v;
  return true;
}

bool read_coordinate(const JsonValue* value, i32& out) {
  i64 v = 0;
  if (value == nullptr || !value->get_i64(v) || v < -2147483648LL || v > 2147483647LL) return false;
  out = static_cast<i32>(v);
  return true;
}

// floor(a / b) for b > 0, in integers.
i64 floor_div(i64 a, i64 b) noexcept {
  const i64 q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}

u64 region_key(i32 x, i32 z) noexcept {
  return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u64>(static_cast<u32>(z));
}
i32 region_x(u64 key) noexcept { return static_cast<i32>(static_cast<u32>(key >> 32)); }
i32 region_z(u64 key) noexcept { return static_cast<i32>(static_cast<u32>(key & 0xffffffffu)); }

// The root R263's records are under, by `early_pipelines.cpp`'s `record_root` rule: `records.ddc`,
// or the one above the executable; empty when the load reads no cache.
std::string reflect_root(const ReflectRecords& records) {
  if (!records.cache) return {};
  return records.ddc.empty() ? geometry::find_ddc_root(platform::executable_directory())
                             : records.ddc;
}

// The record at `path`, parsed, without counting it as a read (the writers' look at what is there).
bool load_record(const std::string& path, SceneFactsRecord& out) {
  std::string text;
  if (io::read_file(path, text) != io::Status::Ok) return false;
  std::string error;
  return parse_scene_facts(text, out, error);
}

// `bytes` at `path` whole or not at all, its directory made first; true without a write when the
// same bytes are there (two writers of one key write the same bytes).
bool write_bytes(const std::string& path, const std::string& bytes) {
  std::string held;
  if (io::read_file(path, held) == io::Status::Ok && held == bytes) return true;
  const usize slash = path.find_last_of("/\\");
  if (slash != std::string::npos) {
    const io::Status made = io::make_directories(std::string_view(path).substr(0, slash));
    if (made != io::Status::Ok) return false;
  }
  g_facts_writes.fetch_add(1, std::memory_order_relaxed);
  return io::write_file_atomic(path, bytes) == io::Status::Ok;
}

}  // namespace

const char* scene_fact_name(u32 bit_index) noexcept {
  return bit_index < k_scene_fact_count ? k_fact_names[bit_index] : nullptr;
}

u32 scene_fact_bits(const MeshDeclarations& d) noexcept {
  return (d.foliage ? k_scene_fact_foliage : 0u) | (d.masked ? k_scene_fact_masked : 0u) |
         (d.morphed ? k_scene_fact_morphed : 0u) | (d.projection ? k_scene_fact_projection : 0u) |
         (d.reflect ? k_scene_fact_reflect : 0u) | (d.specular ? k_scene_fact_specular : 0u) |
         (d.stochastic ? k_scene_fact_stochastic : 0u) | (d.transmit ? k_scene_fact_transmit : 0u);
}

void apply_scene_fact_bits(u32 bits, bool through, MeshDeclarations& d) noexcept {
  d.foliage = d.foliage || (bits & k_scene_fact_foliage) != 0;
  d.masked = d.masked || (bits & k_scene_fact_masked) != 0;     // R383
  d.morphed = d.morphed || (bits & k_scene_fact_morphed) != 0;  // R383
  d.projection = d.projection || (bits & k_scene_fact_projection) != 0;
  d.reflect = d.reflect || (bits & k_scene_fact_reflect) != 0;
  d.specular = d.specular || (bits & k_scene_fact_specular) != 0;
  d.stochastic = d.stochastic || (bits & k_scene_fact_stochastic) != 0;
  d.transmit = d.transmit || (through && (bits & k_scene_fact_transmit) != 0);
}

std::string scene_facts_json(const SceneFactsRecord& record) {
  // An object's keys are a sorted map (`JsonValue::Object`), so the order they are set in is not
  // the order they are written in: the bytes are a function of the record alone.
  JsonValue root = JsonValue::object();
  root.set("blades", JsonValue(record.blades));
  root.set("facts", fact_list(record.facts));
  root.set("format", JsonValue(k_format));
  root.set("meshes", JsonValue(record.meshes));
  root.set("region_tiles", JsonValue(record.region_tiles));
  JsonValue regions = JsonValue::array();
  for (const SceneFactsRegion& region : record.regions) {
    JsonValue one = JsonValue::object();
    one.set("facts", fact_list(region.facts));
    one.set("x", JsonValue(region.x));
    one.set("z", JsonValue(region.z));
    regions.push_back(std::move(one));
  }
  root.set("regions", std::move(regions));
  root.set("resident", fact_list(record.resident));
  root.set("tile_mm", JsonValue(record.tile_mm));
  root.set("undeclared", fact_list(record.undeclared));
  JsonWriteOptions compact;
  compact.pretty = false;
  return write_json(root, compact) + "\n";
}

bool parse_scene_facts(std::string_view text, SceneFactsRecord& out, std::string& error) {
  out = SceneFactsRecord{};
  JsonValue root;
  if (!parse_json(text, root).ok || !root.is_object()) {
    error = "not a JSON object";
    return false;
  }
  const JsonValue* format = root.find("format");
  if (format == nullptr || !format->is_string() || format->as_string() != k_format) {
    error = "not an engine.scene_facts/1 record";
    return false;
  }
  const JsonValue* blades = root.find("blades");
  if (blades != nullptr && !blades->get_bool(out.blades)) {
    error = "\"blades\" is not a boolean";
    return false;
  }
  u64 meshes = 0;
  if (root.find("meshes") == nullptr || !read_count(root.find("meshes"), 0xffffffffu, meshes)) {
    error = "no mesh count";
    return false;
  }
  out.meshes = static_cast<u32>(meshes);
  if (!read_fact_list(root.find("facts"), out.facts) ||
      !read_fact_list(root.find("resident"), out.resident) ||
      !read_fact_list(root.find("undeclared"), out.undeclared)) {
    error = "a fact list is not a list of names";
    return false;
  }
  u64 region_tiles = 0;
  if (!read_count(root.find("region_tiles"), 0xffffffffu, region_tiles) ||
      !read_count(root.find("tile_mm"), ~u64{0}, out.tile_mm)) {
    error = "\"region_tiles\" or \"tile_mm\" is not a count";
    return false;
  }
  out.region_tiles = static_cast<u32>(region_tiles);
  const JsonValue* regions = root.find("regions");
  if (regions == nullptr) return true;
  if (!regions->is_array()) {
    error = "\"regions\" is not a list";
    return false;
  }
  for (const JsonValue& region : regions->as_array()) {
    SceneFactsRegion r;
    if (!region.is_object() || !read_coordinate(region.find("x"), r.x) ||
        !read_coordinate(region.find("z"), r.z) || !read_fact_list(region.find("facts"), r.facts)) {
      error = "a region is not {\"facts\": [...], \"x\": <i32>, \"z\": <i32>}";
      return false;
    }
    out.regions.push_back(r);
  }
  return true;
}

std::string scene_facts_path(std::string_view ddc, u64 key) {
  return io::join_path(io::join_path(ddc, "scene-facts"), hex16(key) + ".json");
}

SceneFactsInput scene_facts_input(const SceneDesc& desc, bool with_regions) {
  ENGINE_STARTUP_STAGE("scene facts input");
  SceneFactsInput in;
  in.scene = desc.file_hash;
  in.meshes = desc.meshes;
  for (const MeshRecipe& recipe : desc.recipes) {
    in.recipes.push_back(hash_combine(hash_bytes(recipe.path.data(), recipe.path.size()),
                                      hash_bytes(recipe.bytes.data(), recipe.bytes.size())));
  }
  in.files = mesh_files_to_read(desc);
  // `mesh_files_to_read` lists `desc.meshes` in order, so each file is the next mesh of its path.
  u32 m = 0;
  for (const MeshFileToRead& file : in.files) {
    while (m < desc.meshes.size() && desc.meshes[m] != file.path)
      ++m;
    in.file_mesh.push_back(m);
    if (m < desc.meshes.size()) ++m;
  }
  const u32 meshes = desc.meshes.size();
  in.water.resize(meshes, u8{0});
  for (u32 k = 0; k < meshes && k < desc.mesh_info.size(); ++k) {
    if (desc.mesh_info[k].water.has_value()) in.water[k] = 1;
  }
  in.streams = desc.world.enabled && desc.authored.enabled && desc.authored_count > 0 &&
               desc.world.tile_size > 0.0f;
  in.tile_mm = in.streams
                   ? static_cast<u64>(std::llround(static_cast<f64>(desc.world.tile_size) * 1000.0))
                   : 0u;
  in.regions = with_regions;
  if (!with_regions) return in;
  // Every mesh is the start's (`resident`) unless the streamed run alone places it: a prop, a leaf,
  // the terrain and a kept landmark's mesh are drawn whatever tiles are held.
  Vector<u8> in_run;
  Vector<u8> outside;
  in_run.resize(meshes, u8{0});
  outside.resize(meshes, u8{0});
  const u32 first = desc.authored_first;
  const u32 end = in.streams ? first + desc.authored_count : first;
  const f64 tile = static_cast<f64>(desc.world.tile_size);
  const i64 side = static_cast<i64>(k_scene_facts_region_tiles);
  for (u32 i = 0; i < desc.instances.size(); ++i) {
    const SceneInstance& instance = desc.instances[i];
    if (instance.mesh >= meshes) continue;
    if (i < first || i >= end) {
      outside[instance.mesh] = 1;
      continue;
    }
    // The authored set's translation (scene.cpp, the "authored set" stage) and its tile
    // (`authored::anchor_tile`): an origin no i32 tile reaches is the load's to refuse.
    const f64 x = instance.origin.x + static_cast<f64>(instance.transform.position.x);
    const f64 z = instance.origin.z + static_cast<f64>(instance.transform.position.z);
    const f64 tx = std::floor(x / tile);
    const f64 tz = std::floor(z / tile);
    constexpr f64 k_limit = 2147483647.0;
    if (!(tx >= -k_limit && tx <= k_limit && tz >= -k_limit && tz <= k_limit)) {
      outside[instance.mesh] = 1;
      continue;
    }
    const i32 rx = static_cast<i32>(floor_div(static_cast<i64>(tx), side));
    const i32 rz = static_cast<i32>(floor_div(static_cast<i64>(tz), side));
    in_run[instance.mesh] = 1;
    in.placed.push_back({region_key(rx, rz), instance.mesh});
  }
  // With no instance named, no tile's run places a mesh, so every mesh is the start's: the one mesh
  // the load places itself, or a streamed world's (`SceneDesc::instances`).
  if (desc.instances.empty()) {
    for (u32 k = 0; k < meshes; ++k)
      outside[k] = 1;
  }
  std::sort(in.placed.begin(), in.placed.end());
  in.placed.erase(std::unique(in.placed.begin(), in.placed.end()), in.placed.end());
  in.resident.resize(meshes, u8{1});
  for (u32 k = 0; k < meshes; ++k) {
    if (in_run[k] != 0 && outside[k] == 0) in.resident[k] = 0;
  }
  return in;
}

bool scene_facts_key(const SceneFactsInput& in, bool blades, u64& out) {
  Vector<u8> is_file;
  is_file.resize(in.meshes.size(), u8{0});
  for (const u32 m : in.file_mesh) {
    if (m < is_file.size()) is_file[m] = 1;
  }
  u64 h = hash_combine(u64{k_scene_facts_version}, in.scene);
  h = hash_combine(h, blades ? 1u : 0u);
  h = hash_combine(h, in.streams ? 1u : 0u);
  h = hash_combine(h, in.tile_mm);
  h = hash_combine(h, in.meshes.size());
  for (u32 m = 0; m < in.meshes.size(); ++m) {
    const std::string& path = in.meshes[m];
    u64 identity = 0;
    if (is_file[m] != 0) {
      // A file the worker reads: its bytes' identity, or no key (and no record) at all.
      if (!mesh_file_identity(path, identity)) return false;
    } else {
      // The procedural path, or a recipe's (its bytes are below): the path itself.
      identity = hash_bytes(path.data(), path.size());
    }
    h = hash_combine(h, identity);
  }
  h = hash_combine(h, in.recipes.size());
  for (const u64 recipe : in.recipes)
    h = hash_combine(h, recipe);
  // The scene's word over each file (its `Mesh.sampling` and `Mesh.projection`, and whether it is
  // a water body's), which an overlay may change without changing the file's bytes: what the
  // worker passes `read_mesh_declarations` is in the key, so a record is never another word's.
  for (const MeshFileToRead& file : in.files) {
    h = hash_combine(h, file.water ? 1u : 0u);
    h = hash_combine(h, file.sampling.size());
    for (const SceneMeshInfo::MaterialSampling& s : file.sampling) {
      h = hash_combine(h, static_cast<u64>(static_cast<u32>(s.material)));
      h = hash_combine(h, s.stochastic ? 1u : 0u);
    }
    h = hash_combine(h, file.projection.size());
    for (const SceneMeshInfo::MaterialProjection& p : file.projection) {
      h = hash_combine(h, static_cast<u64>(static_cast<u32>(p.material)));
      h = hash_combine(h, p.bits);
    }
  }
  out = h;
  return true;
}

SceneFactsRecord build_scene_facts(const SceneFactsInput& in, bool blades, u32* opened) {
  SceneFactsRecord record;
  record.blades = blades;
  record.meshes = in.meshes.size();
  Vector<u32> bits;
  bits.resize(in.meshes.size(), 0u);
  u32 count = 0;
  for (u32 f = 0; f < in.files.size(); ++f) {
    const MeshFileToRead& file = in.files[f];
    MeshDeclarations d;
    if (read_mesh_declarations(file.path, d, file.sampling, file.projection, blades)) ++count;
    // A water body's file is the water class at the load: nothing it says may reflect
    // (`read_declarations`' rule). What an R263 record says is never part of the facts: a record
    // is written after this one is, and removed when proven wrong, so it is read on every load
    // (`read_declarations_with_facts`).
    if (file.water) d.reflect = false;
    const u32 m = f < in.file_mesh.size() ? in.file_mesh[f] : ~0u;
    if (m < bits.size()) bits[m] |= scene_fact_bits(d);
    record.facts |= scene_fact_bits(d);
  }
  for (u32 m = 0; m < bits.size() && m < in.water.size(); ++m) {
    if (in.water[m] != 0) bits[m] |= k_scene_fact_water;
  }
  for (u32 m = 0; m < bits.size(); ++m) {
    record.facts |= bits[m];
    const bool resident = !in.regions || m >= in.resident.size() || in.resident[m] != 0;
    if (resident) record.resident |= bits[m];
  }
  if (in.streams && in.regions) {
    record.region_tiles = k_scene_facts_region_tiles;
    record.tile_mm = in.tile_mm;
    // `placed` is sorted by region, so a region's meshes are one run.
    for (u32 i = 0; i < in.placed.size();) {
      const u64 region = in.placed[i].first;
      u32 facts = 0;
      for (; i < in.placed.size() && in.placed[i].first == region; ++i) {
        const u32 mesh = in.placed[i].second;
        facts |= mesh < bits.size() ? bits[mesh] : 0u;
      }
      if (facts != 0)
        record.regions.push_back(SceneFactsRegion{region_x(region), region_z(region), facts});
    }
    std::sort(record.regions.begin(), record.regions.end(),
              [](const SceneFactsRegion& a, const SceneFactsRegion& b) {
                return a.x != b.x ? a.x < b.x : a.z < b.z;
              });
  }
  if (opened != nullptr) *opened = count;
  return record;
}

bool read_scene_facts(const std::string& path, u32 meshes, SceneFactsRecord& out) {
  std::string text;
  if (io::read_file(path, text) != io::Status::Ok) return false;
  g_facts_reads.fetch_add(1, std::memory_order_relaxed);
  std::string error;
  if (!parse_scene_facts(text, out, error)) {
    ENGINE_LOG_INFO(log_renderer, "a scene facts record was not taken",
                    log::field("record", std::string_view(path)),
                    log::field("reason", std::string_view(error)));
    return false;
  }
  return out.meshes == meshes;
}

bool write_scene_facts(const std::string& path, const SceneFactsRecord& record) {
  SceneFactsRecord kept = record;
  SceneFactsRecord held;
  if (load_record(path, held) && held.meshes == record.meshes) kept.undeclared |= held.undeclared;
  return write_bytes(path, scene_facts_json(kept));
}

bool record_undeclared_facts(const std::string& path, u32 bits) {
  SceneFactsRecord record;
  if (path.empty() || !load_record(path, record)) return false;
  if ((record.undeclared | bits) == record.undeclared) return true;
  record.undeclared |= bits;
  return write_bytes(path, scene_facts_json(record));
}

u64 scene_facts_reads() noexcept { return g_facts_reads.load(std::memory_order_relaxed); }

u64 scene_facts_writes() noexcept { return g_facts_writes.load(std::memory_order_relaxed); }

SceneFactsLookup scene_facts_lookup(const SceneDesc& desc, bool room) {
  SceneFactsLookup out;
  out.room = room;
  if (!desc.cache) return out;
  out.root =
      desc.ddc.empty() ? geometry::find_ddc_root(platform::executable_directory()) : desc.ddc;
  if (out.root.empty()) return out;
  out.input = scene_facts_input(desc, true);
  return out;
}

const char* scene_facts_state_name(SceneFactsState state) noexcept {
  switch (state) {
    case SceneFactsState::off: return "off";
    case SceneFactsState::read: return "read";
    case SceneFactsState::written: return "written";
    case SceneFactsState::unwritten: return "unwritten";
  }
  return "off";
}

SceneFactsReads read_declarations_with_facts(const Vector<MeshFileToRead>& files,
                                             const ReflectRecords& records,
                                             MeshDeclarations declared, bool through, bool blades,
                                             const SceneFactsLookup& lookup) {
  SceneFactsReads out;
  u64 key = 0;
  if (lookup.root.empty() || !scene_facts_key(lookup.input, blades, key)) {
    out.reads = read_declarations(files, records, declared, through, blades);
    return out;
  }
  out.path = scene_facts_path(lookup.root, key);
  SceneFactsRecord record;
  u32 opened = 0;
  if (read_scene_facts(out.path, lookup.input.meshes.size(), record) && record.blades == blades) {
    out.state = SceneFactsState::read;
    out.undeclared = record.undeclared;  // R411: what `read_undeclared_facts` would have read
  } else {
    record = build_scene_facts(lookup.input, blades, &opened);
    const bool wrote = write_scene_facts(out.path, record);
    out.state = wrote ? SceneFactsState::written : SceneFactsState::unwritten;
    if (!wrote)
      ENGINE_LOG_INFO(log_renderer, "a scene facts record was not written",
                      log::field("record", std::string_view(out.path)));
  }
  apply_scene_fact_bits(record.facts | (lookup.room ? record.undeclared : 0u), through, declared);
  // A handed recipe's reflect record still: a recipe's bytes are no file the record read.
  out.reads = read_declarations(Vector<MeshFileToRead>{}, records, declared, through, blades);
  out.reads.opened = opened;
  // **R263's records, read on every load and never taken into the facts**: the load writes one for
  // a mesh whose map made a material reflect only after this record was written, and `take` removes
  // one proven wrong, so a facts record holding it would mispredict every later load (R378's read,
  // 2026-12-14). As `read_declarations` reads them: one listing, and a record read only for a file
  // it names, by the file's identity now (a header, or the file whole); a water body's never.
  if (!out.reads.declared.reflect) {
    const Vector<u64> names = reflect_record_names(records);
    for (const MeshFileToRead& file : files) {
      if (file.water || !reflect_record_confirms(records, names, file.path)) continue;
      out.reads.declared.reflect = true;
      out.reads.reflect_from = file.path;
      out.reads.reflect_record = reflect_record_path(reflect_root(records), file.path);
      break;
    }
  }
  return out;
}

bool read_undeclared_facts(const SceneDesc& desc, const std::string& ddc, SceneData& data) {
  if (ddc.empty()) return false;
  const bool blades = sward_transmission_tunable();
  const SceneFactsInput input = scene_facts_input(desc, false);
  u64 key = 0;
  if (!scene_facts_key(input, blades, key)) return false;
  // **Only the early compile's worker writes a record**: this runs on the load's thread while the
  // worker may be building the same one, so it reads and never builds. With no record yet the path
  // is still kept, so a tile's undeclared facts go into the record the worker writes during this
  // load (`GpuScene::destroy`, long after); with no worker (a host that started no early compile,
  // or a root it did not find) nothing writes one until `engine-content facts` does, and they are
  // not recorded (`record_undeclared_facts` false, said in the log).
  const std::string path = scene_facts_path(ddc, key);
  SceneFactsRecord record;
  data.facts_record = path;
  data.undeclared_facts =
      read_scene_facts(path, input.meshes.size(), record) && record.blades == blades
          ? record.undeclared
          : 0u;
  return true;
}

}  // namespace engine::renderer
