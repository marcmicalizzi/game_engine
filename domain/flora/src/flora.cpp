// The flora file, its key, and the container the solver's mesh is built into (flora.h).
#include "fern_lod.h"
#include "kit.h"
#include "maturity.h"
#include "species.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/assets/mesh_generator.h>
#include <domain/flora/alpine.h>
#include <domain/flora/atlas_share.h>
#include <domain/flora/flora.h>
#include <domain/flora/palm.h>
#include <domain/flora/regeneration.h>
#include <domain/flora/roots.h>
#include <domain/flora/shrubs.h>
#include <domain/flora/sward.h>
#include <domain/flora/trees.h>
#include <domain/flora/understory.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/geometry/flora_species.h>
#include <domain/geometry/material_sampling.h>
#include <domain/materials/materials.h>
#include <domain/texture/material_textures.h>
#include <domain/texture/texture_build.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::flora {

namespace {
bool materials_in_range(const FloraFile& file, std::string& error);
bool read_flora_value(const JsonValue& root, FloraFile& out, std::string& error);
// Whether the file asks for its size class's atlases and can have them (G230): its species must be
// one that can be grown from a size alone, the species table's `FloraSpeciesInfo::profile`, since
// that tree is the class's stand-in. A species whose look is a parameter block of its own has none.
bool shares_atlases(const FloraFile& file) {
  return file.share_atlases && !file.regeneration && detail::is_tree_species(file.species);
}
}  // namespace

bool read_flora_file(std::string_view text, FloraFile& out, std::string& error) {
  out = FloraFile{};
  JsonValue root;
  const JsonParseResult parsed = parse_json(text, root);
  if (!parsed.ok) {
    error = "line " + std::to_string(parsed.line) + ": " + parsed.message;
    return false;
  }
  return read_flora_value(root, out, error);
}

namespace {

// `read_flora_file` past the parse: a caller that holds the parsed file (the generator's foliage
// word, R240) reads it without a second parse.
bool read_flora_value(const JsonValue& root, FloraFile& out, std::string& error) {
  out = FloraFile{};
  schema::ReadContext ctx;
  if (!schema::from_json(out, root, ctx) || !ctx.ok()) {
    std::string text_errors;
    for (const schema::Diagnostic& d : ctx.diagnostics) {
      if (!text_errors.empty()) text_errors += "; ";
      text_errors += d.path.empty() ? d.message : d.path + ": " + d.message;
    }
    error = text_errors.empty() ? std::string("not an engine.flora.FloraFile") : text_errors;
    return false;
  }
  if (out.share_atlases && !shares_atlases(out)) {
    error = "share_atlases needs a species with a growth profile (one that reads `tree`), not \"" +
            out.species + (out.regeneration ? "\" with regeneration" : "\"");
    return false;
  }
  // The classes' step is read only by a recipe that shares (G230), so only there is it checked.
  if (out.share_atlases && !class_step_in_range(out.atlas_class_step, error)) return false;
  if (out.regeneration)
    return regeneration_in_range(out.species, *out.regeneration, error) &&
           materials_in_range(out, error);
  if (!detail::maturity_in_range(out.species, out.tree, error)) return false;
  FloraFile resolved;
  if (!detail::is_tree_species(out.species) &&
      !detail::resolve_legacy_maturity(out, resolved, error))
    return false;
  const FloraFile& checked = detail::is_tree_species(out.species) ? out : resolved;
  bool in_range = false;
  if (detail::is_tree_species(checked.species)) {
    in_range = detail::tree_in_range(checked.species, checked.tree, error);
  } else if (checked.species == k_species_date_palm) {
    in_range = palm_in_range(checked.palm, error);
  } else if (checked.species == k_species_broadleaf) {
    in_range = broadleaf_in_range(checked.broadleaf, error);
  } else if (checked.species == k_species_conifer) {
    in_range = conifer_in_range(checked.conifer, error);
  } else if (checked.species == k_species_birch) {
    in_range = birch_in_range(checked.birch, error);
  } else if (checked.species == k_species_willow) {
    in_range = willow_in_range(checked.willow, error);
  } else if (checked.species == k_species_orchard) {
    in_range = orchard_in_range(checked.orchard, error);
  } else if (checked.species == k_species_ancient) {
    in_range = ancient_in_range(checked.ancient, error);
  } else if (alpine_profile(checked.species) != nullptr) {
    in_range = alpine_in_range(checked.species, checked.alpine, error);
  } else if (shrub_profile(checked.species) != nullptr) {
    in_range = shrub_growth_in_range(checked.species, checked.shrub_growth, error);
  } else if (checked.species == k_species_shrub) {
    in_range = shrub_in_range(checked.shrub, error);
  } else if (checked.species == k_species_fern) {
    in_range = fern_in_range(checked.fern, error);
  } else if (checked.species == k_species_tuft) {
    in_range = tuft_in_range(checked.tuft, error);
  } else if (checked.species == k_species_herb) {
    in_range = herb_in_range(checked.herb, error);
  } else if (checked.species == k_species_meadow) {
    in_range = meadow_plant_in_range(checked.meadow, error);
  } else if (checked.species == "roots") {
    in_range = roots_in_range(checked.roots, error);
  } else if (checked.species == "sward") {
    if (checked.materials.has_value()) {
      error = "sward v1 bakes its own blade colour; external material sets are unsupported";
      return false;
    }
    in_range = sward_in_range(checked.sward, error);
  } else {
    error = "unknown flora species \"" + checked.species + "\"; available:";
    for (const auto& info : geometry::k_flora_species) {
      // A species no flora solver grows (the cover's mats) is the catalogue's, not a recipe's.
      if (info.motion != geometry::FloraMotionKind::none || info.name == "roots" ||
          alpine_profile(info.name) != nullptr)
        error += " " + std::string(info.name);
    }
    return false;
  }
  return in_range && materials_in_range(out, error);
}

// A recipe's set in the shape domain/materials takes.
materials::MaterialSet set_of(const MaterialSet& s) {
  materials::MaterialSet out;
  out.base_color = s.base_color;
  out.normal = s.normal;
  out.roughness = s.roughness;
  out.metallic = s.metallic;
  out.height = s.height;
  out.tile_m = s.tile_m;
  out.normal_scale = s.normal_scale;
  return out;
}

// Which of the recipe's sets a part takes.
// `none`: a part no recipe block names (a herb's flowers: the pack's role or the flat colour).
enum class Block : u8 { bark, leaf, skirt, none };

// One material of a species, in its material order: the part's word in its role, how its UVs are
// laid out, and the recipe's set it reads (flora.md, "Materials").
struct PartRole {
  const char* part;
  materials::UvLayout layout;
  Block block;
};

constexpr PartRole k_palm_parts[] = {{"bark", materials::UvLayout::metres, Block::bark},
                                     {"frond", materials::UvLayout::metres, Block::leaf},
                                     {"skirt", materials::UvLayout::metres, Block::skirt}};
constexpr PartRole k_conifer_parts[] = {{"bark", materials::UvLayout::metres, Block::bark},
                                        {"needles", materials::UvLayout::card, Block::leaf}};
// The broadleaf's, and any species' that says nothing of its own: a barked tube and leaf cards.
constexpr PartRole k_tree_parts[] = {{"bark", materials::UvLayout::metres, Block::bark},
                                     {"leaf", materials::UvLayout::card, Block::leaf}};

// The understory's (flora.md, "The understory"): a fern's fronds, a tuft's blades, a herb's leaves
// and flowers, every one a card that takes its image whole.
constexpr PartRole k_fern_parts[] = {{"frond", materials::UvLayout::card, Block::leaf},
                                     {"dead_frond", materials::UvLayout::card, Block::skirt}};
constexpr PartRole k_tuft_parts[] = {{"blade", materials::UvLayout::card, Block::leaf}};
constexpr PartRole k_herb_parts[] = {{"leaf", materials::UvLayout::card, Block::leaf},
                                     {"flower", materials::UvLayout::card, Block::none},
                                     {"dead_leaf", materials::UvLayout::card, Block::skirt}};

std::span<const PartRole> parts_of(const std::string& species) {
  if (species == k_species_date_palm) return k_palm_parts;
  if (species == k_species_conifer || detail::is_evergreen_species(species)) return k_conifer_parts;
  if (species == k_species_fern) return k_fern_parts;
  if (species == k_species_tuft) return k_tuft_parts;
  if (species == "sward") return k_tuft_parts;
  if (species == "roots") return std::span<const PartRole>(k_tree_parts, 1);
  if (species == k_species_herb || species == k_species_meadow) return k_herb_parts;
  return k_tree_parts;
}

const std::optional<MaterialSet>& block_set(const FloraMaterials& block, Block which) {
  static const std::optional<MaterialSet> k_nothing;
  switch (which) {
    case Block::leaf: return block.leaf;
    case Block::skirt: return block.skirt;
    case Block::none: return k_nothing;
    case Block::bark: break;
  }
  return block.bark;
}

bool materials_in_range(const FloraFile& file, std::string& error) {
  if (!file.materials.has_value()) return true;
  const FloraMaterials& m = *file.materials;
  const std::pair<const char*, const std::optional<MaterialSet>*> sets[] = {
      {"bark", &m.bark}, {"leaf", &m.leaf}, {"skirt", &m.skirt}, {"wood", &m.wood}};
  for (const auto& [name, set] : sets) {
    if (!set->has_value()) continue;
    const std::string field = std::string("engine.flora.FloraFile.materials.") + name;
    if (!materials::set_in_range(set_of(**set), field, error)) return false;
  }
  return true;
}

}  // namespace

std::string flora_role(const std::string& species, u32 material) {
  const std::span<const PartRole> parts = parts_of(species);
  if (material >= parts.size()) return std::string();
  // A palm's roles are "palm/..." and a tuft's "grass/...": the material lab's words, not the
  // solver's.
  // A meadow's drift is herbs, and takes a herb's roles.
  const std::string prefix = species == k_species_date_palm ? std::string("palm")
                             : species == k_species_tuft    ? std::string("grass")
                             : species == k_species_meadow  ? std::string(k_species_herb)
                                                            : species;
  return prefix + "/" + parts[material].part;
}

void apply_flora_materials(const FloraFile& file, const materials::Pack* pack,
                           geometry::ClusterFileData& out) {
  if (file.species == "sward") return;  // one baked source for blades, cards and ground
  const std::span<const PartRole> parts = parts_of(file.species);
  for (u32 i = 0; i < out.materials.size() && i < parts.size(); ++i) {
    materials::MaterialSet recipe;
    if (file.materials.has_value()) {
      const std::optional<MaterialSet>& set = block_set(*file.materials, parts[i].block);
      if (set.has_value()) recipe = set_of(*set);
    }
    // Juveniles carry individual needle ribbons, not the adult spray image's whole shoot.
    const std::string role =
        file.regeneration && detail::is_evergreen_species(file.species) && i == 1
            ? file.species + "/juvenile_needle"
            : flora_role(file.species, i);
    if (const materials::MaterialSet* chosen = materials::resolve_set(&recipe, pack, role))
      materials::apply_set(*chosen, parts[i].layout, out, i);
  }
  // Where each image's built texture will be — its roles and options, and a zero key, since an
  // image named by path is not the container's bytes (texture/material_textures.h) — so a host's
  // texture step finds them from the container alone.
  if (!out.image_paths.empty()) texture::fill_cluster_texture_records(out);
}

namespace {
// The species the conifer solver builds: the bare `conifer` and every evergreen profile, whose
// chain (G120) keys their containers apart from every other species'.
bool builds_conifer(const std::string& species) {
  return species == k_species_conifer || detail::is_evergreen_species(species);
}
// The species the broadleaf solver builds: the bare `broadleaf` and every deciduous profile, whose
// chain keys their containers by `k_broadleaf_chain_version` (G121).
bool builds_broadleaf(const std::string& species) {
  return species == k_species_broadleaf ||
         (detail::is_tree_species(species) && !detail::is_evergreen_species(species));
}

// A container's identity before the bake's images: the parameters' (`flora_source_hash`), and for
// the conifers the chain's version (G120). Mixed here and not into `flora_source_hash`, which is
// also a tree's shape to the deadwood that solves it without the chain and whose key it is part
// of, so a dead spruce's entry does not rebuild for a star it never draws.
// The species whose stem stands on the ground with a skirt (G201; flora.md, "The trunk's skirt"),
// and so whose container records a seat.
bool seated_species(const FloraFile& file) {
  const std::string& s = file.species;
  return !file.regeneration &&
         (s == k_species_date_palm || s == k_species_broadleaf || s == k_species_conifer ||
          s == k_species_birch || s == k_species_willow || s == k_species_orchard ||
          s == k_species_ancient || detail::is_tree_species(s));
}

// What a recipe's far forms are baked from (G321; flora.md, "The impostor chain"): the one answer
// the key (`flora_source_hash_with`, `bakes_normals`) and the bake (`build_flora_container`) both
// ask, so neither can hold a list the other does not.
struct FarBake {
  bool family = false;  // the family's solver hands back a chain, whose normals `bake_chain` bakes
  bool images = false;  // the bake samples the images of the recipe's first two materials
  bool on = false;      // the recipe's resolutions ask for a level
};

// In `solve_flora`'s order. The families are those whose solver hands back an impostor chain
// (`solve_flora`'s `levels`): a regeneration form, the alpine and shrub profiles, every tree
// species, `broadleaf`, `conifer`, `birch`, `ancient` and the sward, which paints its own blades
// and takes no material set. The willow, the orchard, the plain shrub, the fern, the tuft, the
// herb, the meadow plant, the roots and the date palm solve no chain and bake nothing. Answered
// before any solve, so a plant that grows no leaf (a shrub of dead stems) is asked by its
// resolution alone and is keyed by images it does not bake: a rebuild too many, never a stale one.
FarBake far_bake(const FloraFile& file) {
  const auto sampled = [](u32 card_px, u32 far_px) {
    return FarBake{true, true, card_px != 0 || far_px != 0};
  };
  const std::string& s = file.species;
  if (file.regeneration) return sampled(0, file.regeneration->impostor_px);
  if (alpine_profile(s) != nullptr) return sampled(0, file.alpine.impostor_px);
  if (shrub_profile(s) != nullptr) return sampled(0, file.shrub_growth.impostor_px);
  if (detail::is_tree_species(s)) return sampled(file.tree.card_bake_px, file.tree.impostor_px);
  if (s == k_species_broadleaf)
    return sampled(file.broadleaf.card_bake_px, file.broadleaf.impostor_px);
  if (s == k_species_conifer) return sampled(file.conifer.card_bake_px, file.conifer.impostor_px);
  if (s == k_species_birch) return sampled(file.birch.card_bake_px, file.birch.impostor_px);
  if (s == k_species_ancient) return sampled(file.ancient.card_bake_px, file.ancient.impostor_px);
  if (s == "sward") return FarBake{true, false, true};
  return FarBake{};
}
}  // namespace

bool bakes_normals(const FloraFile& file) { return far_bake(file).family; }

namespace {

u64 container_hash(const FloraFile& file) {
  u64 h = flora_source_hash(file);
  // The tangent-space convention the bakes write their normals in (R202): a property of what is
  // baked, not of the tree's shape, so here and only for a family that bakes one. Half of those key
  // on a version of their own, so the convention is folded rather than left to `k_flora_version`;
  // a family that bakes no normal, and the deadwood and litter keyed by `flora_source_hash`, do not
  // move when it does.
  if (bakes_normals(file)) h = hash_combine(h, k_baked_normal_convention);
  if (!file.regeneration && builds_conifer(file.species))
    h = hash_combine(h, k_conifer_chain_version);
  // The broadleaf solver's chain (G121) the same way: `broadleaf` and the deciduous profiles.
  if (!file.regeneration && builds_broadleaf(file.species))
    h = hash_combine(h, k_broadleaf_chain_version);
  // The birch's and the ancient tree's own solvers' chains (sweep-P1) the same way.
  if (!file.regeneration && file.species == k_species_birch)
    h = hash_combine(h, k_birch_chain_version);
  if (!file.regeneration && file.species == k_species_ancient)
    h = hash_combine(h, k_ancient_chain_version);
  // The seat (G201 stage 2) is the container's and not the tree's shape: keyed here, so a tree's
  // entry rebuilds to carry it and the deadwood's key, which takes the shape, does not move.
  if (seated_species(file)) h = hash_combine(h, k_flora_seat_version);
  // The broadleaf's and the conifer's structural table (A45), the same way.
  const std::string& s = file.species;
  if (!file.regeneration &&
      (s == k_species_broadleaf || s == k_species_conifer || detail::is_tree_species(s)))
    h = hash_combine(h, k_flora_structure_version);
  // The atlases of a size class (G230): the container's images and its star's planes, never the
  // tree's shape, so here and not in `flora_source_hash`; and only for a recipe that asks for them.
  // The classes' step with it, by its bits: `flora_source_hash` drops both fields, so this is the
  // one place the step reaches the key, and two steps never answer for each other's container.
  if (file.share_atlases) {
    h = hash_combine(h, k_atlas_share_version);
    h = hash_combine(h, hash_bytes(&file.atlas_class_step, sizeof(file.atlas_class_step)));
  }
  return h;
}
}  // namespace

u32 flora_needle_card_version(const FloraFile& file) {
  return !file.regeneration && builds_conifer(file.species) ? k_conifer_chain_version : 0u;
}

bool flora_source_hash_with(const FloraFile& file, const assets::MeshGeneratorInputs& inputs,
                            u64& out, std::string& error) {
  out = container_hash(file);
  if (inputs.hosts == nullptr || inputs.hosts->read_image == nullptr) return true;
  // The bake samples a material's base-colour, normal and roughness images (G93), so the three of
  // each of the two materials key the tree. The key moves exactly when the atlases' bytes can: a
  // pack with no normal or roughness image hashes the base colours alone, as it did, and the
  // species that bake no chain take none of this. `far_bake` says which recipes bake from images,
  // and the bake asks it too: lists kept here missed five tree profiles until G122 and the five
  // shrub profiles until G321, whose atlases did not move their key.
  const FarBake baked = far_bake(file);
  if (!baked.images || !baked.on) return true;
  geometry::ClusterFileData materials;
  materials.materials.resize(2);
  materials.material_sampling.resize(2);
  apply_flora_materials(file, inputs.materials, materials);
  for (u32 material = 0; material < 2; ++material) {
    const geometry::ClusterFileMaterial& m = materials.materials[material];
    const i32 slots[3] = {m.base_color_image, m.normal_image,
                          geometry::decode_optional_image(m.metallic_roughness_image)};
    for (const i32 slot : slots) {
      if (slot < 0 || static_cast<u32>(slot) >= materials.image_paths.size() ||
          materials.image_paths[slot].empty())
        continue;
      // The host's hash of the image when it has one (a load's table, a pack's index: no read;
      // roadmap W75), else the bytes' — the same number, so the key does not depend on which
      // answered.
      u64 image_hash = 0;
      if (inputs.hosts->hash_image != nullptr) {
        if (!inputs.hosts->hash_image(inputs.hosts->context, materials.image_paths[slot],
                                      image_hash, error))
          return false;
      } else {
        Vector<u8> bytes;
        if (!inputs.hosts->read_image(inputs.hosts->context, materials.image_paths[slot], bytes,
                                      error))
          return false;
        image_hash = hash_bytes(bytes.data(), bytes.size());
      }
      out = hash_combine(out, image_hash);
    }
  }
  return true;
}

namespace {
// The member of `engine.flora.FloraFile` a species' parameters are in.
const char* species_member(const std::string& species) {
  if (alpine_profile(species) != nullptr) return "alpine";
  if (shrub_profile(species) != nullptr) return "shrub_growth";
  if (detail::is_tree_species(species)) return "tree";
  if (species == k_species_broadleaf) return "broadleaf";
  if (species == k_species_conifer) return "conifer";
  if (species == k_species_birch) return "birch";
  if (species == k_species_willow) return "willow";
  if (species == k_species_orchard) return "orchard";
  if (species == k_species_ancient) return "ancient";
  if (species == k_species_shrub) return "shrub";
  if (species == k_species_fern) return "fern";
  if (species == k_species_tuft) return "tuft";
  if (species == "sward") return "sward";
  if (species == "roots") return "roots";
  if (species == k_species_herb) return "herb";
  if (species == k_species_meadow) return "meadow";
  return "palm";
}
}  // namespace

std::string canonical_flora_json(const FloraFile& file) {
  // The species, its own parameters and the materials — nothing of the species not chosen, so a
  // palm's key does not move when the broadleaf's defaults do. The writer sorts the keys.
  const JsonValue whole = schema::to_json(file);
  JsonValue canonical = JsonValue::object();
  for (const char* key :
       {"species", file.regeneration ? "regeneration" : species_member(file.species),
        "materials"}) {
    const JsonValue* value = whole.find(key);
    if (value != nullptr && !value->is_null()) canonical.set(key, *value);
  }
  // G255: a sward field added since version 3 enters the key only away from its default, so a
  // recipe that does not use it keeps the key, and the derived data, it had (flora.md, "Grass
  // sward"). G256's two fields, G261's, G265's, G298's and G248's are written the same way.
  // G248's `card_tile_coverage` is left out when false although G266 made true its default: false
  // builds the bytes the old key named, and true does not, so the key moves with the bytes.
  const auto at_default = [&file](const auto& name) {
    return (name == "sliver" && !file.sward.sliver) ||
           (name == "coarse_crown" && !file.sward.coarse_crown) ||
           (name == "shared_base" && !file.sward.shared_base) ||
           (name == "site_wet" && file.sward.site_wet == 0) ||                // G168
           (name == "coarse_drawn_axis" && !file.sward.coarse_drawn_axis) ||  // G258
           (name == "species_habit" && !file.sward.species_habit) ||
           (name == "species_width" && !file.sward.species_width) ||
           (name == "leaf_floor_mm" && file.sward.leaf_floor_mm == 0) ||  // G298
           (name == "mix" && file.sward.mix.empty()) ||                   // G238
           // G299: the crown pattern's five, each at its default (sward-crowns-grounding.md)
           (name == "crown_pattern" && file.sward.crown_pattern == CrownPattern::lattice) ||
           (name == "crown_inhibition_m" && file.sward.crown_inhibition_m == 0) ||
           (name == "crown_clump_share" && file.sward.crown_clump_share == 0) ||
           (name == "crown_clump_m" && file.sward.crown_clump_m == 0) ||
           (name == "crown_corners" && file.sward.crown_corners == 0) ||
           (name == "caster_leaves" && file.sward.caster_leaves == 0) ||      // G274
           (name == "card_steps" && file.sward.card_steps == 0) ||            // G275
           (name == "leaf_area_record" && !file.sward.leaf_area_record) ||    // G304
           (name == "card_tile_coverage" && !file.sward.card_tile_coverage);  // G248
  };
  if (JsonValue* sward = canonical.find("sward"); sward != nullptr) {
    JsonValue kept = JsonValue::object();
    for (const auto& [name, field] : sward->as_object())
      if (!at_default(name)) kept.set(name, field);
    *sward = std::move(kept);
  }
  if (!file.regeneration && !detail::is_tree_species(file.species) && file.tree.age_years > 0)
    canonical.set("tree", schema::to_json(file.tree));
  // G230: named only when it is asked for, so every other recipe's canonical bytes are the ones it
  // had; and the classes' step only beside it, since nothing else reads it.
  if (file.share_atlases) {
    canonical.set("share_atlases", JsonValue(true));
    canonical.set("atlas_class_step", JsonValue(file.atlas_class_step));
  }
  JsonWriteOptions compact;
  compact.pretty = false;
  return write_json(canonical, compact);
}

u64 fold_foliage_optics(u64 h) noexcept {
  for (const f32 optic :
       {detail::k_leaf_transmission, detail::k_needle_transmission, detail::k_needle_spread})
    h = hash_combine(h, hash_bytes(&optic, sizeof(optic)));
  return h;
}

u64 flora_source_hash(const FloraFile& file) {
  // The hash is the tree's shape, which sharing an atlas leaves alone (G230): the deadwood that
  // kills this tree keys by it.
  if (file.share_atlases) {
    FloraFile shape = file;
    shape.share_atlases = false;
    return flora_source_hash(shape);
  }
  const std::string canonical = canonical_flora_json(file);
  u64 h = hash_bytes(canonical.data(), canonical.size());
  h = hash_combine(h, hash_bytes(file.species.data(), file.species.size()));
  // The foliage optics every part here declares (kit.h, R164), folded into **every** species' key
  // (R164-3, review B2): a leaf's or a needle's optics are in its container's bytes, and five of
  // the species families key on a version of their own rather than `k_flora_version`, so R164's
  // optics left their entries in place to draw as sheets. Folding the numbers themselves, not
  // bumping five versions, moves every key the next time they change without anyone remembering
  // which families carry leaves.
  h = fold_foliage_optics(h);
  if (file.regeneration) return hash_combine(h, k_regeneration_version);
  if (alpine_profile(file.species) != nullptr) return hash_combine(h, k_alpine_version);
  if (shrub_profile(file.species) != nullptr) return hash_combine(h, k_shrub_growth_version);
  if (file.species == k_species_broadleaf || file.species == k_species_birch ||
      (detail::is_tree_species(file.species) && !detail::is_evergreen_species(file.species)))
    return hash_combine(hash_combine(h, k_flora_version), k_branch_taper_version);
  if (file.species == k_species_meadow)
    return hash_combine(hash_combine(h, k_ground_plants_version), k_meadow_plant_version);
  return hash_combine(h, file.species == "sward"   ? k_sward_version
                         : file.species == "roots" ? k_roots_version
                         : (file.species == k_species_fern || file.species == k_species_herb)
                             ? k_ground_plants_version
                             : k_flora_version);
}

u64 flora_build_key(u64 source_hash, const geometry::ClusterLodOptions& lod, u32 page_bytes,
                    const materials::Pack* pack) {
  // No weld: the solver's vertices are shared where they are meant to be and nowhere else.
  return assets::generated_mesh_build_key(source_hash, assets::MeshGeneratorInputs{pack}, lod,
                                          page_bytes);
}

bool solve_flora(const FloraFile& file, assets::MeshData& mesh, Motion& motion,
                 PalmReport* palm_report, TreeReport* tree_report, std::string& error,
                 TreeLevels* levels) {
  if (file.regeneration)
    return solve_regeneration(file.species, *file.regeneration, mesh, motion, tree_report, error,
                              levels);
  if (!detail::maturity_in_range(file.species, file.tree, error)) return false;
  if (levels != nullptr) *levels = TreeLevels{};
  if (alpine_profile(file.species) != nullptr)
    return solve_alpine(file.species, file.alpine, mesh, motion, tree_report, error, levels);
  if (shrub_profile(file.species) != nullptr)
    return solve_shrub_growth(file.species, file.shrub_growth, mesh, motion, tree_report, error,
                              levels);
  if (detail::is_tree_species(file.species))
    return detail::solve_tree(file.species, file.tree, mesh, tree_report, error, motion, levels);
  if (file.tree.age_years > 0) {
    FloraFile resolved;
    detail::GrowthRules rules;
    if (!detail::resolve_legacy_maturity(file, resolved, error, &rules)) return false;
    if (file.species == k_species_broadleaf)
      return detail::solve_broadleaf_rules(resolved.broadleaf, rules, mesh, tree_report, &error,
                                           &motion, levels);
    if (file.species == k_species_conifer)
      return detail::solve_conifer_rules(resolved.conifer, rules, mesh, tree_report, &error,
                                         &motion, levels);
    return solve_flora(resolved, mesh, motion, palm_report, tree_report, error, levels);
  }
  if (file.species == k_species_broadleaf)
    return solve_broadleaf_chain(file.broadleaf, mesh, tree_report, &error, &motion, levels);
  if (file.species == k_species_conifer)
    return solve_conifer_chain(file.conifer, mesh, tree_report, &error, &motion, levels);
  if (file.species == k_species_birch)
    return solve_birch_chain(file.birch, mesh, tree_report, &error, &motion, levels);
  if (file.species == k_species_willow)
    return solve_willow(file.willow, mesh, tree_report, &error, &motion);
  if (file.species == k_species_orchard)
    return solve_orchard(file.orchard, mesh, tree_report, &error, &motion);
  if (file.species == k_species_ancient)
    return solve_ancient_chain(file.ancient, mesh, tree_report, &error, &motion, levels);
  if (file.species == k_species_shrub)
    return solve_shrub(file.shrub, mesh, tree_report, &error, &motion);
  if (file.species == k_species_fern)
    return solve_fern(file.fern, mesh, tree_report, &error, &motion);
  if (file.species == k_species_tuft)
    return solve_tuft(file.tuft, mesh, tree_report, &error, &motion);
  if (file.species == "roots") {
    RootReport report;
    const bool ok = solve_roots(file.roots, mesh, motion, report, error);
    if (tree_report) {
      *tree_report = {};
      tree_report->triangles = tree_report->wood_triangles = report.triangles;
    }
    return ok;
  }
  if (file.species == "sward")
    return solve_sward(file.sward, mesh, tree_report, &error, &motion, levels);
  if (file.species == k_species_herb)
    return solve_herb(file.herb, mesh, tree_report, &error, &motion);
  if (file.species == k_species_meadow)
    return solve_meadow_plant(file.meadow, mesh, tree_report, &error, &motion);
  if (file.species == k_species_date_palm)
    return solve_palm(file.palm, mesh, palm_report, &error, &motion);
  error = "unknown flora species: " + file.species;
  return false;
}

namespace {

// The species' own materials, as the solver made them, in the container's shape.
void append_species_materials(const assets::MeshData& mesh, geometry::ClusterFileData& out) {
  for (const assets::Material& m : mesh.materials) {
    geometry::ClusterFileMaterial material;
    material.base_color = m.base_color;
    material.metallic = m.metallic;
    material.roughness = m.roughness;
    material.base_color_image = m.base_color_image;
    material.normal_image = m.normal_image;
    material.metallic_roughness_image = geometry::encode_optional_image(m.metallic_roughness_image);
    material.occlusion_image = geometry::encode_optional_image(m.occlusion_image);
    material.emissive_image = geometry::encode_optional_image(m.emissive_image);
    material.emissive = m.emissive;
    material.normal_scale = m.normal_scale;
    material.alpha = geometry::alpha_word_with_foliage(  // R164: the part's foliage optics
        geometry::encode_alpha_word(m.alpha_mode, m.double_sided, m.alpha_cutoff), m.transmission,
        m.normal_spread);
    out.materials.push_back(material);
    out.material_sampling.push_back(
        geometry::encode_material_sampling(m.sampling, m.occlusion_strength));
  }
}

// What the bake draws with: `look`, and the decoded images it points into, so one is filled where
// it stands and neither copied nor moved.
struct ChainLook {
  ChainLook() = default;
  ChainLook(const ChainLook&) = delete;
  ChainLook& operator=(const ChainLook&) = delete;
  BakeLook look;
  image::Image images[2];
  image::Image normals[2];
  image::Image roughnesses[2];
  bool filled = false;
};

// Fills it from the solver's materials and the images `out`'s first two name, read through `hosts`.
bool fill_chain_look(const assets::MeshData& mesh, const geometry::ClusterFileData& out, bool sward,
                     const assets::MeshGeneratorHosts* hosts, ChainLook& chain_look,
                     std::string& error) {
  BakeLook& look = chain_look.look;
  image::Image(&images)[2] = chain_look.images;
  image::Image(&normals)[2] = chain_look.normals;
  image::Image(&roughnesses)[2] = chain_look.roughnesses;
  look.bark = mesh.materials[0].base_color;
  look.leaf = mesh.materials.size() > 1 ? mesh.materials[1].base_color : look.leaf;
  if (sward) look.leaf = mesh.materials[0].base_color;
  if (hosts != nullptr && hosts->read_image != nullptr && out.materials.size() > 1) {
    for (u32 material = 0; material < 2; ++material) {
      const i32 slot = out.materials[material].base_color_image;
      if (slot >= 0 && static_cast<u32>(slot) < out.image_paths.size() &&
          !out.image_paths[slot].empty()) {
        Vector<u8> bytes;
        if (!hosts->read_image(hosts->context, out.image_paths[slot], bytes, error) ||
            !image::decode_image(bytes, images[material], 4, &error))
          return false;
        if (material == 1) {
          look.leaf_image = &images[1];
          look.leaf = out.materials[1].base_color;
        } else {
          look.bark_image = &images[0];
          look.bark = out.materials[0].base_color;
          geometry::TextureSlotSampling slots[geometry::k_material_slots];
          f32 occlusion = 0;
          geometry::decode_material_sampling(out.material_sampling[0], slots, occlusion);
          look.bark_scale = slots[geometry::k_slot_base_color].transform.scale;
        }
      }
    }
  }
  // The rest of the pack (G93): each material's normal map and metallic-roughness image, read the
  // way the base colour is, so the far cards bend the shading normal and vary the roughness as the
  // near leaves do. A material with no image keeps the faces' normals and the solver's scalar.
  look.leaf_roughness =
      mesh.materials.size() > 1 ? mesh.materials[1].roughness : look.leaf_roughness;
  look.bark_roughness = mesh.materials[0].roughness;
  if (hosts != nullptr && hosts->read_image != nullptr && out.materials.size() > 1) {
    for (u32 material = 0; material < 2; ++material) {
      geometry::TextureSlotSampling slots[geometry::k_material_slots];
      f32 occlusion = 0;
      geometry::decode_material_sampling(out.material_sampling[material], slots, occlusion);
      const geometry::ClusterFileMaterial& source = out.materials[material];
      const i32 slot_of[2] = {source.normal_image,
                              geometry::decode_optional_image(source.metallic_roughness_image)};
      for (u32 kind = 0; kind < 2; ++kind) {
        const i32 slot = slot_of[kind];
        if (slot < 0 || static_cast<u32>(slot) >= out.image_paths.size() ||
            out.image_paths[slot].empty())
          continue;
        image::Image& into = kind == 0 ? normals[material] : roughnesses[material];
        Vector<u8> bytes;
        if (!hosts->read_image(hosts->context, out.image_paths[slot], bytes, error) ||
            !image::decode_image(bytes, into, 4, &error))
          return false;
        const Vec2 scale =
            slots[kind == 0 ? geometry::k_slot_normal : geometry::k_slot_metallic_roughness]
                .transform.scale;
        if (kind == 0) {
          (material == 1 ? look.leaf_normal_image : look.bark_normal_image) = &into;
          (material == 1 ? look.leaf_normal_scale : look.bark_normal_scale) = source.normal_scale;
          if (material == 0) look.bark_normal_uv_scale = scale;
        } else {
          (material == 1 ? look.leaf_roughness_image : look.bark_roughness_image) = &into;
          // The image is the roughness and the material's factor multiplies it (glTF).
          (material == 1 ? look.leaf_roughness : look.bark_roughness) = source.roughness;
          if (material == 0) look.bark_roughness_uv_scale = scale;
        }
      }
    }
  }
  // A pack's leaf card is cut to the leaf (its image's alpha), so the far card is too.
  look.leaf_outline =
      out.materials.size() > 1 && geometry::alpha_word_mode(out.materials[1].alpha) != 0u;
  if (look.leaf_outline) look.leaf_cutoff = geometry::alpha_word_cutoff(out.materials[1].alpha);
  chain_look.filled = true;
  return true;
}

// Bakes every level of the chain and appends what draws it: per level a colour and a normal atlas
// (and, where the pack gave the leaf or the bark a roughness image, a metallic-roughness atlas)
// embedded in the container as PNG (sections 21 and 22; the texture step builds them like any
// embedded image) and a material — white, masked at one half, two-sided, the atlas's colour and
// tangent-space normal — at `mesh.materials.size() + k`, the index the clusters were given. A level
// `shared` holds an atlas for takes that one, unbaked (G230); empty, every level bakes its own.
bool bake_chain(const assets::MeshData& mesh, const TreeLevels& chain, const BakeLook& look,
                Vector<SharedLevel>& shared, geometry::ClusterFileData& out, Vector<f32>& coverage,
                std::string& error) {
  const bool sward = out.generator_kind == "sward";
  if (out.images.size() < out.image_paths.size()) out.images.resize(out.image_paths.size());
  for (const TreeLevel& level : chain.levels) {
    if (sward && level.jobs.empty()) {
      // Geometric coarse ribbons retain the blade material. No fictitious baked image or
      // impostor record for this level; section 38 describes only actual clump cards.
      out.materials.push_back(out.materials[0]);
      out.material_sampling.push_back(out.material_sampling[0]);
      // G236: a geometric rung is a change of shape, not of coverage, so the cut's foliage term
      // must not hand the blades to it before its geometric error allows. Its coverage error is
      // that error times the foliage threshold's default over the geometric one's (5 px over
      // 1 px; 0.0599976 m for the default patch's 12 mm once rounded to the word's half float).
      // The switch is where d - r = e P min(1 / lod_px, 5 / foliage_px), so it is the geometric
      // test's while `renderer.lod.foliage_px` is at most five times `lod_px` (a frame's `lod_px`
      // and the view and shadow scales keep the ratio); a coarser foliage setting brings it nearer
      // (10 px: half the distance), which a coarser foliage setting should. Until
      // this date it was the error itself, judged at 5 px: the coarse ribbons replaced the blades
      // five times nearer than their error said, 2.5 m from the eye at 1080p and 5 m at 4K,
      // redrawing half the patch's pixels in a ring in front of the walker (grass-sward.md,
      // "The steps between the sward's levels (G236)").
      coverage.push_back(level.error * geometry::k_default_foliage_px);
      continue;
    }
    BakedAtlas atlas;
    // The bake and the coverage error ("The coverage bake"): the feature the level stands in for,
    // times what it changes at the pixel, kept rising so the cut's foliage term is monotonic along
    // every path. A coverage-kept level (a conifer's, G120) is fitted to draw as much as the
    // geometry does first (`bake_matched`).
    const u32 k = static_cast<u32>(&level - chain.levels.data());
    f32 difference = 0.0f;
    if (k < shared.size() && shared[k].used) {
      atlas = std::move(shared[k].atlas);
      difference = shared[k].difference;
    } else {
      TreeLevel fitted = level;
      difference = bake_matched(mesh, chain, fitted, look, atlas);
    }
    f32 level_coverage = level.feature_m * difference;
    // A shrub's star waits for its stems (G123; `TreeLevel::coverage_floor_m`).
    if (level_coverage < level.coverage_floor_m) level_coverage = level.coverage_floor_m;
    const f32 below = coverage.empty() ? 0.0f : coverage.back();
    if (!(level_coverage > below))
      level_coverage = below > 0.0f ? below * (1.0f + 1.0f / 512.0f) : 1e-4f;
    coverage.push_back(level_coverage);
    const i32 colour_image = static_cast<i32>(out.image_paths.size());
    // A third image — glTF's metallic-roughness packing — only where the pack gave the bake a
    // roughness image to carry (G93); otherwise the level is the colour and the normal it was.
    const bool has_roughness = !atlas.roughness.empty();
    const Vector<u8>* embedded[3] = {&atlas.colour, &atlas.normal, &atlas.roughness};
    for (u32 which = 0; which < (has_roughness ? 3u : 2u); ++which) {
      const Vector<u8>* pixels = embedded[which];
      geometry::ClusterImage image;
      image.mime_type = "image/png";
      if (!image::encode_png(atlas.width, atlas.height, 4, *pixels, image.bytes)) {
        error = "the tree's impostor atlas did not encode";
        return false;
      }
      out.image_paths.push_back(std::string());
      out.images.push_back(std::move(image));
    }
    assets::Material m;
    m.name = level.kind == ImpostorKind::tree ? "impostor" : "branch_cards";
    m.base_color = Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    m.roughness = sward ? mesh.materials[0].roughness
                        : (mesh.materials.size() > 1 ? mesh.materials[1].roughness : 0.6f);
    m.metallic = 0.0f;
    m.double_sided = true;
    m.alpha_mode = assets::k_alpha_mask;
    m.alpha_cutoff = level.alpha_cutoff;
    // The foliage's optics (R164; flora.md, "Foliage optics"), so a crown takes the light behind
    // its cards the same way on either side of the change of form.
    if (const u32 foliage = sward ? 0u : 1u; mesh.materials.size() > foliage) {
      m.transmission = mesh.materials[foliage].transmission;
      m.normal_spread = mesh.materials[foliage].normal_spread;
    }
    geometry::ClusterFileMaterial material;
    material.base_color = m.base_color;
    material.metallic = m.metallic;
    material.roughness = m.roughness;
    material.base_color_image = colour_image;
    material.normal_image = colour_image + 1;
    material.metallic_roughness_image =
        geometry::encode_optional_image(has_roughness ? colour_image + 2 : -1);
    if (has_roughness) {
      // The baked G is the roughness itself (the near material's factor already applied), so the
      // level's factor is one and its metallic zero.
      material.roughness = 1.0f;
      material.metallic = 0.0f;
    }
    material.occlusion_image = geometry::encode_optional_image(-1);
    material.emissive_image = geometry::encode_optional_image(-1);
    material.emissive = m.emissive;
    material.normal_scale = 1.0f;
    // A far level keeps its part's foliage optics (R164), so a crown does not change how it takes
    // light behind it where its form changes.
    material.alpha = geometry::alpha_word_with_foliage(
        geometry::encode_alpha_word(m.alpha_mode, m.double_sided, m.alpha_cutoff), m.transmission,
        m.normal_spread);
    out.materials.push_back(material);
    out.material_sampling.push_back(
        geometry::encode_material_sampling(m.sampling, m.occlusion_strength));
    out.impostors.push_back(geometry::ClusterFileImpostor{
        static_cast<u32>(level.kind), level.merge, out.materials.size() - 1, level.groups,
        level.tile_px, level.columns, level.rows, level.error, level.parallax_m, level.texel_m,
        level_coverage, difference});
  }
  texture::fill_cluster_texture_records(out);
  return true;
}

}  // namespace

DetailTier flora_detail_tier(const FloraFile& file) {
  if (file.regeneration) return DetailTier::essential;
  if (alpine_profile(file.species) != nullptr) return file.alpine.detail_tier;
  if (shrub_profile(file.species) != nullptr) return file.shrub_growth.detail_tier;
  // The trees carry no field (it would move every tree's canonical parameters, and with them its
  // pinned source hash and cache key, for a value that cannot differ): a tree collides by its
  // trunk, so it is essential. The understory's species say theirs.
  if (file.species == k_species_shrub) return file.shrub.detail_tier;
  if (file.species == k_species_fern) return file.fern.detail_tier;
  if (file.species == k_species_tuft) return file.tuft.detail_tier;
  if (file.species == "sward") return file.sward.detail_tier;
  if (file.species == "roots") return DetailTier::standard;
  if (file.species == k_species_herb) return file.herb.detail_tier;
  if (file.species == k_species_meadow) return file.meadow.herb.detail_tier;
  return DetailTier::essential;
}

bool flora_collides(const FloraFile& file) {
  if (file.regeneration) return regeneration_collides(file.species, *file.regeneration);
  if (alpine_profile(file.species) != nullptr) return false;
  if (shrub_profile(file.species) != nullptr)
    return shrub_growth_collides(file.species, file.shrub_growth);
  if (file.species == "sward" || file.species == "roots") return false;
  if (file.species == k_species_shrub) return shrub_collides(file.shrub);
  return !(file.species == k_species_fern || file.species == k_species_tuft ||
           file.species == k_species_herb || file.species == k_species_meadow);
}

bool build_flora_container(const FloraFile& file, const geometry::ClusterLodOptions& lod,
                           u32 page_bytes, geometry::ClusterFileData& out, PalmReport* report,
                           std::string& error, const materials::Pack* pack, TreeReport* tree_report,
                           const assets::MeshGeneratorHosts* hosts) {
  out = geometry::ClusterFileData{};
  if (file.regeneration && !regeneration_in_range(file.species, *file.regeneration, error))
    return false;
  assets::MeshData mesh;
  Motion motion;
  TreeLevels chain;
  RootReport root_report;
  TreeReport local_report;
  if (tree_report == nullptr) tree_report = &local_report;
  Vector<geometry::ClusterFileSwardVertex> sward_attributes;
  if (file.species == "sward") {
    if (file.materials.has_value()) {
      error = "sward v1 does not accept external material sets";
      return false;
    }
    if (!solve_sward(file.sward, mesh, tree_report, &error, &motion, &chain, &sward_attributes))
      return false;
    out.generator_kind = "sward";
    // G304: the drawn blades' leaf area against the canopy of the form the recipe draws, which are
    // the two numbers the ground's bake dims its floor by (`bake_sward_ground_over`).
    if (file.sward.leaf_area_record) {
      out.leaf_area = geometry::make_leaf_area(
          static_cast<f64>(tree_report->leaf_area_index),
          sward_default_floor(sward_recipe_form(file.sward)).canopy_lai);  // section 59
    }
  } else if (file.species == "roots") {
    if (!solve_roots(file.roots, mesh, motion, root_report, error)) return false;
    if (mesh.indices.empty()) {
      error =
          "roots: no exposed geometry; omit the roots placement (disabled, small or constrained "
          "site)";
      return false;
    }
    if (tree_report) {
      *tree_report = {};
      tree_report->triangles = tree_report->wood_triangles = root_report.triangles;
    }
  } else if (!solve_flora(file, mesh, motion, report, tree_report, error, &chain))
    return false;
  // G230 (flora.md, "Atlases shared by a size class"): before the DAG, since a shared star's planes
  // move to where the class's stand. The bake's look is taken here from the same materials the
  // container is given below.
  ChainLook chain_look;
  Vector<SharedLevel> shared_atlases;
  if (shares_atlases(file) && !chain.levels.empty()) {
    geometry::ClusterFileData sampled;
    append_species_materials(mesh, sampled);
    apply_flora_materials(file, pack, sampled);
    if (!fill_chain_look(mesh, sampled, false, hosts, chain_look, error)) return false;
    if (!share_atlases(file, chain_look.look, motion, mesh, chain, shared_atlases, tree_report,
                       error))
      return false;
  }
  // The impostor chain (impostor.h, flora.md "The impostor chain"): the leaves' primitive takes the
  // levels above its finest, every other primitive hands over to the whole-tree impostor where it
  // stands, and every level's view is baked from the finest geometry.
  const bool has_chain = !chain.levels.empty();
  const bool has_tree = has_chain && chain.levels.back().kind == ImpostorKind::tree;
  const f32 tree_error = has_tree ? chain.levels.back().error : 0.0f;
  // The key takes the images `far_bake` says are baked (G321), so the bake is held to the same
  // answer: levels it does not expect are refused, never cached under a key their images cannot
  // move, and a recipe it says samples none is given no host to read one through.
  const FarBake baked = far_bake(file);
  if (has_chain && !baked.on) {
    error = "the solver of \"" + file.species +
            "\" made far levels that far_bake (flora.cpp) does not expect, so their images would "
            "not be in the container's key";
    return false;
  }
  if (!baked.images) hosts = nullptr;
  Vector<geometry::ClusterLodLevel> leaf_levels;
  for (const TreeLevel& level : chain.levels)
    leaf_levels.push_back(geometry::ClusterLodLevel{level.indices, level.error});
  const geometry::ClusterLodLevel handover[] = {{{}, tree_error}};
  // One DAG per primitive, each with its material's cone setting: the trunk is one-sided and keeps
  // its cones, a frond is seen from both faces and has none (flora.md, "Why leaflets are geometry
  // and the crown is two-sided").
  const geometry::AttributeSource attributes = assets::attribute_source(mesh);
  Vector<geometry::ClusterLodMesh> parts;
  Vector<u32> part_material;
  Vector<u32> part_first_authored;  // the part's first DAG level that is an authored one
  u32 leaf_part = ~0u;              // the part the chain's leaves are
  u32 leaf_material = 0;            // G274: their material, which a caster rung's part takes
  for (const assets::Primitive& primitive : mesh.primitives) {
    geometry::ClusterLodOptions options = lod;
    options.normal_cones = !mesh.materials[static_cast<u32>(primitive.material)].double_sided;
    const std::span<const u32> range(mesh.indices.data() + primitive.first_index,
                                     primitive.index_count);
    const bool leaves = has_chain && primitive.first_index == chain.leaf_first_index;
    std::span<const geometry::ClusterLodLevel> levels;
    if (leaves) {
      levels = std::span<const geometry::ClusterLodLevel>(leaf_levels.data(), leaf_levels.size());
    } else if (has_tree) {
      levels = handover;
    }
    geometry::ClusterLodMesh part;
    std::string part_error;
    // The leaves with the chain nest (R91, "The impostor chain"): every leaf in its sub-tree's
    // card, every card in the next level's, the last in the star, so each card switches on its own
    // sub-tree's sphere and the far side of a crown is cards while the near side is leaves.
    const bool nested = leaves && chain.leaf_element.size() * 3u == primitive.index_count;
    if (leaves) {
      leaf_part = parts.size();
      leaf_material = static_cast<u32>(primitive.material);
    }
    bool built = false;
    if (file.species == "roots") {
      // Preserve every terrain station at both rungs; generic decimation can bridge a hollow.
      const geometry::ClusterLodHierarchyLevel root_level{root_report.coarse_indices,
                                                          root_report.coarse_element,
                                                          {},
                                                          root_report.elements,
                                                          std::max(.0001f, root_report.lod_error)};
      built = geometry::build_cluster_lod_hierarchy(mesh.positions, range, root_report.fine_element,
                                                    {&root_level, 1}, options, part, &part_error,
                                                    attributes);
    } else if (file.species == k_species_fern && file.fern.arching) {
      const detail::FernLod fern = detail::fern_lod(mesh, range, tree_report->cards_per_side);
      const geometry::ClusterLodHierarchyLevel level{
          fern.indices, fern.coarse_element, {}, fern.elements, fern.error};
      built = geometry::build_cluster_lod_hierarchy(mesh.positions, range, fern.fine_element,
                                                    {&level, 1}, options, part, &part_error,
                                                    attributes);
    } else if (nested) {
      Vector<geometry::ClusterLodHierarchyLevel> nest;
      for (const TreeLevel& level : chain.levels)
        nest.push_back(geometry::ClusterLodHierarchyLevel{level.indices, level.element_of_triangle,
                                                          level.parent_of_element, level.elements,
                                                          level.error});
      built = geometry::build_cluster_lod_hierarchy(mesh.positions, range, chain.leaf_element, nest,
                                                    options, part, &part_error, attributes);
    } else {
      built = geometry::build_cluster_lod_levels(mesh.positions, range, levels, options, part,
                                                 &part_error, attributes);
    }
    if (!built) {
      error = "the cluster build refused the tree's " +
              mesh.materials[static_cast<u32>(primitive.material)].name + ": " + part_error;
      return false;
    }
    part_first_authored.push_back(
        leaves ? part.level_cluster_counts.size() - static_cast<u32>(leaf_levels.size()) : ~0u);
    parts.push_back(std::move(part));
    part_material.push_back(static_cast<u32>(primitive.material));
  }
  // G274 (flora.md, "The near sward's caster rung"): the rung no picture draws is a part of its
  // own, its clusters built at one level with nothing simplified (`finest_only`), then marked as a
  // caster rung's (geometry's `make_caster_rung`: its own error, the cards' negated as its
  // parent's), and drawn, where a light meets it, in the leaves' material. A mesh with none builds
  // what it did.
  if (!chain.caster_indices.empty()) {
    geometry::ClusterLodOptions options = lod;
    options.normal_cones = !mesh.materials[leaf_material].double_sided;
    options.finest_only = true;
    geometry::ClusterLodMesh part;
    std::string part_error;
    if (!geometry::build_cluster_lod(mesh.positions, chain.caster_indices, options, part,
                                     &part_error, attributes) ||
        !geometry::make_caster_rung(part, chain.caster_error, chain.caster_parent_error,
                                    &part_error)) {
      error = "the cluster build refused the sward's caster rung: " + part_error;
      return false;
    }
    part_first_authored.push_back(~0u);
    parts.push_back(std::move(part));
    part_material.push_back(leaf_material);
  }
  if (has_tree) {
    // The one transition the parts share is the star's: the bark's hand-over and the impostor's own
    // switch carry one sphere, so they are the same test (every card below it keeps its own).
    const f32 from = tree_error;
    Vec4 shared{};
    for (u32 p = 0; p < parts.size(); ++p)
      shared = geometry::authored_lod_sphere(parts[p], from, shared);
    for (u32 p = 0; p < parts.size(); ++p) {
      std::string widen_error;
      if (!geometry::widen_lod_spheres(parts[p], from, shared, &widen_error)) {
        error = "the tree's impostor chain: " + widen_error;
        return false;
      }
    }
  }
  Vector<u32> part_of_cluster;
  std::string merge_error;
  if (!geometry::merge_cluster_lod(parts, out.mesh, &part_of_cluster, &merge_error)) {
    error = "the tree's parts did not merge: " + merge_error;
    return false;
  }
  // An authored level's clusters draw with that level's material, which follows the species' own.
  if (has_chain) {
    for (u32 c = 0; c < part_of_cluster.size(); ++c) {
      const u32 part = part_of_cluster[c];
      const u32 level = out.mesh.lod[c].level;
      if (part_first_authored[part] != ~0u && level >= part_first_authored[part])
        part_of_cluster[c] = parts.size() + level - part_first_authored[part];
    }
    for (u32 k = 0; k < chain.levels.size(); ++k)
      part_material.push_back(mesh.materials.size() + k);
  }
  if (page_bytes > 0) {
    Vector<u32> source_of_cluster;
    geometry::ClusterPagesOptions page_options;
    page_options.page_bytes = page_bytes;
    std::string page_error;
    if (!geometry::build_cluster_pages(out.mesh, page_options, out.pages, &page_error,
                                       &source_of_cluster)) {
      error = "the tree's pages were not laid out: " + page_error;
      return false;
    }
    geometry::permute_cluster_array(source_of_cluster, part_of_cluster);
  }
  // The motion contract, per cluster vertex through the vertex each was built from — after the
  // page layout, which reorders the vertices with their clusters.
  if (!motion_records(motion, out.mesh, out.motion_vertices)) {
    error = "the tree's motion attributes do not cover its vertices";
    return false;
  }
  out.motion_parts = std::move(motion.parts);
  out.structural_parts = std::move(motion.structure);  // section 37, where the species emits it
  out.seat = motion.seat;  // section 42, for a tree whose stem stands on the ground (G201)
  if (!sward_attributes.empty()) {
    // One a solver vertex. Every part is built over the solver's whole vertex array (G274's caster
    // rung is a second part), and the merge shifts a part's sources by the parts before it, so the
    // solver's vertex is the source modulo that count, as `motion_records` reads it.
    if (sward_attributes.size() != mesh.positions.size()) {
      error = "sward attributes do not cover cluster source vertices";
      return false;
    }
    for (u32 source : out.mesh.mesh.vertex_source)
      out.sward_vertices.push_back(sward_attributes[source % sward_attributes.size()]);
  }
  out.cluster_material.reserve(part_of_cluster.size());
  for (const u32 part : part_of_cluster)
    out.cluster_material.push_back(part_material[part]);
  append_species_materials(mesh, out);
  apply_flora_materials(file, pack, out);
  Vector<f32> coverage;
  if (has_chain) {
    if (!chain_look.filled &&
        !fill_chain_look(mesh, out, out.generator_kind == "sward", hosts, chain_look, error))
      return false;
    if (!bake_chain(mesh, chain, chain_look.look, shared_atlases, out, coverage, error))
      return false;
  }
  // G248 (flora.md, "Grass sward (G90)"; texture.md, "An atlas of tiles"): a sward that asks for
  // its cards' coverage held tile by tile has its card atlas's colour built with the card tile as
  // the coverage tile, which moves that one record's options and key. Off, every record is the
  // one `fill_cluster_texture_records` wrote, byte for byte.
  if (has_chain && file.species == "sward" && file.sward.card_tile_coverage) {
    for (const geometry::ClusterFileImpostor& impostor : out.impostors) {
      if (impostor.material >= out.materials.size()) continue;
      const i32 image = out.materials[impostor.material].base_color_image;
      if (image < 0 || static_cast<u32>(image) >= out.textures.size()) continue;
      geometry::ClusterFileTexture& record = out.textures[static_cast<u32>(image)];
      texture::TextureBuildOptions options;
      if (record.source_hash == 0 || !texture::unpack_texture_options(record.options, options) ||
          options.alpha_cutoff == 0) {
        continue;
      }
      options.coverage_tile = impostor.tile_px;
      record.options = texture::pack_texture_options(options);
      record.key = texture::texture_cache_key(record.source_hash, options);
    }
  }
  // Section 39 (geometry.md, "Two errors"): each cluster's own and parent coverage error. An
  // authored level's are its own and the next level's; the leaves' parent is the first level's; the
  // bark's transitions all take the star's, which its hand-over meets, so both errors rise along
  // every path of every part.
  if (has_chain && coverage.size() == chain.levels.size()) {
    const f32 none = 1.0e30f;
    out.lod_coverage.reserve(part_of_cluster.size());
    for (u32 c = 0; c < part_of_cluster.size(); ++c) {
      const u32 q = part_of_cluster[c];
      const geometry::ClusterLodDesc& record = out.mesh.lod[c];
      f32 own = none, parent = none;
      if (q >= parts.size()) {
        const u32 k = q - parts.size();
        own = coverage[k];
        parent = k + 1 < coverage.size() ? coverage[k + 1] : none;
      } else if (q == leaf_part) {
        own = record.own_error == 0.0f ? 0.0f : coverage.front();
        parent = coverage.front();
      } else if (has_tree) {
        own = coverage.back();
        parent = coverage.back();
      }
      out.lod_coverage.push_back(geometry::pack_lod_coverage(own, parent));
    }
  }
  // After the bake, which cuts a leaf to its outline only where a pack's image does. With the
  // chain, the finest leaves are alpha-tested even with no pack's image to cut them (a mask
  // of the factor alone keeps every pixel): the cross-fade into the first cards is a screen door
  // through the masked variants' discard on both sides (renderer.md, "The cross-fade"), and an
  // opaque side could only switch whole.
  if (has_chain && out.materials.size() > 1 &&
      geometry::alpha_word_mode(out.materials[1].alpha) == assets::k_alpha_opaque) {
    const u32 was = out.materials[1].alpha;
    out.materials[1].alpha = geometry::alpha_word_with_foliage(
        geometry::encode_alpha_word(assets::k_alpha_mask, geometry::alpha_word_double_sided(was),
                                    0.5f),
        geometry::alpha_word_transmit(was), geometry::alpha_word_spread(was));
  }
  if (file.species == "sward") {
    out.materials[0].alpha = geometry::encode_alpha_word(assets::k_alpha_mask, true, .5f);
  }
  if (!flora_source_hash_with(file, assets::MeshGeneratorInputs{pack, hosts}, out.source_hash,
                              error))
    return false;
  out.build_key = flora_build_key(out.source_hash, lod, page_bytes, pack);
  out.generator = "flora";
  out.generator_kind = file.species;
  out.generator_params = canonical_flora_json(file);
  return true;
}

namespace {

// ---- the mesh generator "flora" (assets/mesh_generator.h)
// ------------------------------------------

std::string_view text_of(std::span<const u8> bytes) {
  return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

bool generator_source_hash(std::span<const u8> bytes, u64& out, std::string& error) {
  FloraFile file;
  if (!read_flora_file(text_of(bytes), file, error)) return false;
  out = container_hash(file);
  return true;
}

bool generator_build(std::span<const u8> bytes, const assets::MeshGeneratorInputs& inputs,
                     const geometry::ClusterLodOptions& lod, u32 page_bytes,
                     geometry::ClusterFileData& out, std::string& error) {
  FloraFile file;
  if (!read_flora_file(text_of(bytes), file, error)) return false;
  return build_flora_container(file, lod, page_bytes, out, nullptr, error, inputs.materials,
                               nullptr, inputs.hosts);
}

bool generator_source_hash_with(std::span<const u8> bytes,
                                const assets::MeshGeneratorInputs& inputs, u64& out,
                                std::string& error) {
  FloraFile file;
  return read_flora_file(text_of(bytes), file, error) &&
         flora_source_hash_with(file, inputs, out, error);
}

// R240: a species' foliage is a part of its `parts_of` list that the kit's table of parts that
// transmit names (kit.h, `k_part_optics`): the solvers build every such part two-sided whether or
// not the crown holds a leaf, and the part carries the optics into the container. The roots' one
// bark, the sward's and the tuft's blades carry none; the date palm's frond is the table's stated
// exception (its solver's own materials, palm.cpp). A recipe's `materials` block cannot add optics
// (flora.schema's `MaterialSet` has no field for them); a pack's role can, which the early compile
// reads beside this word. A file the solver refuses declares nothing: its load fails.
bool generator_foliage(const JsonValue& root) {
  FloraFile file;
  std::string error;
  if (!read_flora_value(root, file, error) || file.species == k_species_date_palm) return false;
  for (const PartRole& part : parts_of(file.species))
    if (detail::part_optics(part.part) != nullptr) return true;
  return false;
}

// R396: every role a flora file's build may look up (`apply_flora_materials`): `<prefix>/<part>`
// for a part of some species' list, or an evergreen juvenile's needles. Read without the file, so
// it is any species' part under any prefix; a pack's other roles (a rock's, a plaster's) never
// reach a tree, and the early compile leaves their stochastic sampling out of a scene of trees.
bool generator_takes_role(std::string_view role) {
  const usize slash = role.find('/');
  if (slash == std::string_view::npos) return false;
  const std::string_view part = role.substr(slash + 1);
  if (part == "juvenile_needle") return true;
  const std::span<const PartRole> lists[] = {k_palm_parts, k_conifer_parts, k_tree_parts,
                                             k_fern_parts, k_tuft_parts,    k_herb_parts};
  for (const std::span<const PartRole> parts : lists) {
    for (const PartRole& candidate : parts) {
      if (part == candidate.part) return true;
    }
  }
  return false;
}

constexpr assets::MeshGeneratorDesc k_flora_generator{
    .name = "flora",
    .source_hash = generator_source_hash,
    .build = generator_build,
    .source_hash_with = generator_source_hash_with,
    // A flora recipe names no host: its hash and its build take the pack's sets and their images
    // (`read_image`, `hash_image`) and never ask for a mesh to grow over, so the class read at a
    // load reads none of a forest's thousands of trees (C72).
    .names_hosts = false,
    .foliage = generator_foliage,
    .takes_role = generator_takes_role,
};
const assets::MeshGeneratorRegistrar k_flora_registrar{k_flora_generator};

}  // namespace

}  // namespace engine::flora
