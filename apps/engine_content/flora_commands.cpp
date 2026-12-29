// engine-content flora (content_commands.h; docs/subsystems/flora.md, "The build"): a flora file —
// a species and its parameters — solved and built into a `.clusters` container through the
// derived-data cache, keyed by the canonical parameters, the species and the solver's version, so
// a palm is built once per parameter set and the renderer's scene reader finds what this wrote.
// Present when this build has the flora capability; refused with a sentence otherwise.
#include "content_commands.h"

#include <core/base/types.h>
#include <core/hash/hash.h>
#include <core/json/json.h>

#include <cstdio>
#include <string>
#include <string_view>

#if ENGINE_CONTENT_FLORA
#include <core/platform/process.h>
#include <core/time/time.h>
#include <domain/content_build/content_build.h>
#include <domain/content_build/generator_hosts.h>
#include <domain/flora/alpine.h>
#include <domain/flora/flora.h>
#include <domain/flora/roots.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/materials/materials.h>
#include <domain/texture/material_textures.h>
#include <domain/texture/texture_build.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <filesystem>
#endif

namespace engine::content {

namespace {

constexpr int k_exit_ok = 0;
constexpr int k_exit_error = 1;
constexpr int k_exit_usage = 2;

const char* k_flora_usage =
    "usage: engine-content flora <params.flora.json> <out.clusters> [options]\n"
    "       engine-content flora <params.flora.json> --cache [options]\n"
    "  solve a flora file (engine.flora.FloraFile: a species and its parameters) and build the\n"
    "  mesh into a cluster container, keyed by the canonical parameters, the species and the\n"
    "  solver's version; an output that already records that key is not built again\n"
    "      --cache        write <ddc>/clusters/<key>.clusters instead of a named output: the\n"
    "                     entry engine-view --mesh and a scene's mesh table read\n"
    "      --ddc <dir>    the cache root (default: <repo>/ddc, found beside AGENTS.md); implies\n"
    "                     --cache when no output is named\n"
    "      --force        build even when the output is already the answer\n"
    "      --root-tree <tree.flora.json>  fit a roots recipe to the solved trunk before cooking\n"
    "      --sward-assets <dir>  bake ground PBR and a 20 m distance form beside a sward recipe;\n"
    "                     directory must be outside a checkout (contains no ancestor AGENTS.md);\n"
    "                     a recipe's card_steps adds that many thinner cards, distance-sNN\n"
    "      --sward-form <form>  the floor the ground is composed over: tall_sod, tall_tussock,\n"
    "                     short_sod or short_tussock (default: the recipe's own form)\n"
    "      --materials <dir>  the material pack a part with no set of its own takes its role's\n"
    "                     default from (default: <repo>/content/materials, found beside "
    "AGENTS.md)\n"
    "      --no-materials no pack: every part with no set of its own draws its flat colour\n"
    "  with a derived-data root (--cache or --ddc), the images the parts sample are built into\n"
    "  <ddc>/textures beside the container, as `build --cache` builds a glTF's\n";

[[maybe_unused]] int usage(const char* message) {
  if (message != nullptr) std::fprintf(stderr, "engine-content flora: %s\n", message);
  std::fputs(k_flora_usage, stderr);
  return k_exit_usage;
}

[[maybe_unused]] int failed(const std::string& message) {
  std::fprintf(stderr, "engine-content flora: %s\n", message.c_str());
  return k_exit_error;
}

#if ENGINE_CONTENT_FLORA
void print_json(const JsonValue& value) {
  std::string text = write_json(value, JsonWriteOptions{.pretty = false});
  text.push_back('\n');
  std::fwrite(text.data(), 1, text.size(), stdout);
}

// The four forms a bake can be told (`--sward-form`), in the schema's order after `any`.
constexpr const char* form_names[] = {"any", "tall_sod", "tall_tussock", "short_sod",
                                      "short_tussock"};

bool sward_assets(const flora::FloraFile& file, const geometry::ClusterFileData& data,
                  const std::string& directory, const materials::Pack* pack,
                  const std::string& form_name, const geometry::ClusterLodOptions& lod,
                  std::string& error) {
  flora::SwardForm named_form = flora::SwardForm::any;
  for (u32 f = 1; f < 5; ++f)
    if (form_name == form_names[f]) named_form = static_cast<flora::SwardForm>(f);
  if (!form_name.empty() && named_form == flora::SwardForm::any) {
    error = "--sward-form names tall_sod, tall_tussock, short_sod or short_tussock";
    return false;
  }
  if (file.species != "sward") {
    error = "--sward-assets needs species sward";
    return false;
  }
  const auto target = std::filesystem::absolute(directory).lexically_normal();
  for (auto ancestor = target; !ancestor.empty(); ancestor = ancestor.parent_path()) {
    if (std::filesystem::exists(ancestor / "AGENTS.md")) {
      error = "sward generated assets must be outside a checkout";
      return false;
    }
    if (ancestor == ancestor.parent_path()) break;
  }
  if (io::make_directories(target.generic_string()) != io::Status::Ok) {
    error = "cannot create sward assets directory";
    return false;
  }
  const auto path = [&](const char* name) { return (target / name).generic_string(); };
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels chain;
  flora::TreeReport report;
  Vector<geometry::ClusterFileSwardVertex> attributes;  // the card's steps read them (G275)
  if (!flora::solve_sward(file.sward, mesh, &report, &error, &motion, &chain,
                          file.sward.card_steps != 0 ? &attributes : nullptr))
    return false;
  // G141 (flora.md, "The ground under the sward"): the top view composed over the form's floor —
  // a pack's `ground/thatch`, `ground/moss` and `ground/soil` roles where the pack has them, the
  // stated procedural floor where it does not — at the floor's roughness between blades.
  const flora::SwardForm floor_form =
      form_name.empty() ? flora::sward_recipe_form(file.sward) : named_form;
  // G168: the floor and the standing dead of the recipe's own wetness.
  const f64 site_wet = static_cast<f64>(file.sward.site_wet);
  flora::SwardFloor floor_parts = flora::sward_default_floor(floor_form, site_wet);
  floor_parts.seed = file.sward.seed ^ (static_cast<u64>(file.sward.variant) << 48);
  image::Image role_images[6];
  const char* role_names[3] = {"ground/thatch", "ground/moss", "ground/soil"};
  flora::SwardFloorPart* parts[3] = {&floor_parts.thatch, &floor_parts.moss, &floor_parts.soil};
  JsonValue roles = JsonValue::object();
  for (u32 r = 0; r < 3; ++r) {
    const materials::MaterialSet* set = materials::find_role(pack, role_names[r]);
    if (set == nullptr) {
      roles.set(role_names[r], JsonValue("procedural"));
      continue;
    }
    const std::string colour = materials::image_file(set->base_color, {}, pack->root);
    const std::string roughness = materials::image_file(set->roughness, {}, pack->root);
    if (!colour.empty() &&
        image::read_image(colour, role_images[2 * r], 4, &error) == io::Status::Ok)
      parts[r]->colour_image = &role_images[2 * r];
    if (!roughness.empty() &&
        image::read_image(roughness, role_images[2 * r + 1], 4, &error) == io::Status::Ok)
      parts[r]->roughness_image = &role_images[2 * r + 1];
    parts[r]->tile_m = set->tile_m;
    roles.set(role_names[r], JsonValue(set->base_color));
  }
  flora::SwardGround ground;
  constexpr u32 pixels = 256;
  if (!flora::bake_sward_ground_over(file.sward, mesh, chain,
                                     static_cast<f64>(report.leaf_area_index), floor_parts, pixels,
                                     ground, &error))
    return false;
  for (const auto& item : {std::pair{"ground-colour.png", &ground.colour},
                           std::pair{"ground-normal.png", &ground.normal}}) {
    if (image::write_png(path(item.first), pixels, pixels, 4, *item.second) != io::Status::Ok) {
      error = "cannot write sward ground image";
      return false;
    }
  }
  if (image::write_png(path("ground-height.png"), pixels, pixels, 1, ground.height) !=
          io::Status::Ok ||
      image::write_png(path("ground-roughness.png"), pixels, pixels, 1, ground.roughness) !=
          io::Status::Ok) {
    error = "cannot write sward scalar images";
    return false;
  }
  geometry::LodFormCut cut;
  cut.distance = 20;
  cut.proj_scale = 2160;
  // Ring one explicitly chooses the authored card rung. This is a representation policy,
  // not a claim that its silhouette is within one pixel at the ring boundary.
  cut.threshold_px = 1000;
  cut.foliage_px = 1000;
  cut.fade = .1f;
  geometry::ClusterFileData form = data;
  geometry::LodFormMap map;
  if (!geometry::extract_lod_form(data.mesh, data.lod_coverage, cut, form.mesh, form.lod_coverage,
                                  map, &error))
    return false;
  form.pages = {};
  form.cluster_material.clear();
  form.motion_vertices.clear();
  form.sward_vertices.clear();
  for (u32 c : map.clusters) {
    if (data.impostors.empty() || data.cluster_material[c] != data.impostors[0].material) {
      error = "sward ring-one form retained a non-card cluster";
      return false;
    }
    form.cluster_material.push_back(data.cluster_material[c]);
  }
  for (u32 v : map.vertices) {
    form.motion_vertices.push_back(data.motion_vertices[v]);
    form.sward_vertices.push_back(data.sward_vertices[v]);
  }
  // A derived form has a distinct key; it must never impersonate the full source in the DDC.
  const f32 form_parameters[] = {cut.origin.x,     cut.origin.y,   cut.origin.z,
                                 cut.distance,     cut.znear,      cut.proj_scale,
                                 cut.threshold_px, cut.foliage_px, cut.fade};
  form.build_key =
      hash_combine(hash_combine(data.build_key, Hash<std::string_view>{}("sward-distance-v1")),
                   hash_bytes(form_parameters, sizeof(form_parameters)));
  if (!geometry::write_cluster_file(path("distance.clusters"), form, &error)) return false;
  // G275 (grass-sward.md, "The far card's steps (G275)"): the card's thinner steps, the top
  // `card_steps` sixteenths, `distance-s09.clusters` for nine of them; the form above is all
  // sixteen. Each is reported with what it kept, so a cook says its achieved share.
  JsonValue card_steps = JsonValue::array();
  for (u32 step = flora::k_sward_card_sixteenths - file.sward.card_steps;
       step < flora::k_sward_card_sixteenths; ++step) {
    geometry::ClusterFileData thinner;
    flora::SwardCardStep kept;
    if (!flora::build_sward_card_step(file.sward, data, mesh, motion, chain, attributes, step, lod,
                                      thinner, &kept, &error))
      return false;
    char name[32];
    std::snprintf(name, sizeof(name), "distance-s%02u.clusters", step);
    if (!geometry::write_cluster_file(path(name), thinner, &error)) return false;
    JsonValue row = JsonValue::object();
    row.set("file", JsonValue(std::string(name)));
    row.set("sixteenths", JsonValue(step));
    row.set("leaf_share", JsonValue(kept.share));
    row.set("groups", JsonValue(kept.groups.size()));
    row.set("clusters", JsonValue(thinner.mesh.mesh.clusters.size()));
    row.set("vertices", JsonValue(thinner.mesh.mesh.vertices.size()));
    row.set("triangles", JsonValue(kept.indices.size() / 3u));
    card_steps.push_back(std::move(row));
  }
  JsonValue provenance = JsonValue::object();
  if (file.sward.card_steps != 0) provenance.set("card_steps", std::move(card_steps));
  provenance.set("generator", JsonValue("engine.flora.Sward"));
  provenance.set("version", JsonValue(flora::k_sward_version));
  provenance.set("recipe", JsonValue(flora::canonical_flora_json(file)));
  provenance.set("source_hash", JsonValue(data.source_hash));
  provenance.set("full_clusters", JsonValue(data.mesh.mesh.clusters.size()));
  provenance.set("form_clusters", JsonValue(form.mesh.mesh.clusters.size()));
  provenance.set("distance_m", JsonValue(20.0));
  provenance.set("projection_scale", JsonValue(2160.0));
  provenance.set("threshold_px", JsonValue(static_cast<f64>(cut.threshold_px)));
  provenance.set("foliage_px", JsonValue(static_cast<f64>(cut.foliage_px)));
  provenance.set("form_policy",
                 JsonValue("authored clump cards only; transition acceptance pending"));
  // G238: the longest kind's leaf, which the ground's height image is scaled to.
  provenance.set("ground_height_scale_m", JsonValue(flora::sward_height_scale_m(file.sward)));
  // G141: what the ground was composed over, and its two colours (flora.md, "Near and far").
  JsonValue under = JsonValue::object();
  under.set("form", JsonValue(std::string(form_names[static_cast<u32>(floor_form)])));
  if (site_wet != 0) under.set("site_wet", JsonValue(site_wet));  // G168
  under.set("thatch", JsonValue(floor_parts.mix.thatch));
  under.set("moss", JsonValue(floor_parts.mix.moss));
  under.set("soil", JsonValue(floor_parts.mix.soil));
  under.set("roles", std::move(roles));
  under.set("source", JsonValue("procedural parts at stated albedos and roughness "
                                "(grass-sward.md, \"The floor under a sward\"); not scanned"));
  provenance.set("floor", std::move(under));
  const auto vec = [](Vec3 v) {
    JsonValue a = JsonValue::array();
    a.push_back(JsonValue(static_cast<f64>(v.x)));
    a.push_back(JsonValue(static_cast<f64>(v.y)));
    a.push_back(JsonValue(static_cast<f64>(v.z)));
    return a;
  };
  provenance.set("near_mean_linear", vec(ground.near_mean));
  // The scene layer's `far_color` (renderer.md, "A layer's far colour"); sward-cook.ps1 copies it.
  provenance.set("far_color_linear", vec(ground.far_colour));
  provenance.set("blade_cover_from_above", JsonValue(ground.blade_cover));
  // G255 (grass-kinds.md, section 6): the canopy's cover the ground stands for, and the drawn
  // leaves a square metre this recipe's leaf would need to reach it, so a profile's shortfall is a
  // number.
  provenance.set("target_cover_from_above", JsonValue(ground.target_cover));
  provenance.set(
      "blades_m2_for_target_cover",
      JsonValue(flora::sward_blades_for_cover(
          static_cast<f64>(report.sprays) / static_cast<f64>(file.sward.cell_m * file.sward.cell_m),
          ground.blade_cover, ground.target_cover)));
  provenance.set("canopy_transmission", JsonValue(ground.transmission));
  provenance.set("live_leaf_cover_target", JsonValue(ground.live_target));
  provenance.set("live_leaf_cover", JsonValue(ground.live_cover));
  provenance.set("canopy_view_cover", JsonValue(ground.view_cover));
  provenance.set("canopy_lai", JsonValue(floor_parts.canopy_lai));
  provenance.set("standing_dead", JsonValue(floor_parts.standing_dead));
  provenance.set("blade_roughness", JsonValue(static_cast<f64>(mesh.materials[0].roughness)));
  provenance.set("rendered_blades", JsonValue(report.sprays));
  // G298 (docs/experiments/sward-leaf-floor.md): the floor the near leaves were drawn to, how many
  // times their species' width they were drawn at, and the near rung's triangles a patch, so a
  // floor's leaves (`rendered_blades`) and triangles stand beside the cover above.
  provenance.set("leaf_floor_m", JsonValue(flora::sward_leaf_floor_m(file.sward)));
  provenance.set("drawn_width_scale", JsonValue(flora::sward_drawn_width_scale(file.sward)));
  // G238: a mix's kinds are each drawn at their own scale, the lead's first (the one above).
  if (!file.sward.mix.empty()) {
    JsonValue scales = JsonValue::array();
    for (u32 k = 0; k <= static_cast<u32>(file.sward.mix.size()); ++k)
      scales.push_back(JsonValue(flora::sward_kind_drawn_width_scale(file.sward, k)));
    provenance.set("drawn_width_scales", std::move(scales));
  }
  // G246: what a placement entry's `leaf_width_mm` asks for, so its author copies it.
  provenance.set("drawn_leaf_width_mm",
                 JsonValue(1000.0 * flora::sward_drawn_leaf_width_m(file.sward)));
  provenance.set("near_triangles", JsonValue(chain.leaf_index_end / 3));
  provenance.set("triangles_all_rungs", JsonValue(report.triangles));
  // G274 (flora.md, "The near sward's caster rung"): whether the recipe's caster rung was built,
  // its leaves, triangles and error, and what the cook measured either way, so a flight refuses a
  // scene whose rung was never built.
  if (file.sward.caster_leaves != 0) {
    const bool built = !chain.caster_indices.empty();
    provenance.set("caster_rung_built", JsonValue(built));
    provenance.set("caster_rung_leaves", JsonValue(chain.caster_kept));
    provenance.set("caster_rung_triangles", JsonValue(chain.caster_indices.size() / 3u));
    provenance.set("caster_rung_error_m", JsonValue(chain.caster_error));
    provenance.set("caster_rung_measured_m", JsonValue(chain.caster_measured_m));
    provenance.set("caster_rung_cards_error_m",
                   JsonValue(chain.levels.empty() ? 0.0f : chain.levels.back().error));
  }
  provenance.set("modeled_leaf_area_m2", JsonValue(static_cast<f64>(report.leaf_area_m2)));
  provenance.set("modeled_leaf_area_index", JsonValue(static_cast<f64>(report.leaf_area_index)));
  provenance.set("effective_card_cutoff",
                 JsonValue(static_cast<f64>(chain.levels[1].alpha_cutoff)));
  const auto measured = flora::measure_sward_coverage(mesh, chain);
  JsonValue coverage = JsonValue::array();
  for (const auto& tier : measured.fraction) {
    JsonValue row = JsonValue::array();
    for (f32 value : tier)
      row.push_back(JsonValue(static_cast<f64>(value)));
    coverage.push_back(std::move(row));
  }
  provenance.set("projected_coverage_near_coarse_cards", std::move(coverage));
  return io::write_file(path("provenance.json"), write_json(provenance)) == io::Status::Ok;
}

int flora(int argc, char** argv) {
  std::string input;
  std::string sward_directory;
  std::string sward_form;
  std::string root_tree;
  std::string output;
  std::string ddc;
  std::string materials_dir;
  bool cache = false;
  bool force = false;
  bool no_materials = false;
  bool ddc_named = false;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--cache") {
      cache = true;
    } else if (a == "--force") {
      force = true;
    } else if (a == "--root-tree") {
      if (i + 1 >= argc) return usage("--root-tree needs a tree recipe");
      root_tree = argv[++i];
    } else if (a == "--sward-assets") {
      if (i + 1 >= argc) return usage("--sward-assets needs a directory");
      sward_directory = argv[++i];
    } else if (a == "--sward-form") {
      if (i + 1 >= argc) return usage("--sward-form needs a form");
      sward_form = argv[++i];
    } else if (a == "--no-materials") {
      no_materials = true;
    } else if (a == "--materials") {
      if (i + 1 >= argc) return usage("--materials needs a directory");
      materials_dir = argv[++i];
    } else if (a == "--ddc") {
      ddc_named = true;
      if (i + 1 >= argc) return usage("--ddc needs a directory");
      ddc = argv[++i];
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option");
    } else if (input.empty()) {
      input = std::string(a);
    } else if (output.empty()) {
      output = std::string(a);
    } else {
      return usage("one flora file and at most one output");
    }
  }
  if (input.empty()) return usage("a flora file is needed");
  if (output.empty() && !ddc.empty()) cache = true;
  // The output is a path or the cache, never both, as `build`'s is.
  if (cache == !output.empty()) {
    return usage(cache ? "--cache takes no output file" : "an output file or --cache is needed");
  }
  if (cache && ddc.empty()) {
    ddc = geometry::find_ddc_root(platform::executable_directory());
    if (ddc.empty())
      return usage("--cache found no repository root above the executable; pass --ddc");
  }

  const i64 start_ns = time::monotonic_ns();
  std::string text;
  const io::Status status = io::read_file(input, text);
  if (status != io::Status::Ok)
    return failed("cannot read " + input + ": " + io::status_name(status));
  flora::FloraFile file;
  std::string error;
  if (!flora::read_flora_file(text, file, error)) return failed(input + ": " + error);
  if (!root_tree.empty()) {
    if (file.species != "roots") return usage("--root-tree requires a roots input recipe");
    std::string tree_text;
    flora::FloraFile tree_file;
    if (io::read_file(root_tree, tree_text) != io::Status::Ok)
      return failed("cannot read " + root_tree);
    if (!flora::read_flora_file(tree_text, tree_file, error) ||
        !flora::roots_for_tree(tree_file, file.roots, error, true))
      return failed(root_tree + ": " + error);
  }

  // `build`'s defaults, which are the renderer's: the two apps share an entry only when they agree
  // on the options the key is taken over.
  const geometry::ClusterLodOptions lod =
      content_build::lod_options_of(content_build::MeshOptions{});
  const u32 page_bytes = geometry::ClusterPagesOptions{}.page_bytes;
  // The material pack a part with no set of its own falls back to (materials.md).
  if (!no_materials && materials_dir.empty())
    materials_dir = materials::default_pack_dir(platform::executable_directory());
  const materials::Pack* pack = no_materials ? nullptr : materials::pack_at(materials_dir);
  const content_build::GeneratorHosts hosts(input, lod, page_bytes, pack);
  u64 source_hash = 0;
  if (!flora::flora_source_hash_with(file, hosts.inputs(), source_hash, error))
    return failed(input + ": " + error);
  const u64 build_key = flora::flora_build_key(source_hash, lod, page_bytes, pack);
  const std::string path = cache ? geometry::cluster_cache_path(ddc, build_key) : output;

  // The identity skip: an output that records this source and this key is already the answer.
  bool cached = false;
  geometry::ClusterFileData data;
  if (!force && io::exists(path)) {
    std::string read_error;
    cached = geometry::read_cluster_file(path, data, &read_error) &&
             data.source_hash == source_hash && data.build_key == build_key;
  }
  flora::PalmReport report;
  flora::TreeReport tree;
  bool have_report = false;
  if (!cached) {
    if (!flora::build_flora_container(file, lod, page_bytes, data, &report, error, pack, &tree,
                                      hosts.hooks()))
      return failed(input + ": " + error);
    have_report = true;
    data.source_path = input;
    if (cache) {
      const io::Status made = io::make_directories(io::parent_path(path));
      if (made != io::Status::Ok)
        return failed("cannot create the cache directory for " + path + ": " +
                      io::status_name(made));
    }
    if (!geometry::write_cluster_file(path, data, &error)) return failed(error);
  }

  if (!sward_directory.empty() &&
      !sward_assets(file, data, sward_directory, pack, sward_form, lod, error))
    return failed(error);
  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(path));
  summary.set("cached", JsonValue(cached));
  summary.set("species", JsonValue(file.species));
  summary.set("source_hash", JsonValue(source_hash));
  summary.set("build_key", JsonValue(build_key));
  summary.set("flora_version",
              JsonValue(flora::alpine_profile(file.species) != nullptr ? flora::k_alpine_version
                        : file.species == "sward"                      ? flora::k_sward_version
                        : file.species == "roots"                      ? flora::k_roots_version
                                                                       : flora::k_flora_version));
  summary.set("triangles", JsonValue(data.mesh.leaf_triangle_count));
  summary.set("clusters", JsonValue(data.mesh.mesh.clusters.size()));
  summary.set("lod_levels", JsonValue(data.mesh.level_cluster_counts.size()));
  summary.set("vertices", JsonValue(data.mesh.mesh.vertices.size()));
  summary.set("materials", JsonValue(data.materials.size()));
  summary.set("images", JsonValue(data.image_paths.size()));
  summary.set("pack", pack != nullptr ? JsonValue(pack->name + " " + pack->version) : JsonValue());
  summary.set("pages", JsonValue(data.pages.pages.size()));
  // The texture step beside the container, when there is a derived-data root to put textures in.
  u32 texture_failures = 0;
  summary.set("textures",
              generated_textures(data, input, pack, cache || ddc_named ? ddc : std::string(),
                                 texture_failures));
  if (have_report && file.species != flora::k_species_date_palm) {
    // A branching species' budget, and for the allometric crowns what the structure is (flora.md,
    // "Allometry"): the twigs and orders, the cards, the merge level, and the realised leaf area
    // index over the footprint.
    JsonValue budget = JsonValue::object();
    budget.set("triangles", JsonValue(tree.triangles));
    budget.set("wood_triangles", JsonValue(tree.wood_triangles));
    budget.set("leaf_triangles", JsonValue(tree.leaf_triangles));
    budget.set("parts", JsonValue(tree.parts));
    budget.set("steps", JsonValue(tree.steps));
    summary.set("budget", std::move(budget));
    if (tree.twigs > 0) {
      JsonValue crown = JsonValue::object();
      crown.set("twigs", JsonValue(tree.twigs));
      crown.set("orders", JsonValue(tree.orders));
      crown.set("leaf_cards", JsonValue(tree.leaf_cards));
      crown.set("merge_level", JsonValue(tree.merge_level));
      crown.set("card_length_m", JsonValue(static_cast<f64>(tree.card_length)));
      crown.set("wood_class", JsonValue(tree.wood_class));
      crown.set("part_class", JsonValue(tree.part_class));
      crown.set("footprint_m2", JsonValue(static_cast<f64>(tree.footprint_m2)));
      crown.set("leaf_area_m2", JsonValue(static_cast<f64>(tree.leaf_area_m2)));
      crown.set("leaf_area_index", JsonValue(static_cast<f64>(tree.leaf_area_index)));
      summary.set("crown", std::move(crown));
    }
    if (file.share_atlases) {
      // What the recipe shares (G230; flora.md, "Atlases shared by a size class").
      JsonValue shared = JsonValue::object();
      shared.set("class_step", JsonValue(file.atlas_class_step));
      shared.set("clear_class", JsonValue(tree.crown_clear_class));
      shared.set("length_class", JsonValue(tree.crown_length_class));
      shared.set("width_class", JsonValue(tree.crown_width_class));
      shared.set("levels", JsonValue(tree.shared_levels));
      summary.set("shared_atlases", std::move(shared));
    }
  } else if (have_report) {
    // What the budget bought (flora.md, "The budget"); a cache hit did not run the solver.
    JsonValue budget = JsonValue::object();
    budget.set("triangle_budget", JsonValue(file.palm.triangle_budget));
    budget.set("trunk_triangles", JsonValue(report.trunk_triangles));
    budget.set("crown_triangles", JsonValue(report.crown_triangles));
    budget.set("skirt_triangles", JsonValue(report.skirt_triangles));
    budget.set("rings", JsonValue(report.rings));
    budget.set("rows_per_ring", JsonValue(report.rows_per_ring));
    budget.set("trunk_segments", JsonValue(report.trunk_segments));
    budget.set("rachis_sides", JsonValue(report.rachis_sides));
    budget.set("leaflet_segments", JsonValue(report.leaflet_segments));
    budget.set("leaflets_per_side", JsonValue(report.leaflets_per_side));
    budget.set("steps", JsonValue(report.steps));
    summary.set("budget", std::move(budget));
  }
  summary.set("build_ms", JsonValue(static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6));
  print_json(summary);
  return texture_failures > 0 ? k_exit_error : k_exit_ok;
}
#else
int refuse() {
  std::fputs(
      "engine-content flora: this build has no flora capability (ENGINE_WITH_FLORA is off, or the "
      "minimal build), so it cannot solve a flora file; docs/subsystems/flora.md\n",
      stderr);
  return k_exit_error;
}
#endif

}  // namespace

int flora_command(int argc, char** argv) {
  if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
    std::fputs(k_flora_usage, stdout);
    return k_exit_ok;
  }
#if ENGINE_CONTENT_FLORA
  return flora(argc, argv);
#else
  (void)argv;
  return refuse();
#endif
}

}  // namespace engine::content
