// The resolve's pipeline started when the scene file has been read (early_pipelines.h; R205's
// second leg; renderer.md, "The resolve compiles from the scene file").
#include "renderer_log.h"
#include "resolve_classes.h"

#include <core/containers/hash_map.h>
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/platform/process.h>
#include <core/profiling/startup_trace.h>  // a stage for the mesh-file reads: timing, never logic
#include <core/time/time.h>
#include <domain/assets/gltf.h>
#include <domain/assets/mesh_generator.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/flora_species.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/display.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/materials/materials.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/water_caps.h>
#include <systems/renderer/water_reach.h>
#include <systems/renderer/water_reflect.h>
#include <systems/renderer/wet_surfaces.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <shaders/visibility_resolve.spv.h>
#include <shaders/visibility_resolve_rt.spv.h>
#include <shaders/visibility_resolve_rt_stochastic.spv.h>
#include <shaders/visibility_resolve_rt_terrain.spv.h>
#include <shaders/visibility_resolve_rt_terrain_stochastic.spv.h>
#include <shaders/visibility_resolve_rt_water.spv.h>
#include <shaders/visibility_resolve_rt_water_stochastic.spv.h>
#include <shaders/visibility_resolve_rt_water_terrain.spv.h>
#include <shaders/visibility_resolve_rt_water_terrain_stochastic.spv.h>
#include <shaders/visibility_resolve_stochastic.spv.h>
#include <shaders/visibility_resolve_terrain.spv.h>
#include <shaders/visibility_resolve_terrain_stochastic.spv.h>
#include <shaders/visibility_resolve_water.spv.h>
#include <shaders/visibility_resolve_water_march.spv.h>
#include <shaders/visibility_resolve_water_stochastic.spv.h>
#include <shaders/visibility_resolve_water_stochastic_march.spv.h>
#include <shaders/visibility_resolve_water_terrain.spv.h>
#include <shaders/visibility_resolve_water_terrain_march.spv.h>
#include <shaders/visibility_resolve_water_terrain_stochastic.spv.h>
#include <shaders/visibility_resolve_water_terrain_stochastic_march.spv.h>
#include <string_view>
#include <utility>

namespace engine::renderer {

// The sixteen resolve modules and R462's four, embedded: the renderer's library and the early
// compile's are given the same bytes, so the two keys agree on a module's hash.
void add_resolve_modules(gfx::ShaderLibrary& library) {
#define ENGINE_RESOLVE_MODULE(name) \
  library.add_embedded(#name, shaders::k_##name##_spirv, shaders::k_##name##_spirv_size)
  ENGINE_RESOLVE_MODULE(visibility_resolve);
  // The same resolve with the shadow rays in; only a device with acceleration structures may draw
  // with it, because its `g_scenes[]` is binding 3 of the bindless set.
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt);
  // The same two with the water branch (water.md, "Shading"), drawn with only by a scene that has
  // a water material (`resolve_module`): a branch compiled into every resolve took 0.48 ms with no
  // water on screen (2026-10-18), though on the forest's standing frame (2026-11-24, a quarter of
  // it sea) the classes that cannot be water were cheaper through the water module
  // (docs/experiments/resolve-cold-compile.md, "What the water costs the forest's frame").
  ENGINE_RESOLVE_MODULE(visibility_resolve_water);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_water);
  ENGINE_RESOLVE_MODULE(visibility_resolve_terrain);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_terrain);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_terrain);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_water_terrain);
  // The eight with stochastic mesh materials (R131), drawn only by a scene that has one.
  ENGINE_RESOLVE_MODULE(visibility_resolve_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_water_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_terrain_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_terrain_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_terrain_stochastic);
  ENGINE_RESOLVE_MODULE(visibility_resolve_rt_water_terrain_stochastic);
  // R462: the four untraced water modules with the reflection marched through the frame's depth,
  // asked for only under `renderer.water.march_steps` (`water_march_module`).
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_march);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_terrain_march);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_stochastic_march);
  ENGINE_RESOLVE_MODULE(visibility_resolve_water_terrain_stochastic_march);
#undef ENGINE_RESOLVE_MODULE
}

std::string resolve_manifest_path(const std::string& named) {
  if (!named.empty()) return named;
  const std::string candidate = platform::executable_directory() + "/../shaders/manifest.json";
  return io::exists(candidate) ? candidate : std::string();
}

namespace {

bool foliage_optics(const materials::MaterialSet& set) noexcept {
  return set.transmission > 0.0f || set.normal_spread > 0.0f;
}

// What a recipe's parsed JSON asks for: a `material` block whose `sampling` field is the
// `Stochastic` enumerator (a rock recipe's `RockMaterial::sampling`, R131), and every string that
// names one of the pack's roles, whose set then reaches the generated mesh.
void read_recipe(const JsonValue& value, const materials::Pack* pack, ResolveVariant& v) {
  if (value.is_object()) {
    for (auto&& [key, child] : value.as_object()) {
      if (key == "material" && child.is_object()) {
        const JsonValue* sampling = child.find("sampling");
        if (sampling != nullptr && sampling->is_string() && sampling->as_string() == "Stochastic")
          v.stochastic = true;
      }
      read_recipe(child, pack, v);
    }
  } else if (value.is_array()) {
    for (const JsonValue& element : value.as_array())
      read_recipe(element, pack, v);
  } else if (value.is_string() && pack != nullptr) {
    if (const materials::MaterialSet* set = materials::find_role(pack, value.as_string());
        set != nullptr) {
      if (set->stochastic) v.stochastic = true;
      if (foliage_optics(*set)) v.foliage = true;
    }
  }
}

std::atomic<u64> g_mesh_declaration_byte_reads{0};  // R240: every read of a file's bytes

// The whole range or nothing.
bool read_range(const std::string& path, u64 offset, void* dst, u64 bytes) {
  g_mesh_declaration_byte_reads.fetch_add(1, std::memory_order_relaxed);
  u64 read = 0;
  return io::read_file_range(path, offset, dst, bytes, read) == io::Status::Ok && read == bytes;
}

// R234: whether a reflectance packs to other than the stand-in's, by the record's own packer.
bool packs_specular(f32 ior, f32 specular, Vec3 colour) {
  gfx::ResolveMaterial m;
  gfx::set_dielectric_specular(m, ior, specular, colour);
  return m.specular.x != 0.0f || m.specular.y != 0.0f || m.specular.z != 0.0f ||
         m.specular.w != 0.0f;
}

f32 json_number(const JsonValue* value, f32 fallback) {
  f64 v = 0.0;
  return value != nullptr && value->get_f64(v) ? static_cast<f32>(v) : fallback;
}

// R240: the GPU scene's foliage rule over one material (gpu_scene_textures.cpp, R164): two-sided,
// and a transmittance or a spread that codes to other than zero in the flags word's top byte.
bool declares_foliage(bool double_sided, f32 transmit, f32 spread) noexcept {
  return double_sided && (gfx::foliage_code(transmit) | gfx::foliage_code(spread)) != 0u;
}

// R263: whether a material with no roughness map may reflect, by the load's own rule
// (`fill_material`, gpu_scene_textures.cpp): its foliage byte first, whose class it tests, then
// `gfx::set_may_reflect` with the least a material with no map passes, 1.
bool factor_reflects(f32 roughness, bool double_sided, f32 transmit, f32 spread) noexcept {
  gfx::ResolveMaterial material;
  material.albedo.w = roughness;
  if (double_sided && (transmit > 0.0f || spread > 0.0f))
    gfx::set_foliage_optics(material, transmit, spread);
  gfx::set_may_reflect(material, 1.0f);
  return gfx::material_reflects(material);
}

// A generated mesh's own optics, by its generator's declaration (`MeshGeneratorDesc::foliage`):
// none where the path names no generator this build carries, or one that declares nothing.
bool generated_foliage(std::string_view path, const JsonValue& file) {
  const assets::MeshGeneratorDesc* generator =
      assets::MeshGeneratorRegistry::global().find(assets::mesh_generator_of(path));
  return generator != nullptr && generator->foliage != nullptr && generator->foliage(file);
}

// Whether the generator `path` names declares foliage on its file.
bool says_foliage(std::string_view path) {
  const assets::MeshGeneratorDesc* generator =
      assets::MeshGeneratorRegistry::global().find(assets::mesh_generator_of(path));
  return generator != nullptr && generator->foliage != nullptr;
}

// R396: whether a mesh of the generator `path` names may take one of `pack`'s stochastic roles, by
// the generator's own word on the roles its files take (`MeshGeneratorDesc::takes_role`). A path
// that names no generator this build carries, or a generator that declares none, may take any.
bool reaches_stochastic_role(std::string_view path, const materials::Pack& pack) {
  const assets::MeshGeneratorDesc* generator =
      assets::MeshGeneratorRegistry::global().find(assets::mesh_generator_of(path));
  for (const materials::PackRole& role : pack.roles) {
    if (role.set.stochastic && (generator == nullptr || generator->takes_role == nullptr ||
                                generator->takes_role(role.role)))
      return true;
  }
  return false;
}

// What one file says of its own materials, before the scene's word is applied over it.
struct FileFacts {
  bool foliage = false;  // R240
  bool specular = false;
  bool counted = false;  // its own material count was learned: `flags` holds one word a material
  Vector<u32> flags;     // `geometry::k_material_sampling_stochastic` where a material asks (T150)
  // R235: a material seen through.
  bool transmit = false;
  bool reflect = false;  // R263: by its factor alone
  bool masked = false;   // R383: an alpha-tested material
  bool morphed = false;  // R383: morph targets
};

bool equal_ignoring_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

// A glTF material's `extras.sampling` by the import's rule (gltf.cpp, `sampling_word`): the string
// "stochastic" in any case asks; anything else, a value that is not a string included, is no
// request.
bool asks_stochastic(const JsonValue& material) {
  const JsonValue* extras = material.is_object() ? material.find("extras") : nullptr;
  const JsonValue* sampling =
      extras != nullptr && extras->is_object() ? extras->find("sampling") : nullptr;
  return sampling != nullptr && sampling->is_string() &&
         equal_ignoring_case(sampling->as_string(), "stochastic");
}

// A glTF material's `extras.projection` by the import's rule (gltf.cpp, `projection_word`): "mesh"
// or "world" in any case asks, as the projection's bits at the default tile (the prediction needs
// only whether); anything else is no request.
u32 asks_projection(const JsonValue& material) {
  const JsonValue* extras = material.is_object() ? material.find("extras") : nullptr;
  const JsonValue* projection =
      extras != nullptr && extras->is_object() ? extras->find("projection") : nullptr;
  if (projection == nullptr || !projection->is_string()) return 0u;
  const bool world = equal_ignoring_case(projection->as_string(), "world");
  if (!world && !equal_ignoring_case(projection->as_string(), "mesh")) return 0u;
  return geometry::material_sampling_projection(true, world, 0u);
}

// A glTF's JSON, parsed once for both facts: does a material state KHR_materials_ior or _specular
// at other than the defaults, and which materials ask for stochastic sampling.
void read_gltf_json(std::string_view text, FileFacts& out) {
  JsonValue root;
  if (!parse_json(text, root).ok) return;
  out.counted = true;  // a parsed file with no `materials` array has none of its own
  // R383: morph targets as the import keeps them (gltf.cpp, `begin_mesh_morph`): a mesh's channels
  // are its first primitive's targets. A mesh the default scene does not reach is still counted
  // here, the one guess: a pipeline made for nothing (`deform_cache_main`), never one missing.
  const JsonValue* meshes = root.find("meshes");
  if (meshes != nullptr && meshes->is_array()) {
    for (const JsonValue& mesh : meshes->as_array()) {
      const JsonValue* primitives = mesh.is_object() ? mesh.find("primitives") : nullptr;
      if (primitives == nullptr || !primitives->is_array() || primitives->as_array().empty())
        continue;
      const JsonValue& first = primitives->as_array()[0];
      const JsonValue* targets = first.is_object() ? first.find("targets") : nullptr;
      if (targets != nullptr && targets->is_array() && !targets->as_array().empty())
        out.morphed = true;
    }
  }
  const JsonValue* textures = root.find("textures");
  const JsonValue* materials = root.find("materials");
  if (materials == nullptr || !materials->is_array()) return;
  out.flags.resize(static_cast<u32>(materials->as_array().size()), 0u);
  u32 index = 0;
  for (const JsonValue& material : materials->as_array()) {
    if (asks_stochastic(material)) out.flags[index] = geometry::k_material_sampling_stochastic;
    out.flags[index] |= asks_projection(material);  // R236
    ++index;
    // R383: alpha-tested as the import reads it: "MASK", or "BLEND" over a base colour texture
    // whose image is the file's own `source` (gltf.cpp, `blend_read_as_mask`).
    const JsonValue* alpha = material.is_object() ? material.find("alphaMode") : nullptr;
    const JsonValue* look = material.is_object() ? material.find("pbrMetallicRoughness") : nullptr;
    const JsonValue* base =
        look != nullptr && look->is_object() ? look->find("baseColorTexture") : nullptr;
    const f32 at =
        base != nullptr && base->is_object() ? json_number(base->find("index"), -1.0f) : -1.0f;
    const JsonValue* texture = textures != nullptr && textures->is_array() && at >= 0.0f &&
                                       at < static_cast<f32>(textures->as_array().size())
                                   ? &textures->as_array()[static_cast<u32>(at)]
                                   : nullptr;
    const JsonValue* source =
        texture != nullptr && texture->is_object() ? texture->find("source") : nullptr;
    const bool pictured = source != nullptr && source->is_number();
    if (alpha != nullptr && alpha->is_string() &&
        (alpha->as_string() == "MASK" || (alpha->as_string() == "BLEND" && pictured)))
      out.masked = true;
    if (out.specular && out.transmit && out.foliage && out.reflect) continue;
    const JsonValue* ext = material.is_object() ? material.find("extensions") : nullptr;
    const JsonValue* sided = material.is_object() ? material.find("doubleSided") : nullptr;
    const JsonValue* dt = ext != nullptr && ext->is_object()
                              ? ext->find("KHR_materials_diffuse_transmission")
                              : nullptr;
    const bool two_sided = sided != nullptr && sided->is_bool() && sided->as_bool();
    // R263: the import's factor (glTF's default 1) and whether a map multiplies it.
    const JsonValue* pbr = material.is_object() ? material.find("pbrMetallicRoughness") : nullptr;
    if (!out.reflect && pbr != nullptr && pbr->is_object()) {
      const JsonValue* map = pbr->find("metallicRoughnessTexture");
      const f32 t = dt != nullptr && dt->is_object()
                        ? json_number(dt->find("diffuseTransmissionFactor"), 0.0f)
                        : 0.0f;
      if (!(map != nullptr && map->is_object()) &&
          factor_reflects(json_number(pbr->find("roughnessFactor"), 1.0f), two_sided,
                          t <= 0.0f ? 0.0f : (t >= 0.5f ? 1.0f : t / (1.0f - t)), 0.0f))
        out.reflect = true;
    }
    if (ext == nullptr || !ext->is_object()) continue;
    // R240: the import's foliage (gltf.cpp, R164-3): a two-sided material's diffuse transmission
    // t > 0, kept as t / (1 - t) and at most 1.
    if (!out.foliage && sided != nullptr && sided->is_bool() && sided->as_bool() && dt != nullptr &&
        dt->is_object()) {
      const f32 t = json_number(dt->find("diffuseTransmissionFactor"), 0.0f);
      if (t > 0.0f) out.foliage = declares_foliage(true, t >= 0.5f ? 1.0f : t / (1.0f - t), 0.0f);
    }
    // R235: a transmission over zero on a material that is not alpha-tested, as the load draws it.
    const JsonValue* through = ext->find("KHR_materials_transmission");
    const JsonValue* mode = material.find("alphaMode");
    if (through != nullptr && through->is_object() &&
        json_number(through->find("transmissionFactor"), 0.0f) > 0.0f &&
        !(mode != nullptr && mode->is_string() && mode->as_string() == "MASK"))
      out.transmit = true;
    if (out.specular) continue;
    const JsonValue* ior = ext->find("KHR_materials_ior");
    const JsonValue* spec = ext->find("KHR_materials_specular");
    if (ior == nullptr && spec == nullptr) continue;
    const bool ior_obj = ior != nullptr && ior->is_object();
    const bool spec_obj = spec != nullptr && spec->is_object();
    Vec3 colour{1.0f, 1.0f, 1.0f};
    const JsonValue* c = spec_obj ? spec->find("specularColorFactor") : nullptr;
    if (c != nullptr && c->is_array() && c->as_array().size() == 3) {
      colour = Vec3{json_number(&c->as_array()[0], 1.0f), json_number(&c->as_array()[1], 1.0f),
                    json_number(&c->as_array()[2], 1.0f)};
    }
    if (packs_specular(ior_obj ? json_number(ior->find("ior"), 1.5f) : 1.5f,
                       spec_obj ? json_number(spec->find("specularFactor"), 1.0f) : 1.0f, colour))
      out.specular = true;
  }
}

// `generated` (R240): a generator's file whose generator declares foliage (`generated_foliage`).
enum class MeshFileKind : u8 { none, gltf, glb, clusters, generated };

// By suffix, without regard to case: what a file is before anything reads it.
MeshFileKind mesh_file_kind(std::string_view path) noexcept {
  const auto ends = [path](std::string_view suffix) {
    if (path.size() < suffix.size()) return false;
    const std::string_view tail = path.substr(path.size() - suffix.size());
    for (usize i = 0; i < suffix.size(); ++i) {
      char c = tail[i];
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      if (c != suffix[i]) return false;
    }
    return true;
  };
  if (ends(".gltf")) return MeshFileKind::gltf;
  if (ends(".glb")) return MeshFileKind::glb;
  if (ends(".clusters")) return MeshFileKind::clusters;
  // Every generator this build carries (R263: an earlier load's record may name its file); only one
  // that declares foliage has its file read (`read_mesh_declarations`).
  const assets::MeshGeneratorDesc* generator =
      assets::MeshGeneratorRegistry::global().find(assets::mesh_generator_of(path));
  if (generator != nullptr) return MeshFileKind::generated;
  return MeshFileKind::none;
}

std::atomic<u64> g_mesh_declaration_reads{0};

// A `.glb`'s JSON chunk, every length checked against the file's size before anything is allocated.
void read_glb(const std::string& path, u64 size, FileFacts& out) {
  u32 head[5] = {};  // magic, version, length; the first chunk's length and type
  if (size < sizeof(head) || !read_range(path, 0, head, sizeof(head))) return;
  if (head[0] != 0x46546C67u || head[1] != 2u || head[4] != 0x4E4F534Au) return;
  if (head[2] > size || u64{head[3]} > size - sizeof(head) || head[3] > (64u << 20)) return;
  std::string text(head[3], '\0');
  if (!read_range(path, sizeof(head), text.data(), head[3])) return;
  read_gltf_json(text, out);
}

// A container's sections, trusted only at this build's version and only within the file's size:
// section 55's reflectance (R234), and the material count with section 33's flags (T150), as
// `geometry::ClusterFileReader` would range them; a container without section 33 is all plain.
// A fact `known` holds true already is not read for again (R240): one test a fact.
// G237: with `renderer.sward.transmission` on (`blades`), what generated the container (the
// generator section's second string, its kind), read with the material records: a sward's two-sided
// materials take a grass leaf's optics at the load by `geometry::flora_blade_transmission`, which
// the records are read by too. At most the section's first 256 bytes: a kind is a species' name.
std::string generator_kind_of(const std::string& path, u64 size,
                              const geometry::ClusterFileSection& section) {
  const u64 bytes = section.element_count < 256 ? section.element_count : 256;
  if (section.element_size != 1 || section.offset > size || bytes > size - section.offset)
    return {};
  std::string text(static_cast<usize>(bytes), '\0');
  if (!read_range(path, section.offset, text.data(), bytes)) return {};
  const usize first = text.find('\0');
  if (first == std::string::npos) return {};
  const usize second = text.find('\0', first + 1);
  if (second == std::string::npos) return {};
  return text.substr(first + 1, second - first - 1);
}

void read_clusters(const std::string& path, u64 size, const MeshDeclarations& known, FileFacts& out,
                   bool blades) {
  geometry::ClusterFileHeader header;
  if (size < sizeof(header) || !read_range(path, 0, &header, sizeof(header)) ||
      std::memcmp(header.magic, "CLST", 4) != 0 ||
      header.version != geometry::k_cluster_file_version || header.section_count > 4096 ||
      u64{header.section_count} * sizeof(geometry::ClusterFileSection) > size - sizeof(header))
    return;
  Vector<geometry::ClusterFileSection> sections(header.section_count);
  if (!read_range(path, sizeof(header), sections.data(),
                  u64{header.section_count} * sizeof(geometry::ClusterFileSection)))
    return;
  const geometry::ClusterFileSection* sampling = nullptr;
  const geometry::ClusterFileSection* records_of = nullptr;  // R240: the materials themselves
  const geometry::ClusterFileSection* generator = nullptr;   // G237: what made it
  u64 materials = 0;
  for (const geometry::ClusterFileSection& section : sections) {
    // R383: morph channels, which the load keeps (`ClusterMesh::morph_channels`).
    if (section.kind == static_cast<u32>(geometry::ClusterSection::MorphChannels) &&
        section.element_count != 0)
      out.morphed = true;
    if (section.kind == static_cast<u32>(geometry::ClusterSection::Generator)) {
      generator = &section;
      continue;
    }
    if (section.kind == static_cast<u32>(geometry::ClusterSection::Materials)) {
      materials = section.element_count;
      records_of = &section;
      continue;
    }
    if (section.kind == static_cast<u32>(geometry::ClusterSection::MaterialSampling)) {
      sampling = &section;
      continue;
    }
    // Section 55's records are 32 bytes since R235 and 24 before (cluster_file.h). They hold two
    // facts, a reflectance and a transmission: read until both are known (R240's rule).
    const u64 stride = section.element_size;
    if (((known.specular || out.specular) && (known.transmit || out.transmit)) ||
        section.kind != static_cast<u32>(geometry::ClusterSection::MaterialSpecular) ||
        (stride != sizeof(geometry::ClusterFileMaterialSpecular) &&
         stride != geometry::k_material_specular_record_v1) ||
        section.element_count > 65536)
      continue;
    const u64 bytes = section.element_count * stride;
    if (section.offset > size || bytes > size - section.offset) return;
    Vector<u8> raw(static_cast<u32>(bytes));
    if (!read_range(path, section.offset, raw.data(), bytes)) return;
    for (u64 k = 0; k < section.element_count; ++k) {
      geometry::ClusterFileMaterialSpecular r;
      std::memcpy(static_cast<void*>(&r), raw.data() + k * stride, static_cast<usize>(stride));
      if ((r.extensions & (assets::k_ext_ior | assets::k_ext_specular)) != 0 &&
          packs_specular(r.ior, r.specular, r.color))
        out.specular = true;
      if ((r.extensions & assets::k_ext_transmission) != 0 && r.transmission > 0.0f)
        out.transmit = true;  // R235 (the alpha mode is the load's to refuse: a guess at worst)
    }
  }
  if (materials > 65536) return;  // past what any record section is trusted with: not counted
  out.counted = true;
  out.flags.resize(static_cast<u32>(materials), 0u);
  // R240: a material's foliage optics, in its alpha word (`alpha_word_with_foliage`, R164); R263: a
  // material with no roughness map whose factor alone may reflect, after that byte.
  if ((!known.foliage || !known.reflect) && materials != 0 &&
      records_of->element_size == sizeof(geometry::ClusterFileMaterial) &&
      records_of->offset <= size &&
      materials * sizeof(geometry::ClusterFileMaterial) <= size - records_of->offset) {
    Vector<geometry::ClusterFileMaterial> records(static_cast<u32>(materials));
    // The kind only where the switch is on: the records' foliage and reflection are both the
    // load's.
    const std::string kind =
        blades && generator != nullptr ? generator_kind_of(path, size, *generator) : std::string();
    if (read_range(path, records_of->offset, records.data(),
                   materials * sizeof(geometry::ClusterFileMaterial))) {
      for (const geometry::ClusterFileMaterial& m : records) {
        const bool sided = geometry::alpha_word_double_sided(m.alpha);
        const f32 transmit =
            geometry::flora_blade_transmission(kind, sided, geometry::alpha_word_transmit(m.alpha),
                                               geometry::alpha_word_spread(m.alpha));
        const f32 spread = geometry::alpha_word_spread(m.alpha);
        out.foliage = out.foliage || declares_foliage(sided, transmit, spread);
        out.reflect =
            out.reflect || (geometry::decode_optional_image(m.metallic_roughness_image) < 0 &&
                            factor_reflects(m.roughness, sided, transmit, spread));
        out.masked = out.masked || geometry::alpha_word_mode(m.alpha) == assets::k_alpha_mask;
      }
    }
  }
  // Section 33 holds both the stochastic ask and R236's projection bits: read until both are known.
  if ((known.stochastic && known.projection) || materials == 0 || sampling == nullptr ||
      sampling->element_size != sizeof(geometry::ClusterFileMaterialSampling) ||
      sampling->element_count < materials)
    return;
  const u64 bytes = materials * sizeof(geometry::ClusterFileMaterialSampling);
  if (sampling->offset > size || bytes > size - sampling->offset) return;
  Vector<geometry::ClusterFileMaterialSampling> records(static_cast<u32>(materials));
  if (!read_range(path, sampling->offset, records.data(), bytes)) return;
  for (u32 k = 0; k < records.size(); ++k)
    out.flags[k] = records[k].flags;
}

// The scene's word over a file whose material count is not known: plain materials as many as its
// entries name plus one no entry names (T150's stand-in), so no entry is refused for want of one.
void plain_stand_in(const Vector<SceneMeshInfo::MaterialSampling>& sampling, Vector<u32>& flags) {
  if (sampling.empty()) return;
  i32 highest = -1;
  for (const SceneMeshInfo::MaterialSampling& entry : sampling)
    highest = entry.material > highest ? entry.material : highest;
  flags.assign(static_cast<u32>(highest + 2), 0u);
}

// The load's rule over one mesh's materials (`apply_mesh_sampling`, then `apply_mesh_projection`,
// R236): whether any material is stochastic, and whether any is projected, at the end. An entry the
// load would refuse declares nothing.
struct SampledFacts {
  bool stochastic = false;
  bool projection = false;
};
SampledFacts sampled_facts(const Vector<SceneMeshInfo::MaterialSampling>& sampling,
                           const Vector<SceneMeshInfo::MaterialProjection>& projection,
                           Vector<u32>& flags) {
  std::string ignored;
  SampledFacts facts;
  if (!sampling.empty() && !apply_mesh_sampling(sampling, flags, ignored)) return facts;
  if (!projection.empty() && !apply_mesh_projection(projection, flags, ignored)) return facts;
  for (const u32 f : flags) {
    if ((f & geometry::k_material_sampling_stochastic) != 0) facts.stochastic = true;
    if ((f & geometry::k_material_sampling_projected) != 0) facts.projection = true;
  }
  return facts;
}

// The scene's projection entries over a file whose material count is not known (R236), as
// `plain_stand_in` does for its sampling entries: the larger of the two counts they need.
void plain_stand_in_projection(const Vector<SceneMeshInfo::MaterialProjection>& projection,
                               Vector<u32>& flags) {
  i32 highest = -1;
  for (const SceneMeshInfo::MaterialProjection& entry : projection)
    highest = entry.material > highest ? entry.material : highest;
  if (!projection.empty() && flags.size() < static_cast<u32>(highest + 2))
    flags.resize(static_cast<u32>(highest + 2), 0u);
}

// Whether the worker reads `mesh` (`mesh_files_to_read`): by suffix, and never a recipe's path
// (`handed`, sorted).
bool read_on_worker(const std::string& mesh, const Vector<std::string>& handed) {
  return mesh_file_kind(mesh) != MeshFileKind::none &&
         !std::binary_search(handed.begin(), handed.end(), mesh);
}

Vector<std::string> handed_paths(const SceneDesc& desc) {
  Vector<std::string> handed;  // the recipes' paths, sorted: never read from the disk
  for (const MeshRecipe& recipe : desc.recipes)
    handed.push_back(recipe.path);
  std::sort(handed.begin(), handed.end());
  return handed;
}

}  // namespace

u64 mesh_declaration_reads() noexcept {
  return g_mesh_declaration_reads.load(std::memory_order_relaxed);
}

u64 mesh_declaration_byte_reads() noexcept {
  return g_mesh_declaration_byte_reads.load(std::memory_order_relaxed);
}

namespace {
// A whole file into `text`, counted with the ranges (`mesh_declaration_byte_reads`).
bool read_whole(const std::string& path, u64 size, std::string& text) {
  if (size > (u64{64} << 20)) return false;
  g_mesh_declaration_byte_reads.fetch_add(1, std::memory_order_relaxed);
  return io::read_file(path, text) == io::Status::Ok;
}
}  // namespace

bool read_mesh_declarations(const std::string& path, MeshDeclarations& out,
                            const Vector<SceneMeshInfo::MaterialSampling>& sampling,
                            const Vector<SceneMeshInfo::MaterialProjection>& projection,
                            bool blades) {
  const MeshFileKind kind = mesh_file_kind(path);
  if (kind == MeshFileKind::none) return false;
  io::FileInfo info;
  if (io::stat_file(path, info) != io::Status::Ok) return false;
  g_mesh_declaration_reads.fetch_add(1, std::memory_order_relaxed);
  FileFacts facts;
  switch (kind) {
    case MeshFileKind::gltf: {
      std::string text;
      if (read_whole(path, info.size, text)) read_gltf_json(text, facts);
      break;
    }
    case MeshFileKind::glb: read_glb(path, info.size, facts); break;
    case MeshFileKind::clusters: read_clusters(path, info.size, out, facts, blades); break;
    case MeshFileKind::generated: {  // R240: the generator's word on its file, never a build
      std::string text;
      JsonValue root;
      if (!out.foliage && says_foliage(path) && read_whole(path, info.size, text) &&
          parse_json(text, root).ok)
        facts.foliage = generated_foliage(path, root);
      break;
    }
    case MeshFileKind::none: break;
  }
  out.foliage = out.foliage || facts.foliage;
  out.specular = out.specular || facts.specular;
  out.transmit = out.transmit || facts.transmit;  // R235
  out.reflect = out.reflect || facts.reflect;     // R263
  out.masked = out.masked || facts.masked;        // R383
  out.morphed = out.morphed || facts.morphed;     // R383
  // The file's own ask, then the scene's word over it in order (T150): the load's one rule.
  if (!facts.counted) {
    plain_stand_in(sampling, facts.flags);
    plain_stand_in_projection(projection, facts.flags);
  }
  const SampledFacts sampled = sampled_facts(sampling, projection, facts.flags);
  out.stochastic = out.stochastic || sampled.stochastic;
  out.projection = out.projection || sampled.projection;  // R236
  return true;
}

// ---- what an earlier load found may reflect (R263)
// --------------------------------------------------------------------------------------------------

namespace {
std::atomic<u64> g_reflect_record_reads{0};
std::atomic<u64> g_reflect_record_writes{0};
constexpr std::string_view k_reflect_record_format = "engine.early.reflect/1\n";

u64 record_name_hash(std::string_view mesh_path) {
  const std::string normalized = io::normalize_path(mesh_path);
  return hash_bytes(normalized.data(), normalized.size());
}

std::string hex16(u64 v) {
  char text[17];
  for (i32 i = 15; i >= 0; --i, v >>= 4)
    text[i] = "0123456789abcdef"[v & 15u];
  text[16] = '\0';
  return text;
}

bool parse_hex16(std::string_view text, u64& out) {
  if (text.size() != 16) return false;
  out = 0;
  for (const char c : text) {
    const u64 digit = c >= '0' && c <= '9'   ? u64(c - '0')
                      : c >= 'a' && c <= 'f' ? u64(c - 'a' + 10)
                                             : u64{16};
    if (digit == 16) return false;
    out = out << 4 | digit;
  }
  return true;
}

std::string record_bytes(u64 identity) {
  return std::string(k_reflect_record_format) + hex16(identity) + "\n";
}

// The root the load will read its derived data under (`load_scene`'s rule): `desc.ddc`, or the root
// above the executable when the file names none; empty when the load reads no cache.
std::string record_root(const ReflectRecords& records) {
  if (!records.cache) return {};
  return records.ddc.empty() ? geometry::find_ddc_root(platform::executable_directory())
                             : records.ddc;
}

std::string record_dir(const std::string& ddc) { return io::join_path(ddc, "early/reflect"); }

// The records under `ddc` by name, sorted: a listing, no record read.
Vector<u64> listed_records(const std::string& ddc) {
  Vector<u64> out;
  Vector<io::DirEntry> entries;
  if (ddc.empty() || io::list_directory(record_dir(ddc), entries) != io::Status::Ok) return out;
  for (const io::DirEntry& entry : entries) {
    u64 name = 0;
    if (!entry.is_directory && entry.name.size() == 20 && entry.name.ends_with(".txt") &&
        parse_hex16(std::string_view(entry.name).substr(0, 16), name))
      out.push_back(name);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::string record_file(const std::string& ddc, u64 name) {
  return io::join_path(record_dir(ddc), hex16(name) + ".txt");
}

// Whether the record named `name` holds `identity`.
bool record_holds(const std::string& ddc, u64 name, u64 identity) {
  g_reflect_record_reads.fetch_add(1, std::memory_order_relaxed);
  std::string text;
  return io::read_file(record_file(ddc, name), text) == io::Status::Ok &&
         text == record_bytes(identity);
}

// Whether the record for `path` holds the file's identity now.
bool record_confirms(const std::string& ddc, const std::string& path) {
  u64 identity = 0;
  return mesh_file_identity(path, identity) && record_holds(ddc, record_name_hash(path), identity);
}
}  // namespace

ReflectRecords reflect_records_of(const SceneDesc& desc) {
  ReflectRecords out;
  out.cache = desc.cache;
  out.ddc = desc.ddc;
  if (!desc.cache || desc.recipes.empty()) return out;
  // Only a recipe a record names is hashed: one listing of the records here, and none at all for a
  // scene nothing was recorded for (the worker lists them again; it is one small directory).
  const Vector<u64> names = listed_records(record_root(out));
  if (names.empty()) return out;
  // Named by the scene's mesh path, as the load's `SourceMesh::path` is; a recipe is found by its
  // path exactly here (a mesh whose recipe the load finds by its end only is never recorded).
  HashMap<u64, u32> recipe_of;
  for (u32 r = 0; r < desc.recipes.size(); ++r)
    recipe_of.try_emplace(record_name_hash(desc.recipes[r].path), r);
  for (const std::string& mesh : desc.meshes) {
    const u64 name = record_name_hash(mesh);
    const u32* r = recipe_of.find_value(name);
    if (r == nullptr || desc.recipes[*r].path != mesh ||
        !std::binary_search(names.begin(), names.end(), name))
      continue;
    const std::string& bytes = desc.recipes[*r].bytes;
    out.handed.push_back({name, hash_bytes(bytes.data(), bytes.size())});
  }
  return out;
}

std::string reflect_record_path(const std::string& ddc, std::string_view mesh_path) {
  return record_file(ddc, record_name_hash(mesh_path));
}

namespace {
// R411: every file `mesh_file_identity` opened, on any thread (`mesh_identity_reads`).
std::atomic<u64> g_identity_reads{0};
}  // namespace

u64 mesh_identity_reads() noexcept { return g_identity_reads.load(std::memory_order_relaxed); }

bool mesh_file_identity(const std::string& path, u64& identity) {
  const MeshFileKind kind = mesh_file_kind(path);
  io::FileInfo info;
  if (kind == MeshFileKind::none || io::stat_file(path, info) != io::Status::Ok) return false;
  g_identity_reads.fetch_add(1, std::memory_order_relaxed);
  if (kind == MeshFileKind::clusters) {
    // The header holds the hash of every byte after it (`ClusterFileHeader::content_hash`).
    geometry::ClusterFileHeader header;
    if (info.size < sizeof(header) || !read_range(path, 0, &header, sizeof(header))) return false;
    identity = hash_bytes(&header, sizeof(header));
    return true;
  }
  if (kind == MeshFileKind::glb) {
    u32 head[5] = {};
    if (info.size < sizeof(head) || !read_range(path, 0, head, sizeof(head)) ||
        u64{head[3]} > info.size - sizeof(head) || head[3] > (64u << 20))
      return false;
    std::string text(head[3], '\0');
    if (!read_range(path, sizeof(head), text.data(), head[3])) return false;
    identity = hash_combine(hash_bytes(head, sizeof(head)), hash_bytes(text.data(), text.size()));
    return true;
  }
  std::string text;
  if (!read_whole(path, info.size, text)) return false;
  identity = hash_bytes(text.data(), text.size());
  return true;
}

void record_reflecting_mesh(const SceneData& data, const Vector<u32>& mesh_base,
                            const Vector<gfx::ResolveMaterial>& table,
                            const Vector<u8>& table_material) {
  // A load that draws the glossy band (R456) marks by a wider bound than the next load may, so what
  // it marked says nothing of a load with the switch off, and is not recorded.
  if (surface_glossy_enabled()) return;
  const u32 meshes = std::min<u32>(data.sources.size(), mesh_base.size());
  for (u32 m = 0; m < meshes; ++m) {
    const SourceMesh& source = data.sources[m];
    const u32 end = m + 1 < meshes ? mesh_base[m + 1] : table.size();
    bool reflects = false;
    for (u32 e = mesh_base[m]; e < end && e < table.size() && !reflects; ++e)
      reflects = (e >= table_material.size() || table_material[e] != 0) &&
                 gfx::material_reflects(table[e]);
    if (!reflects || source.texture_ddc.empty()) continue;
    // A recipe handed by its path's end has no identity the worker can form (it matches handed
    // recipes by their exact path, `reflect_records_of`): passed over, as a file of no kind the
    // worker reads is by `mesh_file_identity`, so a later mesh it can confirm is recorded.
    u64 identity = source.handed_hash;  // a handed recipe's bytes, or the file's
    if (source.handed ? identity == 0 : !mesh_file_identity(source.path, identity)) continue;
    // The first such mesh is enough: the worker stops at the first file that says so.
    const std::string path = reflect_record_path(source.texture_ddc, source.path);
    const std::string bytes = record_bytes(identity);
    std::string held;
    if (io::read_file(path, held) == io::Status::Ok && held == bytes) return;
    const io::Status made = io::make_directories(record_dir(source.texture_ddc));
    g_reflect_record_writes.fetch_add(1, std::memory_order_relaxed);
    const io::Status wrote =
        made == io::Status::Ok ? io::write_file_atomic(path, bytes) : made;  // whole or old
    ENGINE_LOG_INFO(log_renderer, "a mesh that may reflect, recorded for the early compile",
                    log::field("mesh", source.path), log::field("record", path),
                    log::field("written", wrote == io::Status::Ok));
    return;
  }
}

Vector<u64> reflect_record_names(const ReflectRecords& records) {
  return listed_records(record_root(records));
}

bool reflect_record_confirms(const ReflectRecords& records, const Vector<u64>& names,
                             const std::string& path) {
  if (names.empty() || !std::binary_search(names.begin(), names.end(), record_name_hash(path)))
    return false;
  const std::string root = record_root(records);
  return !root.empty() && record_confirms(root, path);
}

u64 reflect_record_reads() noexcept {
  return g_reflect_record_reads.load(std::memory_order_relaxed);
}

u64 reflect_record_writes() noexcept {
  return g_reflect_record_writes.load(std::memory_order_relaxed);
}

DeclarationReads read_declarations(const Vector<MeshFileToRead>& files,
                                   const ReflectRecords& records, MeshDeclarations declared,
                                   bool through, bool blades) {
  // **The mesh files' declarations, on the worker and not on the load's thread** (renderer.md,
  // "The resolve compiles from the scene file"): one read a file, in the scene's order, until every
  // fact the key takes from them is known. A fact added to `MeshDeclarations` adds its term to
  // `known` and its field to the worker's key; the loop stays the one pass. R383's `masked`
  // and `morphed` are not the key's, so they hold no read open: the facts record, which reads
  // every file, carries them.
  const auto known = [through](const MeshDeclarations& d) {
    return d.specular && d.stochastic && d.foliage && d.projection && d.reflect &&
           (d.transmit || !through);
  };
  DeclarationReads out;
  // R263: what earlier loads recorded may reflect, listed once; a record is read only for a file
  // of this list whose path names one.
  const std::string root = declared.reflect ? std::string() : record_root(records);
  const Vector<u64> names = listed_records(root);
  out.listed = names.size();
  for (const auto& [name, identity] : records.handed) {  // a handed recipe: no file to read
    if (declared.reflect || names.empty()) break;
    if (std::binary_search(names.begin(), names.end(), name) &&
        record_holds(root, name, identity)) {
      declared.reflect = true;
      out.reflect_record = record_file(root, name);
    }
  }
  for (const MeshFileToRead& file : files) {
    if (known(declared)) break;
    // A water body's file is the water class at the load: no record of it is taken, as nothing its
    // materials say of reflection is.
    const bool named = !file.water && !declared.reflect && !names.empty() &&
                       std::binary_search(names.begin(), names.end(), record_name_hash(file.path));
    // R240's left-over: a generator's file says only its foliage, and through a record its
    // reflection, so once both are known or unrecorded it is not opened at all.
    // R267: never a file the scene's own entry samples or projects, whose word over the generated
    // mesh is the load's whichever generator made it (ground-by-place's boulder, `Stochastic` by
    // its entry, was passed over once an oak had said foliage, so the worker started the plain
    // module).
    if (!named && mesh_file_kind(file.path) == MeshFileKind::generated &&
        (declared.foliage || !says_foliage(file.path)) && file.sampling.empty() &&
        file.projection.empty())
      continue;
    const bool reflect_before = declared.reflect;
    out.opened +=
        read_mesh_declarations(file.path, declared, file.sampling, file.projection, blades) ? 1u
                                                                                            : 0u;
    if (file.water) declared.reflect = reflect_before;  // the water class: never a surface's
    if (named && !declared.reflect && record_confirms(root, file.path)) {
      declared.reflect = true;
      out.reflect_record = record_file(root, record_name_hash(file.path));
    }
    if (declared.reflect && !reflect_before) out.reflect_from = file.path;
  }
  out.declared = declared;
  return out;
}

Vector<MeshFileToRead> mesh_files_to_read(const SceneDesc& desc) {
  const Vector<std::string> handed = handed_paths(desc);
  Vector<MeshFileToRead> out;
  for (u32 m = 0; m < desc.meshes.size(); ++m) {
    if (!read_on_worker(desc.meshes[m], handed)) continue;
    MeshFileToRead file;
    file.path = desc.meshes[m];
    if (m < desc.mesh_info.size()) {
      file.sampling = desc.mesh_info[m].sampling;
      file.projection = desc.mesh_info[m].projection;    // R236
      file.water = desc.mesh_info[m].water.has_value();  // R263
    }
    out.push_back(std::move(file));
  }
  return out;
}

ResolveVariant predict_resolve_variant(const SceneDesc& desc, const ResolvedSettings& resolved,
                                       gfx::Format color_format) {
  ResolveVariant v;
  v.shadows = resolved.shadows;
  v.diagnose = resolve_diagnose_of(resolved);  // R283 S6: zero with `direct`, as the renderer's
  v.color_format = color_format;
  v.tint = !desc.tints.empty();  // R261: as the load sets `SceneData::tinted`, from the same list
  v.wet = wet_surfaces_held(desc);  // W408: the load's own question
  v.snow = scene_snow_on(desc.terrain);  // W410: the upload asks the same function
  v.decals = !desc.decals.empty();  // R467: the list the load carries
  const bool detailed = detail_map_tunable();  // R468, as the load will read it
  for (const SceneMeshInfo& info : desc.mesh_info) {
    if (detailed && !info.detail.empty()) v.detail_map = true;
    if (info.water.has_value()) v.water = true;
    // R273: a body drawn from a live grid keys the resolve as the renderer will, by the grid's own
    // test in `GpuScene::make_water_live` (two cells a side at least, a cell of some size). The
    // renderer also asks for an instance of the mesh, which the prediction cannot see: a scene that
    // names a grid body and places none is predicted with the bit and drawn without it.
    if (info.water.has_value() && !info.water->channel && info.water->body.shape.grid.has_value()) {
      const auto& g = *info.water->body.shape.grid;
      if (g.nx >= 2 && g.nz >= 2 && g.cell_m > 0.0f)
        v.diagnose |= gfx::k_resolve_diagnose_water_live;
    }
  }
  // **The scene's `Mesh.sampling` over a mesh no file of which is read** (T150; renderer.md,
  // "Stochastic mesh materials"): plain materials as many as its entries name plus one, by the
  // load's one rule, in order. A mesh file's own word (a container's section 33, a glTF's
  // `extras.sampling`) and the scene's over it are the early compile's worker's to read
  // (`read_mesh_declarations`), so nothing here opens a file.
  const Vector<std::string> handed = handed_paths(desc);
  for (u32 m = 0; m < desc.meshes.size() && m < desc.mesh_info.size(); ++m) {
    const SceneMeshInfo& info = desc.mesh_info[m];
    if ((info.sampling.empty() && info.projection.empty()) ||
        read_on_worker(desc.meshes[m], handed))
      continue;
    Vector<u32> flags;
    plain_stand_in(info.sampling, flags);
    plain_stand_in_projection(info.projection, flags);  // R236, by the same rule
    const SampledFacts sampled = sampled_facts(info.sampling, info.projection, flags);
    if (sampled.stochastic) v.stochastic = true;
    if (sampled.projection) v.projection = true;
  }
  v.terrain = desc.terrain.enabled && desc.terrain.materials.has_value();
  v.standing_water = standing_water_stated(desc.terrain);  // W409: the renderer's own reading
  // The mesh room keeps the foliage lines whatever was declared (gpu_scene.cpp, R177's review
  // finding A7): the GPU scene's own rule, asked with what the file says. Whether a stream setting
  // finds the scene paged is the load's to say: a stream setting is read as paged here.
  bool tile_meshes = false;
  for (const StreamedPlacements& entry : desc.streamed)
    tile_meshes = tile_meshes || entry.tile_meshes;
  const bool room = GpuScene::wants_mesh_room(world_is_dynamic(desc.world, !desc.streamed.empty()),
                                              resolved.stream, tile_meshes);
  if (room) v.foliage = true;
  // A declared reflectance (R234): the masked rule, the GPU scene's. The files' own words are read
  // on the early compile's worker (`EarlyPipelines::start`), never here on the load's thread.
  for (const StreamedPlacements& entry : desc.streamed)
    v.specular = v.specular || (room && entry.tile_meshes_specular);
  // What the file's recipes use: a role they name, a rock recipe's own `material.sampling`, and
  // (R240) a recipe's own optics by its generator's word (a flora tree's leaves), each recipe
  // parsed once; a mesh file's, a generator's file included, are the worker's to read.
  const std::string dir = desc.materials.empty()
                              ? materials::default_pack_dir(platform::executable_directory())
                              : desc.materials;
  const materials::Pack* pack = materials::pack_at(dir);
  for (const MeshRecipe& recipe : desc.recipes) {
    JsonValue root;
    if (!parse_json(recipe.bytes, root).ok) continue;
    read_recipe(root, pack, v);
    if (!v.foliage) v.foliage = generated_foliage(recipe.path, root);
  }
  // What only the generators know: a generated mesh that names no role takes the pack's default
  // ones (the rocks', the banks'), so a pack with a stochastic role is read as reaching a scene
  // that generates meshes. A guess, said on renderer.md with the cases it gets wrong.
  // R213 and R347, the renderer's own reading (`scene_light_bits`): from the lights it will load,
  // none with `scene_lights` off (R361), so a launch with `--no-lights` predicts the pipelines it
  // makes.
  const SceneLightBits lit_bits = scene_light_bits(resolved, desc);
  v.light_cap = lit_bits.light_cap;
  v.diagnose |= lit_bits.hit_lamps;
  v.diagnose |= lit_bits.webs;  // R389: the lamps' webs, read from the file as the renderer reads
  v.unshadowed = v.shadows && lit_bits.unshadowed;  // R464
  v.lamp_pictures = lit_bits.pictures;  // R459: and the pictures they throw
  // R267, both ways round: a world's placement entry generates only where its tiles hand meshes or
  // one of its resident meshes is made at the load (a recipe, a generator's file); one that places
  // built containers (the meadow's sward families) generates nothing, and the worker reads those
  // containers' own words. A generator's file the scene names directly (ground-by-place's boulder)
  // is a generated mesh like a handed recipe.
  // R396: a recipe or a generator's file whose generator declares the roles its files may take
  // (`MeshGeneratorDesc::takes_role`, flora's `<species>/<part>`) reaches those alone, so wind-
  // street's oaks beside a pack whose stochastic roles are a rock's and a plaster's start the plain
  // water module its load draws; what no file names the generator of (placed instances or
  // buildings, a stream's tiles) and a generator that declares nothing reach every one.
  // W458: a `.glb` handed as its bytes (the water's, by a load that keeps nothing) is no
  // generator's file and takes no role, as the same mesh named by its file takes none below.
  if (pack != nullptr) {
    bool reaches = desc.placed_instances > 0 || desc.placed_buildings > 0;
    for (const StreamedPlacements& entry : desc.streamed)
      reaches = reaches || entry.tile_meshes;
    for (const MeshRecipe& recipe : desc.recipes)
      reaches = reaches || (mesh_file_kind(recipe.path) != MeshFileKind::glb &&
                            reaches_stochastic_role(recipe.path, *pack));
    for (const std::string& mesh : desc.meshes)
      reaches = reaches || (mesh_file_kind(mesh) == MeshFileKind::generated &&
                            reaches_stochastic_role(mesh, *pack));
    for (const materials::PackRole& role : pack->roles) {
      if (reaches && role.set.stochastic) v.stochastic = true;
    }
  }
  return v;
}

EarlyPipelines::~EarlyPipelines() { destroy(); }

void EarlyPipelines::join() noexcept {
  if (worker_.joinable()) worker_.join();
}

void EarlyPipelines::wait_for_reads(std::unique_lock<std::mutex>& lock) const {
  read_cv_.wait(lock, [this] { return !stats_.started || stats_.read; });
}

bool EarlyPipelines::start(const gfx::Device& device, const ResolveVariant& variant,
                           const std::string& shader_manifest, std::string* error,
                           Vector<MeshFileToRead> mesh_files, ReflectRecords records,
                           const SceneFactsLookup* facts_lookup) {
  const auto fail = [&](std::string sentence) {
    stats_.reason = sentence;
    if (error != nullptr) *error = std::move(sentence);
    return false;
  };
  if (device_ != nullptr) return fail("the early pipelines were started already");
  if (resolve_classes_tunable() != ResolveClassMode::Off) {
    return fail("renderer.resolve.classes is not off: the split's pipelines are made at creation");
  }
  if (variant.shadows && !device.features().acceleration_structure)
    return fail("the device has no acceleration structures for the resolve's shadow rays");
  device_ = &device;
  // R377: a load begins here, before the renderer's (pipeline_batch.h, `begin_pipeline_load`), so
  // the worker's compile is never counted as made after an earlier load's first frame.
  gfx::begin_pipeline_load(device);
  std::string why;
  if (!shaders_.create(&device, &why)) return fail(why);
  add_resolve_modules(shaders_);
  const std::string manifest = resolve_manifest_path(shader_manifest);
  if (!manifest.empty() && !shaders_.load_manifest(manifest, &why)) return fail(why);
  // The scene's own shape (`GpuScene::bindless_config`), and the key carries what the device
  // clamped it to, so the pipeline is only ever taken by a renderer whose set matches it.
  if (!bindless_.create(device, GpuScene::bindless_config(), &why)) return fail(why);
  // The module is the worker's to take, after its reads: a mesh file's stochastic request (T150)
  // picks it, and stochastic sampling is a module, not a specialization.
  stats_.key.color_format = variant.color_format;
  stats_.key.foliage = variant.foliage;
  stats_.key.light_cap = variant.light_cap;
  stats_.key.specular = variant.specular;
  stats_.key.reflect = variant.reflect;        // R71
  stats_.key.projection = variant.projection;  // R236
  stats_.key.layout = bindless_.capacity();
  stats_.key.diagnose = variant.diagnose;  // R283
  // R330: what the load will find where the switch is on and its water has a shore to hold.
  stats_.key.wet_reach = variant.water && water_wet_reach_tunable();
  // R380: as the renderer will answer it, but for a Panini view, which it refuses once its views
  // are laid out: then the keys differ and the renderer makes its own.
  stats_.key.water_reflect_pass =
      variant.water && variant.shadows && water_reflect_pass_tunable();
  stats_.key.tint = variant.tint;                  // R261
  stats_.key.lamp_pictures = variant.lamp_pictures;  // R459
  stats_.key.wet = variant.wet;    // W408
  stats_.key.standing_water = variant.standing_water;  // W409
  stats_.key.snow = variant.snow;  // W410
  stats_.key.decals = variant.decals;  // R467
  stats_.key.detail_map = variant.detail_map;  // R468
  // W133: a guess as R330's is; a scene whose water is all closed or calm holds no whitecaps, and
  // with the switch on its early pipeline is made again.
  stats_.key.whitecaps = variant.water && water_whitecaps_tunable();
  stats_.key.unshadowed = variant.unshadowed;  // R464
  // R455: read here, on the calling thread, as the renderer's creation will read it.
  stats_.key.sun_disc = variant.shadows && sun_disc_tunable() != SunDisc::Off;
  stats_.mesh_files = mesh_files.size();
  stats_.started = true;
  ENGINE_LOG_INFO(log_renderer, "early pipeline started",
                  log::field("format", gfx::format_name(variant.color_format)),
                  log::field("foliage", variant.foliage), log::field("specular", variant.specular),
                  log::field("stochastic", variant.stochastic),
                  log::field("mesh_files", mesh_files.size()));
  // The worker owns nothing: it reads the files it was handed, takes the module their facts pick,
  // uses the layout made above, and writes the key's last facts and the handle under the lock.
  // Creating a pipeline on another thread is the device's normal use (the pipeline cache is not
  // externally synchronized; pipeline_batch.h); the library is the worker's until `take` or
  // `destroy` joins it.
  // R235: the switch as the load will read it, here on the calling thread. Off, no material is
  // marked seen through, so the fact is known (false) before any file is read.
  // R270's switch the same way; either one makes the files' transmission a fact to read.
  const bool through = surface_transmit_enabled();
  const bool share = transmit_share_enabled();
  // G237: the blades' switch the same way, as the load will read it.
  const bool blades = sward_transmission_tunable();
  // R378: the scene's facts record, where the caller named one (scene_facts.h).
  SceneFactsLookup lookup;
  if (facts_lookup != nullptr) lookup = *facts_lookup;
  worker_ = std::thread([this, files = std::move(mesh_files), predicted = variant, through, share,
                         blades, records = std::move(records), lookup = std::move(lookup)] {
    // The mesh files' declarations (`read_declarations`), from what the scene file said.
    MeshDeclarations predicted_facts;
    predicted_facts.specular = predicted.specular;
    predicted_facts.stochastic = predicted.stochastic;
    predicted_facts.foliage = predicted.foliage;  // R240
    predicted_facts.projection = predicted.projection;
    predicted_facts.transmit = (through || share) && predicted.transmit;  // R235, R270
    predicted_facts.reflect = predicted.reflect;                          // R263
    DeclarationReads reads;
    SceneFactsReads with_facts;
    const u64 identities_before = mesh_identity_reads();
    {
      ENGINE_STARTUP_STAGE("early resolve mesh reads");
      // R378: from the scene's facts record where there is one (no mesh file opened), else the
      // files, and then the record written; with no root, the files as before.
      with_facts = read_declarations_with_facts(files, records, predicted_facts, through || share,
                                                blades, lookup);
      reads = with_facts.reads;
      profiling::trace_items(reads.opened);
    }
    const MeshDeclarations& declared = reads.declared;
    const u32 opened = reads.opened;
    // R377: the module and the specialization from the one choice the renderer makes too
    // (scene_pipeline_list.h), on the facts as this worker knows them.
    ScenePipelineFacts facts;
    facts.water = predicted.water;
    facts.terrain = predicted.terrain;
    facts.stochastic = declared.stochastic;
    facts.foliage = declared.foliage;
    facts.light_cap = stats_.key.light_cap;
    facts.specular = declared.specular;
    // W409: a scene of puddles reflects by them, whatever its materials say (gpu_scene.cpp). Said
    // here and not in what the worker starts from, whose word is the mesh files' and is recorded.
    facts.reflect = declared.reflect || predicted.standing_water;
    facts.transmit = through && declared.transmit;
    facts.pane_share = share && declared.transmit;  // R270
    facts.projection = declared.projection;
    facts.wet_reach = stats_.key.wet_reach;
    facts.water_reflect_pass = stats_.key.water_reflect_pass;
    facts.tint = stats_.key.tint;
    facts.detail_map = stats_.key.detail_map;
    facts.whitecaps = stats_.key.whitecaps;
    facts.unshadowed_lamps = stats_.key.unshadowed;  // R464
    facts.lamp_pictures = stats_.key.lamp_pictures;
    facts.sun_disc = stats_.key.sun_disc;  // R455
    facts.wet = stats_.key.wet;
    facts.standing_water = predicted.standing_water;  // W409
    facts.snow = stats_.key.snow;
    facts.decals = stats_.key.decals;
    const ResolvePipelineChoice choice =
        resolve_pipeline_choice(facts, predicted.shadows, stats_.key.diagnose);
    std::string missing;
    const gfx::Shader* module = shaders_.get(choice.module, &missing);
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      module_ = module;
      if (module != nullptr) {
        stats_.key.module = module->name;
        stats_.key.hash = module->hash;
      } else {
        // No module, no compile: the renderer makes its own, and `take` says why.
        error_ = missing;
        stats_.reason = "the early compile found no module: " + missing;
        stats_.done = true;
      }
      stats_.key.dark_room = dark_room_terms_of(choice.specialization);  // R576: what it is given
      stats_.key.constants = choice.specialization;                      // R590: all of it
      stats_.key.specular = declared.specular;
      stats_.key.foliage = declared.foliage;               // R240
      stats_.key.transmit = through && declared.transmit;  // R235: off at the load, none
      stats_.key.pane_share = share && declared.transmit;  // R270: the same
      stats_.key.projection = declared.projection;         // R236
      stats_.key.reflect = facts.reflect;                  // R263, W409
      stats_.reflect_record = reads.reflect_record;        // R263: removed if proven wrong
      stats_.facts = scene_facts_state_name(with_facts.state);  // R378
      stats_.facts_record = with_facts.path;
      stats_.facts_undeclared = with_facts.undeclared;  // R411: handed to the load
      // Every thread's identity reads in this thread's read window are counted: a handed load
      // makes none of its own, but the GPU scene's R263 read can fall into it where the load did
      // not wait for the worker (engine-host's first render after `render.load`, and engine-view
      // with no root) (R411).
      stats_.key_identities = static_cast<u32>(mesh_identity_reads() - identities_before);
      stats_.mesh_files_read = opened;
      stats_.read = true;
    }
    read_cv_.notify_all();
    ENGINE_LOG_INFO(
        log_renderer, "early pipeline read its mesh files", log::field("files", files.size()),
        log::field("read", opened), log::field("specular", declared.specular),
        log::field("stochastic", declared.stochastic), log::field("foliage", declared.foliage),
        log::field("reflect", declared.reflect), log::field("reflect_records", reads.listed),
        log::field("reflect_from", std::string_view(reads.reflect_from)),
        log::field("shader",
                   module != nullptr ? std::string_view(module->name) : std::string_view()));
    if (module == nullptr) return;
    gfx::GraphicsPipelineDesc desc;
    desc.vertex = desc.fragment = module_->module;
    desc.vertex_entry = "vs_fullscreen";
    desc.fragment_entry = "fs_resolve";
    desc.layout = bindless_.pipeline_layout();
    desc.color_format = stats_.key.color_format;
    desc.specialization = choice.specialization;
    gfx::PipelineHandle made;
    std::string failure;
    const i64 begin = time::monotonic_ns();
    const bool ok = gfx::create_graphics_pipeline(*device_, desc, made, &failure);
    const f64 seconds = static_cast<f64>(time::monotonic_ns() - begin) * 1.0e-9;
    ENGINE_LOG_INFO(log_renderer, "early pipeline made", log::field("shader", module_->name),
                    log::field("ms", seconds * 1.0e3), log::field("ok", ok));
    const std::lock_guard<std::mutex> lock(mutex_);
    pipeline_ = ok ? made : gfx::PipelineHandle{};
    error_ = std::move(failure);
    stats_.done = true;
    stats_.ok = ok;
    stats_.seconds = seconds;
  });
  return true;
}

std::string differing_constants(const gfx::Specialization& a, const gfx::Specialization& b) {
  std::string out;
  const auto add = [&out](u32 id) {
    out += out.empty() ? "constant " : ", constant ";
    out += std::to_string(id);
  };
  // The place of `id` in `s`, `s.count` where it is not there.
  const auto place_of = [](const gfx::Specialization& s, u32 id) {
    u32 at = 0;
    while (at < s.count && s.ids[at] != id)
      ++at;
    return at;
  };
  for (u32 i = 0; i < a.count; ++i) {
    const u32 at = place_of(b, a.ids[i]);
    if (at == b.count || b.values[at] != a.values[i]) add(a.ids[i]);
  }
  for (u32 i = 0; i < b.count; ++i) {
    if (place_of(a, b.ids[i]) == a.count) add(b.ids[i]);
  }
  return out;
}

bool EarlyPipelines::has(const ResolveKey& key) const {
  std::unique_lock<std::mutex> lock(mutex_);
  wait_for_reads(lock);
  return stats_.started && !stats_.taken && stats_.key == key;
}

bool EarlyPipelines::take(const ResolveKey& key, gfx::PipelineHandle& out) {
  {
    std::unique_lock<std::mutex> lock(mutex_);
    wait_for_reads(lock);
    // Nothing started, or taken already (a shader reload's re-create): not a wrong guess.
    if (!stats_.started || stats_.taken) return false;
    // The worker found no module for what the files said (`reason` says why): nothing to take,
    // and not a wrong guess.
    if (stats_.key.module.empty()) return false;
    if (!(stats_.key == key)) {
      ++stats_.mismatched;
      std::string differs;
      const auto add = [&differs](const char* what) {
        differs += differs.empty() ? "" : ", ";
        differs += what;
      };
      if (key.module != stats_.key.module) add("module");
      // R267: a module is four facts (`resolve_module_name`) and R462's switch
      // (`water_march_module`); the line names each that differs, so a wrong guess
      // says which fact it was ("module, stochastic"), not only that it was one.
      const auto part_of = [](const std::string& m, std::string_view part) {
        return m.find(part) != std::string::npos;
      };
      constexpr std::pair<std::string_view, const char*> k_module_facts[] = {
          {"_rt", "shadows"},
          {"_water", "water"},
          {"_terrain", "terrain"},
          {"_stochastic", "stochastic"},
          {"_march", "water_march"}};
      for (const auto& [part, fact] : k_module_facts) {
        if (part_of(key.module, part) != part_of(stats_.key.module, part)) add(fact);
      }
      if (key.hash != stats_.key.hash) add("hash");
      if (key.color_format != stats_.key.color_format) add("format");
      if (key.foliage != stats_.key.foliage) add("foliage");
      if (key.light_cap != stats_.key.light_cap) add("light_cap");
      if (key.specular != stats_.key.specular) add("specular");
      if (key.reflect != stats_.key.reflect) add("reflect");
      if (key.transmit != stats_.key.transmit) add("transmit");  // R235
      if (key.pane_share != stats_.key.pane_share) add("pane_share");  // R270
      if (key.projection != stats_.key.projection) add("projection");
      if (key.diagnose != stats_.key.diagnose) add("diagnose");  // R283
      if (key.wet_reach != stats_.key.wet_reach) add("wet_reach");
      if (key.water_reflect_pass != stats_.key.water_reflect_pass) add("water_reflect_pass");
      if (key.vertex_color != stats_.key.vertex_color) add("vertex_color");  // R244
      if (key.tint != stats_.key.tint) add("tint");                          // R261
      if (key.whitecaps != stats_.key.whitecaps) add("whitecaps");
      if (key.coat != stats_.key.coat) add("coat");                             // R469
      if (key.unshadowed != stats_.key.unshadowed) add("unshadowed");           // R464
      if (key.lamp_pictures != stats_.key.lamp_pictures) add("lamp_pictures");  // R459
      if (key.sun_disc != stats_.key.sun_disc) add("sun_disc");                 // R455
      if (key.wet != stats_.key.wet) add("wet");  // W408
      if (key.standing_water != stats_.key.standing_water) add("standing_water");  // W409
      if (key.snow != stats_.key.snow) add("snow");  // W410
      if (key.decals != stats_.key.decals) add("decals");  // R467
      if (key.detail_map != stats_.key.detail_map) add("detail_map");  // R468
      if (key.dark_room != stats_.key.dark_room) add("dark_room");  // R576
      // R590: the constants by id, a fact's above among them; alone, a switch was changed since.
      const std::string constants = differing_constants(stats_.key.constants, key.constants);
      if (!constants.empty()) add(constants.c_str());
      if (!(key.layout == stats_.key.layout)) add("layout");
      stats_.reason =
          "asked for " + key.module + ", started " + stats_.key.module + "; differs in " + differs;
      ENGINE_LOG_INFO(log_renderer, "early pipeline not taken", log::field("asked", key.module),
                      log::field("started", stats_.key.module), log::field("differs", differs));
      // R263: a record said `reflect` and the load found nothing that may reflect, so the record
      // is wrong for good (an input its identity does not cover changed: a repainted map, the
      // pack, the generator's code). It goes, best effort and silent, so one load is misled and
      // the next guesses from the file again; left, it would mislead every later load.
      if (stats_.key.reflect && !key.reflect && !stats_.reflect_record.empty()) {
        const io::Status removed = io::remove_file(stats_.reflect_record);
        if (removed != io::Status::Ok)
          ENGINE_LOG_INFO(log_renderer, "a wrong reflect record was not removed",
                          log::field("record", std::string_view(stats_.reflect_record)),
                          log::field("status", io::status_name(removed)));
      }
      // R378: a facts record that was taken, in a load whose key differs in a fact the mesh files
      // may say, may be what was wrong: claiming more than the files now say, or less (an input
      // its key does not cover changed: a generator's code, a reading rule, a map). It goes, as
      // the reflect record does, so the next load reads the files and writes it again; left, a
      // wrong one would mislead every later load. When the scene file's own prediction was the
      // wrong part the record goes all the same, which costs that next load the files' reads,
      // and its `undeclared` facts go with it
      // (renderer.md, "The scene's facts at the content build").
      const bool fact_differs =
          part_of(key.module, "_stochastic") != part_of(stats_.key.module, "_stochastic") ||
          key.foliage != stats_.key.foliage || key.specular != stats_.key.specular ||
          key.reflect != stats_.key.reflect || key.transmit != stats_.key.transmit ||
          key.pane_share != stats_.key.pane_share || key.projection != stats_.key.projection;
      if (fact_differs && stats_.facts == "read" && !stats_.facts_record.empty()) {
        const io::Status removed = io::remove_file(stats_.facts_record);
        ENGINE_LOG_INFO(log_renderer, "a wrong scene facts record was removed",
                        log::field("record", std::string_view(stats_.facts_record)),
                        log::field("status", io::status_name(removed)));
      }
      return false;
    }
  }
  join();  // the one compile; nothing else of it runs on the caller's thread
  const std::lock_guard<std::mutex> lock(mutex_);
  // The worker has ended: its module and layout are no longer needed by anything (a pipeline
  // keeps neither), so the set's pool and the sixteen modules go now rather than at `destroy`.
  bindless_.destroy();
  shaders_.destroy();
  module_ = nullptr;
  if (!pipeline_.valid()) {
    stats_.reason = "the early compile failed: " + error_;
    ENGINE_LOG_WARN(log_renderer, "early pipeline failed; made at creation",
                    log::field("reason", error_));
    return false;
  }
  out = pipeline_;
  pipeline_ = {};
  stats_.taken = true;
  return true;
}

void EarlyPipelines::destroy() noexcept {
  join();
  if (device_ != nullptr && pipeline_.valid()) gfx::destroy_pipeline(*device_, pipeline_);
  pipeline_ = {};
  bindless_.destroy();
  shaders_.destroy();
  module_ = nullptr;
  device_ = nullptr;
}

EarlyPipelines::Stats EarlyPipelines::stats() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

EarlyPipelines::Stats EarlyPipelines::stats_after_reads() const {
  std::unique_lock<std::mutex> lock(mutex_);
  wait_for_reads(lock);
  return stats_;
}

bool start_early_resolve(EarlyPipelines& early, const gfx::Device& device, const SceneDesc& desc,
                         const RenderSettings& settings, gfx::Format color_format,
                         const std::string& shader_manifest) {
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), nullptr, resolved);
  std::string why;
  // R378: where the scene's facts record is, and whether the GPU scene will make a mesh room (the
  // rule `predict_resolve_variant` asks it by), which is when a record's undeclared facts apply.
  bool tile_meshes = false;
  for (const StreamedPlacements& entry : desc.streamed)
    tile_meshes = tile_meshes || entry.tile_meshes;
  const bool room = GpuScene::wants_mesh_room(world_is_dynamic(desc.world, !desc.streamed.empty()),
                                              resolved.stream, tile_meshes);
  const SceneFactsLookup lookup = scene_facts_lookup(desc, room);
  // No argument reads a mesh file: the mesh files (and the facts record, and each file's identity
  // for its key) are read on the worker, after `start`'s refusals, so a refused start reads none of
  // them. R411: the load takes the record's path and its undeclared facts from the worker
  // (`hand_early_facts`) where this returns true, so no mesh file's identity is read twice; a host
  // that loads without a started worker reads them on its own thread (`read_undeclared_facts`).
  const bool with_root = !lookup.root.empty();
  if (!early.start(device, predict_resolve_variant(desc, resolved, color_format), shader_manifest,
                   &why, mesh_files_to_read(desc), reflect_records_of(desc), &lookup)) {
    ENGINE_LOG_INFO(log_renderer, "early pipeline not started", log::field("reason", why));
    return false;
  }
  return with_root;
}

bool hand_early_facts(const SceneDesc& desc, const EarlyPipelines& early, SceneData& data) {
  if (!desc.facts_from_early || !data.tile_meshes) return false;
  // After the worker's reads. Its key is the one `read_undeclared_facts` would form from the desc
  // as it was at the start (the same input but its regions, `scene_facts_input`; the same switch),
  // and it is the one used on purpose: a mesh the host appends after the start (`--player`'s body,
  // engine-view) is in neither the worker's key nor the record, so the record the GPU scene names
  // is the one the worker wrote and a tile's undeclared facts are recorded and taken next load.
  // The wait is a stage of its own, so a load by stage shows it inside `load scene`.
  ENGINE_STARTUP_STAGE("wait for early facts");
  const EarlyPipelines::Stats stats = early.stats_after_reads();
  data.facts_record = stats.facts_record;
  data.undeclared_facts = stats.facts_record.empty() ? 0u : stats.facts_undeclared;
  return !stats.facts_record.empty();
}

JsonValue early_summary(const EarlyPipelines* early) {
  JsonValue out = JsonValue::object();
  if (early == nullptr) {
    out.set("started", JsonValue(false));
    return out;
  }
  const EarlyPipelines::Stats s = early->stats();
  out.set("started", JsonValue(s.started));
  out.set("done", JsonValue(s.done));
  out.set("ok", JsonValue(s.ok));
  out.set("taken", JsonValue(s.taken));
  out.set("mismatched", JsonValue(s.mismatched));
  out.set("seconds", JsonValue(s.seconds));
  if (s.started) out.set("shader", JsonValue(s.key.module));
  if (!s.reason.empty()) out.set("reason", JsonValue(s.reason));
  // R378: whether the mesh files' facts came from the scene's record ("read": no file opened), and
  // how many files the worker opened.
  out.set("facts", JsonValue(s.facts));
  out.set("mesh_files_read", JsonValue(s.mesh_files_read));
  // R411: the mesh files whose identity the worker read for the record's key, and every identity
  // this process read on any thread: equal on a load the worker hands its key to, twice the first
  // where the load's thread formed the key again.
  out.set("key_identities", JsonValue(s.key_identities));
  out.set("identities_read", JsonValue(mesh_identity_reads()));
  return out;
}

}  // namespace engine::renderer
