// engine-content: the content build on the command line (docs/plan/07-content-pipeline.md §7.3).
// `build` imports a glTF 2.0 or GLB file (domain/assets), validates it against the rules of
// §7.4, welds its vertices, builds one cluster LOD DAG per primitive so that every cluster has a
// single material (domain/geometry), merges them, and writes the result as a `.clusters`
// container together with the material table, the image paths the materials name, the encoded
// bytes of the images the source embedded rather than named, the source path those paths are
// relative to, and the source's identity (its content hash and the build key over it and the
// options), which is what makes a second build able to skip the work. `--atlas repack` puts one
// more step between the UV repair and the weld: the mesh is re-charted and every texture its
// materials sample is rebaked into the new atlas (domain/atlas, docs/subsystems/atlas.md). The
// per-primitive DAG builds run as jobs on the job system's performance pool, and the merge is
// over the primitives in index order, never in completion order, so the bytes do not depend on
// how many threads ran them.
//
// `build-all` reads a manifest of meshes and builds every entry that is not already up to date,
// one job per mesh. `--cache` puts a build into the derived-data cache, under the hash of the
// source and the build options, which is the path `engine-view --mesh` looks in before it builds
// anything. Every image a mesh's materials sample is also a derived node of its own
// (docs/subsystems/texture.md): a build that has a derived-data root builds each into
// `<ddc>/textures/<key>.tex` — block-compressed, mipmapped, keyed by the image's own bytes and the
// options its material slots ask for — and records the key in the container, so the renderer
// finds it from the container alone. `texture` builds one image the same way. `info` prints what a
// container or a texture holds; `stats` prints the content-build metrics of a container. Every
// command prints one JSON line per result on stdout, so scripts and agents read the numbers without
// parsing prose; everything else goes through the log to stderr.
//
// `tissue`, `limit-dump`, `ruins` and `city` live beside this file (content_commands.h): the
// tissue definition's import, info, validators and report, the limit-surface conformance exchange,
// the ruin assembler's scene fragment, and Island City's plan, buildings, proxy fragment and yield.
//
// The build itself — the rules, the per-primitive jobs, the manifest and its identity skip, the
// texture step, and the metrics `stats` prints — is `domain/content_build`, because engine-host's
// `content.build` runs the same build in-process (docs/subsystems/content_build.md). What stays
// here is the command line: the flags, the usage, the stderr lines and the JSON lines' shape.
//
// Exit codes: 0 ok; 1 a file could not be loaded, validated, built, or written; 2 usage.
#include "content_commands.h"

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/log/host_level_spec.h>
#include <core/log/log.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/process.h>
#include <core/time/time.h>
#include <domain/assets/gltf.h>
#include <domain/assets/mesh_generator.h>
#include <domain/atlas/repack.h>
#include <domain/content_build/container_stats.h>
#include <domain/content_build/content_build.h>
#include <domain/content_build/shape_mask_step.h>
#include <domain/geometry/cluster_file.h>
#include <domain/materials/materials.h>
#include <domain/texture/material_textures.h>
#include <domain/texture/texel_density.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/image/decode.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/override_flag.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <engine_build_stamp.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::content_build;

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_content, "content");

constexpr int k_exit_ok = 0;
constexpr int k_exit_error = 1;
constexpr int k_exit_usage = 2;

const char* k_usage =
    "usage: engine-content <command> [options]\n"
    "\n"
    "  build <in.gltf|in.glb> <out.clusters>   import a mesh and write a cluster container\n"
    "  build <in.wav|flac|mp3> <out.clip>      decode a clip once into the mix format (48 kHz\n"
    "                                          f32), as the clip store loads it; --cache writes\n"
    "                                          <ddc>/clips/<key>.clip. The mesh flags below do\n"
    "                                          not apply. Present with the audio capability\n"
    "      --max-triangles <n>   triangles per cluster (4..256, default 124)\n"
    "      --max-vertices <n>    vertices per cluster (1..255, default 64)\n"
    "      --page-bytes <n>      streaming page target in bytes (default 131072); 0 writes no\n"
    "                            page table and leaves the clusters in builder order\n"
    "      --no-weld             keep the file's duplicate vertices\n"
    "      --no-morph            drop the source's morph targets (what does the stream cost?)\n"
    "      --no-loose-islands    build the levels as before the loose-island rule (the 'before'\n"
    "                            of a pair; the summary's loose_islands says what the rule did)\n"
    "      --part-borders        hold the borders a material shares with another at every level,\n"
    "                            so a mesh of several materials stays closed (off by default: it\n"
    "                            can raise coarsest_triangles; part_borders says what is held)\n"
    "      --bound-closed-parts  hold each closed loose part (a box, a stone) inside its group's\n"
    "                            box where the loose-island rule grows it (off by default; no\n"
    "                            effect on open parts; loose_islands then counts closed_parts)\n"
    "      --no-hold-borders     ignore the nodes whose extras.hold_borders asks that their open\n"
    "                            borders be held (the 'before' of a pair; the summary's\n"
    "                            held_borders says what is held)\n"
    "      --generator-loose-islands  a measurement: build a generated mesh's decimated levels\n"
    "                            with the rule, which no generator takes yet\n"
    "      --uv-seams <rule>     what a LOD collapse may do at a UV atlas island edge:\n"
    "                            none, protect (default), or lock\n"
    "      --normal-seams <rule> the same at a hard shading edge (default none)\n"
    "      --uv-weight <n>       UV weight in the simplifier's error metric, in thousandths\n"
    "                            (default 500 = 0.5); 0 removes the term\n"
    "      --normal-weight <n>   the same for normals (default 0; 500 costs 2-4x the triangles)\n"
    "      --atlas <mode>        keep (default): the source's UV atlas as it is; repack: re-chart\n"
    "                            the mesh, pack one atlas per textured material, and rebake its\n"
    "                            textures into it (the source's UV layout is not kept)\n"
    "      --atlas-normal-maps <m>  convert (default): through object space into the new tangent\n"
    "                            frame; resample: as stored, which is wrong where a chart turns\n"
    "      --atlas-proxy <n>     cut the charts on a copy simplified to about n triangles and\n"
    "                            carry them onto the mesh (default 2000); 0 charts the mesh\n"
    "                            itself\n"
    "      --atlas-chart-cost <n>  how far xatlas lets a chart grow, on the proxy or the mesh, in\n"
    "                            thousandths of xatlas's maxCost (default 2000)\n"
    "      --atlas-supersample <n>  1 (default), 2 or 4: the atlas and every rebaked image at n\n"
    "                            times the source texture's side\n"
    "      --cache               write into the derived-data cache instead of a named output,\n"
    "                            addressed by the source and the options above\n"
    "      --ddc <dir>           the cache root (default: <repo>/ddc, found beside AGENTS.md).\n"
    "                            The images the materials sample are built into\n"
    "                            <ddc>/textures/ whenever the build has a root: with --cache,\n"
    "                            or with --ddc named outright; masks from the mesh's shape go\n"
    "                            into <ddc>/shape/ when a material asks for them. A named\n"
    "                            output with neither writes the container and nothing else\n"
    "      --no-textures         build no textures (the container still records their keys)\n"
    "      --jobs <n>            performance-pool workers: one per primitive here, one per\n"
    "                            mesh in build-all, and a texture's block rows in both\n"
    "                            (default: the machine's performance CPUs)\n"
    "      --strict              treat validation warnings as errors\n"
    "      --log <spec>          log levels, e.g. \"info\" or \"warn,content=debug\"\n"
    "  build-all <manifest.json>               build every mesh (and clip) a manifest names\n"
    "      --cache               entries with no \"output\" go to the derived-data cache\n"
    "      --page-bytes <n>      the default for entries whose \"options\" do not say\n"
    "      --ddc <dir>, --no-textures, --jobs <n>, --strict, --log <spec>   as above; a mesh\n"
    "                            that is up to date still has its textures checked\n"
    "  texture <in.png|jpg|tga|bmp> <out.tex>   build one image into a block-compressed texture\n"
    "      --format <f>          auto (default), bc1, bc3, bc4, bc5, bc7 or rgba8. auto is bc5\n"
    "                            for a normal map, bc4 for a one-channel --linear image, bc7\n"
    "                            otherwise\n"
    "      --srgb | --linear     what the image's bytes are: colour (default) or data\n"
    "      --normal              a tangent-space normal map: renormalized, filtered as vectors\n"
    "      --no-mips             level 0 alone (default: the full chain to 1x1)\n"
    "      --wrap <mode>[,<mode>]  what the mip filter reads past the edges, across and down:\n"
    "                            clamp (default), repeat or mirror — the sampler's wrap, so a\n"
    "                            tiling texture's levels tile too\n"
    "      --cache               write <ddc>/textures/<key>.tex instead of a named output\n"
    "      --ddc <dir>, --jobs <n>, --log <spec>   as above\n"
    "  soil-cook <recipe.soil.json> <heightfield.json> <new-out-dir> <x> <y> <z>\n"
    "                                          cook a static soil feature and its terrain\n"
    "  info <file.clusters|file.tex|file.clip>  print the header, sections, and counts\n"
    "      --no-image-files      open no image file a container names: its size, built bytes and\n"
    "                            texels a metre are left out, the densities are not\n"
    "  stats <file.clusters>                   print the content-build metrics of a container\n"
    "  folds <file.clusters>                   a heightfield container's fold census per LOD\n"
    "                                          level: triangles facing down (-y) and triangles\n"
    "                                          overlapping another of their cluster from above\n"
    "  cuts <file.clusters>                    what the container draws from 3 m to 1 km at the\n"
    "                                          default thresholds: triangles, and the share of\n"
    "                                          the finest level's area and silhouette kept\n"
    "  tissue import|info|validate|report|example ...   tissue definitions (engine-content tissue\n"
    "                                          help); present with the tissue capability\n"
    "  limit-dump <control.json> --level <n> --out <dump.json> [--mode <m>]\n"
    "                                          the limit-surface conformance exchange\n"
    "  normal-cases <cases.json> --out <results.json>\n"
    "                                          the footpoint-normal rule's edge cases, one by one\n"
    "  ruins <kit.json> <seed> <x,z> --out <scene.json>   a tile's ruined building, assembled\n"
    "                                          from a kit, as a scene fragment (ruins --help);\n"
    "                                          present with the ruins capability\n"
    "  ruins-kit <directory>                   the synthetic kit of boxes, for tests and\n"
    "                                          measurements\n"
    "  ruins-block-kit <directory> [--fidelity low|mid|high]\n"
    "                                          the synthetic block kit, for ruins --blocks\n"
    "  static-kit <directory>                  the static world's kit: ground, a branch-card\n"
    "                                          tree, a bush, grass and a rock as plain glTF\n"
    "                                          with PNGs, carrying nothing a generator adds\n"
    "  town-kit <directory> [--setting ceiling|town] [--meshes <n>] [--seed <n>]\n"
    "           [--picture-side <n>]           thousands of distinct static meshes of several\n"
    "                                          parts, or a town's 150 placed 5,010 times, their\n"
    "                                          build-all manifest and a scene placing them\n"
    "                                          (tools/static-town.ps1 measures it)\n"
    "  piece-kit <directory>                   a building of 672 small pieces as scenes over\n"
    "                                          the same triangles, placed and merged\n"
    "  alpha-merge <color> <alpha> <out.png>   a base colour and a separate opacity map as\n"
    "                                          one RGBA PNG (bought foliage's mask)\n"
    "  terrain <scene.json> --tile <x,z> [--time <s>]   one tile of the scene's dune field at a\n"
    "                                          game time as one JSON line (terrain --help);\n"
    "                                          present with the terrain capability\n"
    "  city params|plan|building|fragment|yield ...   Island City: the whole-island plan, one\n"
    "                                          lot's building, the proxy scene fragment and E18's\n"
    "                                          yield (city --help); present with the city\n"
    "                                          capability\n"
    "  npcs <params.json> --out <document dir> [--jobs <n>]\n"
    "                                          a seeded, partitioned layer of places and\n"
    "                                          residents added to a document (npc.md); present\n"
    "                                          with the npc capability\n"
    "  flora <params.flora.json> <out.clusters>|--cache [--ddc <dir>] [--force]\n"
    "                                          solve a flora file (a palm) into a cluster\n"
    "                                          container through the cache (flora --help);\n"
    "                                          present with the flora capability\n"
    "  rocks <params.rock.json> <out.clusters>|--cache|--glb <out.glb> [--ddc <dir>] [--force]\n"
    "                                          solve a rock file (a boulder, an outcrop or\n"
    "                                          scree) into a cluster container through the\n"
    "                                          cache, or a GLB (rocks --help); present with the\n"
    "                                          rocks capability\n"
    "  channels <scene.json> <out.json> [--min-area-m2 <m2>] [--stage <f>] [--entry <i>]\n"
    "                                          the water's channel description (WaterChannel\n"
    "                                          blocks) from the scene's channels placements\n"
    "                                          over its terrain; present with the channels\n"
    "                                          capability\n"
    "  falls <scene.json> [<out.json>] [--ddc <dir>] [--entry <i>] [--paths]\n"
    "                                          where the scene's channels' water leaves its bed:\n"
    "                                          every run of the bed's steps tested and the falls\n"
    "                                          cooked beside each entry's plan; present with the\n"
    "                                          channels capability\n"
    "  flow solve <scene.json> <out.json> [--ddc <dir>] [--entry <i>] [--lattice <m>]\n"
    "             [--resistance ferguson|jarrett|manning] [--scene-out <scene.json>]\n"
    "                                          the scene's streams solved in their own beds on\n"
    "                                          the ground it draws: the solved WaterChannel\n"
    "                                          blocks, and every dry link with its reason\n"
    "  flow fixture <dir>                      a stream's water from its discharge: the\n"
    "                                          closed-form fixture scene (a uniform reach, a\n"
    "                                          step with a fall and a jump, a reach into a\n"
    "                                          lake); present with the channels capability\n"
    "  landform <sketch.json> <out dir> [--name <stem>] [--jobs <n>] [--no-relief]\n"
    "                                          solve a region sketch into an authored\n"
    "                                          heightfield, its fields (drainage area,\n"
    "                                          receiver, slope, erosion rate, fill) and a shaded\n"
    "                                          relief; present with the landform capability\n"
    "  matgen [--out <pack dir>] [--texels <n>] [--role <role>]... [--set <recipe.json>]...\n"
    "         [--force]                        build generated material sets (gravel, sand,\n"
    "                                          scree, rock, ground) into a pack directory,\n"
    "                                          by default the one every host reads behind the\n"
    "                                          fetched pack; present with the matgen capability\n"
    "  facts <scene.json> [--ddc <dir>] [--world]\n"
    "                                          the scene's facts record (R378): what its mesh\n"
    "                                          files declare, by region for a world that streams\n"
    "                                          its own, which a load reads instead of the files\n"
    "  micromaps prune --ddc <dir> [--dry-run] remove the micromap packs a merge superseded\n"
    "                                          (R432), while nothing loads from <dir>\n"
    "  ground sample <scene.json> (--point <x,z[,r]> ... | --points <file.jsonl>) [--skirt <m>]\n"
    "         [--uncut] [--placements] [--ddc <dir>]\n"
    "                                          the drawn ground at a point (height, hole,\n"
    "                                          exclusion, gradient) and over a disc (its drop,\n"
    "                                          plane and a skirt's seat), as a load stands on it\n"
    "  routes <scene.json> <out.json> [--ddc <dir>] [--entry <i>]\n"
    "                                          the scene's footpaths as benched treads (edits),\n"
    "                                          their mask regions and plan keys; present with\n"
    "                                          the routes capability\n"
    "  bridges <scene.json> <out.json> [--ddc <dir>] [--grade <permille>]\n"
    "                                          the footbridges where the scene's routes ford its\n"
    "                                          streams: a bridges entry, approaches (edits) and\n"
    "                                          footprints; present with the bridges capability\n"
    "  village <scene.json> <out.json> [--ddc <dir>] [--material <layer>] [--house <i>]\n"
    "          [--flight <camera-path.json>]   the scene's village as its plan and its treads'\n"
    "                                          mask regions, and a camera path into house <i>;\n"
    "                                          present with the village capability\n"
    "  dwelling <out-dir> [--name <n>] [--persons <n>] [--means <0|1|2>] [--frontage <cm>]\n"
    "           [--depth <cm>] [--seed <n>] [--scope whole|exterior|interior]\n"
    "                                          the rural filler: a house for a plot and a\n"
    "                                          household as <n>.structure.json, its plan as\n"
    "                                          text and its walk; with the dwellings capability\n"
    "  cave-plan <network.json> <out dir> [--ground <valley>,<slope_x>[,<flank_m>]] [--cells]\n"
    "                                          a cave network's plan against a hillside: a plan\n"
    "                                          view, a long section, the holes its mouths ask\n"
    "                                          of the terrain; --cells solves every cell;\n"
    "                                          present with the caves capability\n"
    "  vine <recipe.vine.json> <out.clusters>|--cache [--ddc <dir>] [--force]\n"
    "  cover <recipe.cover.json> <out.clusters>|--cache [--ddc <dir>] [--force]\n"
    "                                          grow a vine or organic cover over the host its\n"
    "                                          recipe names into the host's companion container\n"
    "                                          (vine --help); present with the cover capability\n"
    "  morphs <body.gltf|body.glb> --mapping <control-data.json> --controls <body-controls.json>\n"
    "         --targets <dir> --references <makehuman dir> --sex male|female --out <dir>\n"
    "         [--id <revision>]                MakeHuman shape targets appended to a canonical-\n"
    "                                          topology body as morph channels by canonical id\n"
    "                                          (morphs --help)\n"
    "  --version                           the commit this binary was built from, as JSON\n"
    "\n"
    "any command also takes:\n"
    "  --tunable <name=value,...>          set tunables before the command starts, as\n"
    "                                      engine-view's --tunable; repeatable, a later value for\n"
    "                                      a name wins. renderer.load.workers=4 caps the\n"
    "                                      placement generators' pools in a scene's read (facts,\n"
    "                                      ground sample, masks check, terrain-masks, flow\n"
    "                                      solve), not a mask cook's; --jobs, a command's own\n"
    "\n"
    "the build-all manifest:\n"
    "  {\"meshes\":[{\"source\":\"a.gltf\",\"output\":\"a.clusters\",\n"
    "               \"options\":{\"max_triangles\":124,\"max_vertices\":64,\"weld\":true,\n"
    "                           \"page_bytes\":131072,\"atlas\":\"keep\"}}]}\n"
    "  paths are relative to the manifest file; \"output\" and \"options\" are optional.\n"
    "  with the audio capability, "
    "\"clips\":[{\"source\":\"theme.wav\",\"output\":\"theme.clip\"}]\n"
    "  beside (or instead of) \"meshes\": each built once, skipped while its output records the\n"
    "  same source and build key.\n"
    "\n"
    "examples:\n"
    "  engine-content build content/samples/Suzanne/Suzanne.gltf ddc/suzanne.clusters\n"
    "  engine-content build content/samples/Suzanne/Suzanne.gltf --cache\n"
    "  engine-content build prop.glb prop.clusters --atlas repack\n"
    "  engine-content build-all content/meshes.json --cache --jobs 8\n"
    "  engine-content texture albedo.png albedo.tex --format bc7 --srgb\n"
    "  engine-content texture normal.png normal.tex --normal\n"
    "  engine-content build music/theme.wav --cache\n"
    "  engine-content info ddc/suzanne.clusters\n"
    "  engine-content stats ddc/suzanne.clusters\n";

int usage(const char* message) {
  if (message != nullptr) std::fprintf(stderr, "engine-content: %s\n", message);
  std::fputs(k_usage, stderr);
  return k_exit_usage;
}

int failed(const std::string& message) {
  std::fprintf(stderr, "engine-content: %s\n", message.c_str());
  return k_exit_error;
}

void print_json(const JsonValue& value) {
  std::string text = write_json(value, JsonWriteOptions{.pretty = false});
  text.push_back('\n');
  std::fwrite(text.data(), 1, text.size(), stdout);
}

// Routes the log to stderr: warnings and above by default, whatever `--log` asks for otherwise.
// A malformed spec changes nothing, is named on stderr, and leaves no sink: false, a usage error.
bool start_logging(log::StreamSink& sink, const std::string& spec) {
  sink.set_min_level(log::Level::Warn);
  log::add_sink(&sink);
  if (spec.empty()) return true;
  std::string error;
  if (!log::apply_host_level_spec(spec, log::Level::Warn, &error)) {
    std::fprintf(stderr, "engine-content: --log: %s\n", error.c_str());
    log::remove_sink(&sink);
    return false;
  }
  sink.set_min_level(log::Level::Trace);
  return true;
}

bool next_value(int argc, char** argv, int& i, std::string& out) {
  if (i + 1 >= argc) {
    std::fprintf(stderr, "engine-content: %s needs a value\n", argv[i]);
    return false;
  }
  out = argv[++i];
  return true;
}

bool next_u32(int argc, char** argv, int& i, u32& out) {
  std::string text;
  if (!next_value(argc, argv, i, text)) return false;
  u64 value = 0;
  bool digits = false;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      digits = false;
      break;
    }
    digits = true;
    value = value * 10 + static_cast<u64>(c - '0');
    if (value > 0xffffffffull) value = 0xffffffffull;
  }
  if (!digits) {
    std::fprintf(stderr, "engine-content: '%s' is not a number\n", text.c_str());
    return false;
  }
  out = static_cast<u32>(value);
  return true;
}

// A non-negative weight, in thousandths of a unit, so the parser stays the integer one above and
// a weight on the command line is still readable: `--uv-weight 500` is 0.5.
bool next_weight(int argc, char** argv, int& i, f32& out) {
  u32 thousandths = 0;
  if (!next_u32(argc, argv, i, thousandths)) return false;
  out = static_cast<f32>(thousandths) / 1000.0f;
  return true;
}

// ---- what a build says ------------------------------------------------------------------------

void log_warnings(const std::string& source, const Vector<Diagnostic>& warnings) {
  for (const Diagnostic& warning : warnings) {
    ENGINE_LOG_WARN(log_content, "validation warning", log::field("source", source),
                    log::field("rule", warning.rule), log::field("detail", warning.message));
  }
}

// The atlas step for a person, on stderr, like the repair line below: what was repacked into
// what, and what was left and why.
void print_atlas(const std::string& source, const BuildResult& result) {
  if (!result.repacked) return;
  const atlas::RepackReport& r = result.atlas;
  u32 resolution = 0;
  for (const atlas::RepackedMaterial& m : r.materials)
    resolution = std::max(resolution, m.resolution);
  std::fprintf(stderr,
               "atlas: repack: %s: %u material%s re-charted into %u charts (atlas up to %u), %u "
               "image%s rebaked (%.1f MB of PNG), %u vertices before and %u after, %.0f ms\n",
               source.c_str(), r.materials_repacked, r.materials_repacked == 1 ? "" : "s", r.charts,
               resolution, static_cast<u32>(r.images.size()), r.images.size() == 1 ? "" : "s",
               static_cast<double>(r.image_bytes) / 1.0e6, r.vertices_before, r.vertices_after,
               r.total_ms);
  for (const std::string& note : r.notes)
    std::fprintf(stderr, "atlas: repack: %s: %s\n", source.c_str(), note.c_str());
}

// The same, for a person, on stderr: a `repair` line, which is tool output like the stats table
// and not a log record — a warning is something to act on, and this is something that was done.
void print_repairs(const std::string& source, const BuildResult& result) {
  const geometry::ZeroAreaRepairReport& z = result.zero_area_repair;
  if (z.triangles != 0) {
    std::fprintf(stderr,
                 "repair: %s: %s: %u triangle%s whose three distinct corners span no area (%u "
                 "collinear, %u with coincident corners): %u dropped, %u unrepaired\n",
                 k_rule_zero_area, source.c_str(), z.triangles, z.triangles == 1 ? "" : "s",
                 z.collinear, z.coincident, z.dropped, z.unrepaired);
  }
  const geometry::UvRepairReport& r = result.uv_repair;
  if (r.triangles == 0) return;
  std::fprintf(stderr,
               "repair: %s: %s: %u atlas island%s under %g texel%s of a 4096 atlas as stored, "
               "%u triangle%s: %u refolded into the neighbouring island (%u corners from it, %u "
               "onto the shared edge), %u dropped, %u unrepaired\n",
               k_rule_uv_degenerate, source.c_str(), r.islands, r.islands == 1 ? "" : "s",
               r.threshold_texels, r.threshold_texels == 1.0 ? "" : "s", r.triangles,
               r.triangles == 1 ? "" : "s", r.refolded, r.corners_from_neighbours,
               r.corners_on_edge, r.dropped, r.unrepaired);
}

// What went wrong in the step, on stderr, for a person: a failure is an error line, a missing file
// the validation warning it already was.
u32 report_texture_problems(const Vector<TextureResult>& results) {
  u32 failures = 0;
  for (const TextureResult& r : results) {
    if (r.state == TextureState::Failed) {
      ++failures;
      std::fprintf(stderr, "engine-content: %s: image %u: %s\n", k_rule_texture_build, r.image,
                   r.error.c_str());
    } else if (r.state == TextureState::Missing) {
      ENGINE_LOG_WARN(log_content, "texture not built", log::field("rule", k_rule_texture_missing),
                      log::field("image", r.image), log::field("detail", r.error));
    } else if (r.state == TextureState::Unreadable) {
      ENGINE_LOG_WARN(log_content, "texture not built",
                      log::field("rule", k_rule_texture_unreadable), log::field("image", r.image),
                      log::field("detail", r.error));
    }
  }
  return failures;
}

// The shape masks of one container (G335), when the build has a root to put them in: a result
// that says `NotAsked` otherwise, and for every mesh whose materials ask for none.
ShapeMaskResult shape_masks_of(const std::string& container, const std::string& ddc, bool has_root,
                               jobs::JobSystem& pool) {
  ShapeMaskResult result;
  if (!has_root) return result;
  run_shape_mask_step(container, ddc, pool, result);
  if (result.state == ShapeMaskState::Failed) {
    std::fprintf(stderr, "engine-content: %s: %s: %s\n", k_rule_shape_masks, container.c_str(),
                 result.error.c_str());
  }
  return result;
}

// ---- build ------------------------------------------------------------------------------------

struct BuildCommandOptions {
  std::string input;
  std::string output;
  std::string log_spec;
  std::string ddc;
  MeshOptions mesh;
  u32 jobs = 0;
  bool cache = false;
  bool strict = false;
  // The texture step runs when the build has a derived-data root to put textures in: `--cache`, or
  // `--ddc` named outright. A named output with neither touches nothing but that output, which is
  // what every build did before textures were derived and what every test that builds into its own
  // scratch directory relies on.
  bool textures = true;
  bool ddc_named = false;
};

// The repository's material pack (`<repo>/content/materials`), which a generated mesh's parts fall
// back to as `engine-content flora` and the renderer's scene reader have them do, so the three
// share entries; null when there is none (docs/subsystems/materials.md). The build's own
// (`content_build::attach_repository_pack`), which engine-host's `content.build` calls too (T78).
int build(const BuildCommandOptions& options_in) {
  BuildCommandOptions options = options_in;
  content_build::attach_repository_pack(options.input, platform::executable_directory(),
                                        options.mesh);
  // The source's identity comes first whatever the destination is: it addresses the cache entry,
  // and it is written into the container so that a later build can tell it is still the answer.
  u64 source_hash = 0;
  std::string message;
  if (!source_hash_of(options.input, options.mesh, source_hash, &message)) return failed(message);
  // Its sidecar's class is part of the key when there is one (C62), and one that cannot be read
  // refuses the source.
  SourceClasses classes;
  Diagnostic class_error;
  if (!read_source_classes(options.input, options.mesh, classes, class_error))
    return failed(std::string(class_error.rule) + ": " + class_error.message);
  const u64 key = classified_build_key(options.input, source_hash, options.mesh, classes);

  std::string output = options.output;
  if (options.cache) {
    output = geometry::cluster_cache_path(options.ddc, key);
    const io::Status status = io::make_directories(io::parent_path(output));
    if (status != io::Status::Ok) {
      return failed("cannot create the cache directory '" + std::string(io::parent_path(output)) +
                    "': " + io::status_name(status));
    }
  }

  jobs::JobSystem pool(job_config(options.jobs));
  BuildResult result;
  Diagnostic error;
  const bool ok = build_one(options.input, output, options.mesh, options.strict, &pool, source_hash,
                            key, result, error, &classes);
  log_warnings(options.input, result.warnings);
  if (!ok) return failed(std::string(error.rule) + ": " + error.message);
  print_repairs(options.input, result);
  print_atlas(options.input, result);

  // The texture step, after the container: every image a material samples, reported in the
  // container's image order whatever order the jobs finished in (`run_texture_step`).
  const bool textures = options.textures && (options.cache || options.ddc_named);
  Vector<TextureResult> texture_results;
  if (textures) {
    Vector<const TextureSource*> sources;
    for (const TextureSource& source : result.texture_sources)
      sources.push_back(&source);
    const Vector<u32> mesh_of(sources.size(), 0u);
    run_texture_step(std::span<const TextureSource* const>(sources.data(), sources.size()),
                     std::span<const u32>(mesh_of.data(), mesh_of.size()), options.ddc, pool,
                     texture_results, options.mesh.categories);
  }
  const u32 texture_failures = report_texture_problems(texture_results);
  const ShapeMaskResult shape =
      shape_masks_of(result.path, options.ddc, options.cache || options.ddc_named, pool);

  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(result.path));
  summary.set("cached", JsonValue(options.cache));
  summary.set("source_hash", JsonValue(result.source_hash));
  summary.set("build_key", JsonValue(result.build_key));
  summary.set("clusters", JsonValue(result.clusters));
  summary.set("leaf_clusters", JsonValue(result.leaf_clusters));
  summary.set("triangles", JsonValue(result.triangles));
  summary.set("lod_levels", JsonValue(result.lod_levels));
  // What the loose-island rule did to the levels (geometry.md, "Loose islands").
  {
    const geometry::AggregateStats& a = result.loose_islands;
    JsonValue loose = JsonValue::object();
    loose.set("groups", JsonValue(a.groups));
    loose.set("regular", JsonValue(a.regular));
    loose.set("by_islands", JsonValue(a.by_islands));
    loose.set("sloppy", JsonValue(a.sloppy));
    loose.set("islands_removed", JsonValue(a.islands_removed));
    loose.set("islands_grown", JsonValue(a.islands_grown));
    loose.set("islands_restored", JsonValue(a.islands_restored));
    loose.set("vertices_added", JsonValue(a.vertices_added));
    loose.set("errors_raised", JsonValue(a.errors_raised));
    // Counted in every import, the rule on or off (geometry.md, "A group simplified to nothing").
    loose.set("emptied", JsonValue(a.emptied));
    // The levels' vertices outside their primitive's own box, and the farthest of them
    // (geometry.md, "A grown island stays inside its source"); `stats` prints the two for a whole
    // container.
    loose.set("outside", JsonValue(a.vertices_outside));
    loose.set("outside_farthest_m", JsonValue(a.farthest_outside));
    // And what that box left no room for, which only the build knows: the pairs it did not make,
    // the parts given less than their area, and the area those are short of.
    loose.set("pairs_left", JsonValue(a.pairs_left));
    loose.set("cut_short", JsonValue(a.cut_short));
    loose.set("area_lost_m2", JsonValue(a.area_lost));
    // Only where the build was asked to bound its closed parts: every mesh has a part of one kind
    // or the other, and a build that was not asked has not looked, nor added up any moves.
    if (a.closed_parts + a.open_parts != 0) {
      loose.set("closed_parts", JsonValue(a.closed_parts));
      loose.set("open_parts", JsonValue(a.open_parts));
      loose.set("closed_grown", JsonValue(a.closed_grown));
      loose.set("closed_left", JsonValue(a.closed_left));
      loose.set("open_short", JsonValue(a.open_short));
    }
    summary.set("loose_islands", std::move(loose));
  }
  // How tightly the clusters hold their triangles, as `stats` says it of the container
  // (geometry.md, "What a cluster holds").
  summary.set("cluster_shape", content_build::cluster_shape_json(result.cluster_shapes));
  // The borders its parts share, where they are held, and the triangles no cut goes under, which
  // holding them can raise (geometry.md, "Part borders: locked where two parts meet").
  {
    JsonValue borders = JsonValue::object();
    borders.set("positions", JsonValue(result.part_borders.positions));
    borders.set("vertices", JsonValue(result.part_borders.vertices));
    summary.set("part_borders", std::move(borders));
  }
  // The open borders a node of the file asked to have held, and the nodes whose word was neither
  // true nor false (geometry.md, "A module's open borders, held when its file asks").
  {
    JsonValue held = JsonValue::object();
    held.set("parts", JsonValue(result.held_borders.parts));
    held.set("edges", JsonValue(result.held_borders.edges));
    held.set("vertices", JsonValue(result.held_borders.vertices));
    held.set("ignored", JsonValue(result.hold_borders_ignored));
    summary.set("held_borders", std::move(held));
  }
  summary.set("coarsest_triangles", JsonValue(result.coarsest_triangles));
  summary.set("vertices", JsonValue(result.vertices));
  summary.set("pages", JsonValue(result.pages));
  summary.set("page_bytes", JsonValue(result.page_bytes));
  summary.set("page_fill", JsonValue(result.page_fill));
  summary.set("materials", JsonValue(result.materials));
  summary.set("images", JsonValue(result.images));
  summary.set("embedded_images", JsonValue(result.embedded_images));
  summary.set("deduplicated_images", JsonValue(result.deduplicated_images));
  summary.set("image_bytes", JsonValue(result.image_bytes));
  summary.set("vertex_id_source", JsonValue(result.vertex_id_source));
  summary.set("warnings", JsonValue(result.warnings.size()));
  summary.set("repairs", repairs_json(result));
  summary.set("atlas", atlas_json(result, options.mesh));
  // The source's class, by name, only when it has one (C62): an unclassified line is unchanged.
  if (!result.content_classes.is_null()) summary.set("content_classes", result.content_classes);
  summary.set("textures", textures_json(texture_results, ~u32{0}, textures, true));
  // Its shape masks, only when a material asks for them (G335): any other line is unchanged.
  if (shape.state != ShapeMaskState::NotAsked) summary.set("shape_masks", shape_masks_json(shape));
  summary.set("bytes", JsonValue(result.bytes));
  summary.set("build_ms", JsonValue(result.build_ms));
  summary.set("hash", JsonValue(result.hash));
  print_json(summary);
  return texture_failures == 0 && shape.state != ShapeMaskState::Failed ? k_exit_ok : k_exit_error;
}

// A capability's derived output (content_commands.h): one source, always built, into the named
// output or the cache — the same task a manifest runs, forced, as `build` always builds a mesh.
int derived_build(const BuildCommandOptions& options, const content_build::DerivedStep& step) {
  content_build::DerivedEntry entry;
  entry.source = options.input;
  if (!options.cache) entry.output = options.output;
  content_build::DerivedTask task;
  task.step = &step;
  task.entry = &entry;
  task.ddc = &options.ddc;
  task.force = true;
  content_build::run_derived_task(&task);
  if (task.state == TaskState::Failed)
    return failed(std::string(task.error.rule) + ": " + task.error.message);
  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(task.path));
  summary.set("cached", JsonValue(options.cache));
  summary.set("step", JsonValue(step.name));
  summary.set("source_hash", JsonValue(task.source_hash));
  summary.set("build_key", JsonValue(task.build_key));
  summary.set("source_bytes", JsonValue(task.source_bytes));
  for (auto [key, value] : task.report.as_object())
    summary.set(key, value);
  summary.set("bytes", JsonValue(task.bytes));
  summary.set("build_ms", JsonValue(task.build_ms));
  print_json(summary);
  return k_exit_ok;
}

int build_command(int argc, char** argv) {
  BuildCommandOptions options;
  Vector<std::string> positional;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--max-triangles") {
      if (!next_u32(argc, argv, i, options.mesh.max_triangles)) return k_exit_usage;
    } else if (a == "--max-vertices") {
      if (!next_u32(argc, argv, i, options.mesh.max_vertices)) return k_exit_usage;
    } else if (a == "--page-bytes") {
      if (!next_u32(argc, argv, i, options.mesh.page_bytes)) return k_exit_usage;
    } else if (a == "--normal-weight") {
      if (!next_weight(argc, argv, i, options.mesh.normal_weight)) return k_exit_usage;
    } else if (a == "--uv-weight") {
      if (!next_weight(argc, argv, i, options.mesh.uv_weight)) return k_exit_usage;
    } else if (a == "--uv-seams" || a == "--normal-seams") {
      std::string rule;
      if (!next_value(argc, argv, i, rule)) return k_exit_usage;
      geometry::SeamRule& target =
          a == "--uv-seams" ? options.mesh.uv_seams : options.mesh.normal_seams;
      if (!read_seam_rule(rule, target)) return usage("a seam rule is none, protect, or lock");
    } else if (a == "--atlas") {
      std::string mode;
      if (!next_value(argc, argv, i, mode)) return k_exit_usage;
      if (!read_atlas_mode(mode, options.mesh.repack)) return usage("--atlas is keep or repack");
    } else if (a == "--atlas-normal-maps") {
      std::string mode;
      if (!next_value(argc, argv, i, mode)) return k_exit_usage;
      if (!read_normal_map_mode(mode, options.mesh.atlas.normal_maps))
        return usage("--atlas-normal-maps is convert or resample");
    } else if (a == "--atlas-proxy") {
      if (!next_u32(argc, argv, i, options.mesh.atlas.proxy_triangles)) return k_exit_usage;
    } else if (a == "--atlas-supersample") {
      if (!next_u32(argc, argv, i, options.mesh.atlas.supersample)) return k_exit_usage;
      const u32 s = options.mesh.atlas.supersample;
      if (s != 1 && s != 2 && s != 4) return usage("--atlas-supersample is 1, 2 or 4");
    } else if (a == "--atlas-chart-cost") {
      if (!next_u32(argc, argv, i, options.mesh.atlas.max_chart_cost_milli)) return k_exit_usage;
      if (options.mesh.atlas.max_chart_cost_milli == 0)
        return usage("--atlas-chart-cost is a positive number of thousandths");
    } else if (a == "--jobs") {
      if (!next_u32(argc, argv, i, options.jobs)) return k_exit_usage;
    } else if (a == "--log") {
      if (!next_value(argc, argv, i, options.log_spec)) return k_exit_usage;
    } else if (a == "--ddc") {
      if (!next_value(argc, argv, i, options.ddc)) return k_exit_usage;
      options.ddc_named = true;
    } else if (a == "--no-textures") {
      options.textures = false;
    } else if (a == "--no-weld") {
      options.mesh.weld = false;
    } else if (a == "--no-morph") {
      options.mesh.morph = false;
    } else if (a == "--no-loose-islands") {
      options.mesh.loose_islands = false;
    } else if (a == "--part-borders") {
      options.mesh.part_borders = true;
    } else if (a == "--bound-closed-parts") {
      options.mesh.bound_closed_parts = true;
    } else if (a == "--no-hold-borders") {
      options.mesh.hold_borders = false;
    } else if (a == "--generator-loose-islands") {
      options.mesh.generator_loose_islands = true;
    } else if (a == "--cache") {
      options.cache = true;
    } else if (a == "--strict") {
      options.strict = true;
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option for build");
    } else {
      positional.push_back(std::string(a));
    }
  }
  // The output is a path or the cache, never both: two destinations for one build would leave
  // a caller guessing which one the summary names.
  if (positional.size() != (options.cache ? 1u : 2u)) {
    return usage(options.cache ? "build --cache takes an input mesh and no output file"
                               : "build takes an input mesh and an output file");
  }
  options.input = positional[0];
  if (!options.cache) options.output = positional[1];
  if (options.cache && options.ddc.empty()) {
    options.ddc = geometry::find_ddc_root(platform::executable_directory());
    if (options.ddc.empty())
      return usage("--cache found no repository root above the executable; pass --ddc <dir>");
  }
  // The cluster format's own limits; the builder rejects the rest with its own message.
  if (!options_in_range(options.mesh))
    return usage("--max-triangles is 4..256 and --max-vertices is 1..255");
  if (options.jobs > 4096) return usage("--jobs is 1..4096, or absent for one per CPU");

  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  if (!start_logging(stderr_sink, options.log_spec)) return k_exit_usage;
  // A source a capability's derived step takes (an audio clip) is that step's to build; the mesh
  // flags do not apply to it.
  const content_build::DerivedStep* step = nullptr;
  for (const content_build::DerivedStep* candidate : content_build::derived_steps()) {
    if (candidate->accepts(options.input)) {
      step = candidate;
      break;
    }
  }
  const int code = step != nullptr ? derived_build(options, *step) : build(options);
  log::remove_sink(&stderr_sink);
  return code;
}

// ---- build-all ----------------------------------------------------------------------------------

struct BuildAllCommandOptions {
  std::string manifest;
  std::string log_spec;
  std::string ddc;
  MeshOptions defaults;  // what an entry's "options" object does not override
  u32 jobs = 0;
  bool cache = false;
  bool strict = false;
  bool textures = true;    // as `build`: when there is a derived-data root
  bool ddc_named = false;  // --ddc was given
};

int build_all(const BuildAllCommandOptions& options) {
  const i64 start_ns = time::monotonic_ns();
  Vector<ManifestEntry> entries;
  std::string message;
  // The derived steps this configuration has read their own arrays of the same manifest; a
  // manifest of nothing but clips has no "meshes".
  const std::span<const DerivedStep* const> steps = content_build::derived_steps();
  Vector<const char*> step_arrays;
  for (const DerivedStep* step : steps)
    step_arrays.push_back(step->manifest_array);
  // A manifest's own categories file (C62), which outlives the entries that point at it.
  content_class::Categories categories;
  if (!read_manifest(options.manifest, options.defaults, entries, message,
                     std::span<const char* const>(step_arrays.data(), step_arrays.size()),
                     &categories)) {
    // Clips alone, in a build without audio, are "no meshes" to the reader: say what is lacking.
    for (const Diagnostic& unbuilt : unbuilt_step_arrays(options.manifest))
      message += "; " + unbuilt.message;
    return failed(message);
  }
  // An array for a step this build does not have (clips, without audio) is said, not passed over.
  log_warnings(options.manifest, unbuilt_step_arrays(options.manifest));
  for (ManifestEntry& entry : entries)
    content_build::attach_repository_pack(entry.source, platform::executable_directory(),
                                          entry.options);
  Vector<Vector<DerivedEntry>> derived_entries(static_cast<u32>(steps.size()));
  for (u32 s = 0; s < steps.size(); ++s) {
    if (!read_derived_entries(options.manifest, *steps[s], derived_entries[s], message))
      return failed(message);
    for (const DerivedEntry& entry : derived_entries[s]) {
      if (entry.output.empty() && !options.cache) {
        return failed("manifest '" + options.manifest + "' entry '" + entry.source +
                      "' has no \"output\" and --cache was not given");
      }
    }
  }
  for (const ManifestEntry& entry : entries) {
    if (entry.output.empty() && !options.cache) {
      return failed("manifest '" + options.manifest + "' entry '" + entry.source +
                    "' has no \"output\" and --cache was not given");
    }
  }
  if (options.cache) {
    const std::string dir = io::join_path(options.ddc, "clusters");
    const io::Status status = io::make_directories(dir);
    if (status != io::Status::Ok)
      return failed("cannot create the cache directory '" + dir + "': " + io::status_name(status));
  }

  Vector<MeshTask> tasks;
  tasks.reserve(entries.size());
  for (const ManifestEntry& entry : entries) {
    MeshTask task;
    task.entry = &entry;
    task.ddc = &options.ddc;
    task.strict = options.strict;
    tasks.push_back(std::move(task));
  }

  jobs::JobSystem pool(job_config(options.jobs));
  run_mesh_tasks(std::span<MeshTask>(tasks.data(), tasks.size()), pool);

  // The derived outputs, one job each, after the meshes: nothing a mesh builds depends on them.
  Vector<DerivedTask> derived;
  for (u32 s = 0; s < steps.size(); ++s) {
    for (const DerivedEntry& entry : derived_entries[s]) {
      DerivedTask task;
      task.step = steps[s];
      task.entry = &entry;
      task.ddc = &options.ddc;
      derived.push_back(std::move(task));
    }
  }
  run_derived_tasks(std::span<DerivedTask>(derived.data(), derived.size()), pool);

  // The texture step, once every container is settled, in manifest order and then image order —
  // never completion order — with a texture two meshes share built once, for the first of them.
  // A mesh that was up to date still has its textures checked, because a texture's entry can be
  // missing (a cache that lost it, a container engine-view wrote) while its container is current.
  const bool textures = options.textures && (options.cache || options.ddc_named);
  Vector<TextureResult> texture_results;
  if (textures) {
    // The up-to-date meshes' sources come out of their containers; each list lives until the step
    // is done, since the step holds pointers into them.
    Vector<Vector<TextureSource>> from_containers(tasks.size());
    Vector<const TextureSource*> sources;
    Vector<u32> mesh_of;
    for (u32 m = 0; m < tasks.size(); ++m) {
      const MeshTask& task = tasks[m];
      const Vector<TextureSource>* list = &task.result.texture_sources;
      if (task.state == TaskState::Skipped) {
        texture_sources_of_container(task.result.path, task.entry->source,
                                     task.entry->options.materials, from_containers[m]);
        list = &from_containers[m];
      } else if (task.state != TaskState::Built) {
        continue;
      }
      for (const TextureSource& source : *list) {
        sources.push_back(&source);
        mesh_of.push_back(m);
      }
    }
    run_texture_step(std::span<const TextureSource* const>(sources.data(), sources.size()),
                     std::span<const u32>(mesh_of.data(), mesh_of.size()), options.ddc, pool,
                     texture_results, &categories);
  }
  const u32 texture_failures = report_texture_problems(texture_results);

  // The shape masks the containers ask for (G335), one mesh after another and each spread over the
  // pool; an up-to-date mesh has its file checked, as its textures are.
  u32 shape_failures = 0;
  Vector<ShapeMaskResult> shapes(tasks.size());
  for (u32 m = 0; m < tasks.size(); ++m) {
    if (tasks[m].state == TaskState::Failed) continue;
    shapes[m] = shape_masks_of(tasks[m].result.path, options.ddc,
                               options.cache || options.ddc_named, pool);
    if (shapes[m].state == ShapeMaskState::Failed) ++shape_failures;
  }

  u32 built = 0;
  u32 skipped = 0;
  u32 failures = 0;
  for (u32 m = 0; m < tasks.size(); ++m) {
    const MeshTask& task = tasks[m];
    log_warnings(task.entry->source, task.result.warnings);
    JsonValue line = JsonValue::object();
    line.set("source", JsonValue(task.entry->source));
    line.set("path", JsonValue(task.result.path));
    line.set("textures", textures_json(texture_results, m, textures, false));
    if (shapes[m].state != ShapeMaskState::NotAsked)
      line.set("shape_masks", shape_masks_json(shapes[m]));
    // The source's class, by name, only when it has one (C62), built or skipped alike.
    if (!task.result.content_classes.is_null())
      line.set("content_classes", task.result.content_classes);
    switch (task.state) {
      case TaskState::Built: {
        ++built;
        print_repairs(task.entry->source, task.result);
        print_atlas(task.entry->source, task.result);
        line.set("status", JsonValue("built"));
        line.set("cached", JsonValue(task.result.cached));
        line.set("source_hash", JsonValue(task.result.source_hash));
        line.set("build_key", JsonValue(task.result.build_key));
        line.set("clusters", JsonValue(task.result.clusters));
        line.set("leaf_clusters", JsonValue(task.result.leaf_clusters));
        line.set("triangles", JsonValue(task.result.triangles));
        line.set("lod_levels", JsonValue(task.result.lod_levels));
        line.set("vertices", JsonValue(task.result.vertices));
        line.set("pages", JsonValue(task.result.pages));
        line.set("page_bytes", JsonValue(task.result.page_bytes));
        line.set("page_fill", JsonValue(task.result.page_fill));
        line.set("materials", JsonValue(task.result.materials));
        line.set("images", JsonValue(task.result.images));
        line.set("embedded_images", JsonValue(task.result.embedded_images));
        line.set("deduplicated_images", JsonValue(task.result.deduplicated_images));
        line.set("image_bytes", JsonValue(task.result.image_bytes));
        line.set("warnings", JsonValue(task.result.warnings.size()));
        line.set("repairs", repairs_json(task.result));
        line.set("atlas", atlas_json(task.result, task.entry->options));
        line.set("bytes", JsonValue(task.result.bytes));
        line.set("build_ms", JsonValue(task.result.build_ms));
        line.set("hash", JsonValue(task.result.hash));
        break;
      }
      case TaskState::Skipped: {
        ++skipped;
        line.set("status", JsonValue("skipped"));
        line.set("cached", JsonValue(task.result.cached));
        line.set("source_hash", JsonValue(task.result.source_hash));
        line.set("build_key", JsonValue(task.result.build_key));
        line.set("bytes", JsonValue(task.result.bytes));
        break;
      }
      case TaskState::Failed: {
        ++failures;
        line.set("status", JsonValue("failed"));
        line.set("rule", JsonValue(task.error.rule));
        line.set("error", JsonValue(task.error.message));
        std::fprintf(stderr, "engine-content: %s: %s\n", task.error.rule,
                     task.error.message.c_str());
        break;
      }
    }
    print_json(line);
  }

  // A line per derived output, in manifest order, and a count per step. Its failures fail the
  // command as a mesh's do.
  JsonValue step_counts = JsonValue::object();
  for (const DerivedStep* step : steps) {
    JsonValue counts = JsonValue::object();
    counts.set("built", JsonValue(0u));
    counts.set("skipped", JsonValue(0u));
    counts.set("failed", JsonValue(0u));
    step_counts.set(step->name, std::move(counts));
  }
  u32 derived_failures = 0;
  for (const DerivedTask& task : derived) {
    JsonValue line = JsonValue::object();
    line.set("source", JsonValue(task.entry->source));
    line.set("path", JsonValue(task.path));
    line.set("step", JsonValue(task.step->name));
    const char* status = task.state == TaskState::Built     ? "built"
                         : task.state == TaskState::Skipped ? "skipped"
                                                            : "failed";
    line.set("status", JsonValue(status));
    JsonValue& count = step_counts[task.step->name][status];
    count = JsonValue(count.as_uint() + 1u);
    if (task.state == TaskState::Failed) {
      ++derived_failures;
      line.set("rule", JsonValue(task.error.rule));
      line.set("error", JsonValue(task.error.message));
      std::fprintf(stderr, "engine-content: %s: %s\n", task.error.rule, task.error.message.c_str());
    } else {
      line.set("source_hash", JsonValue(task.source_hash));
      line.set("build_key", JsonValue(task.build_key));
      line.set("bytes", JsonValue(task.bytes));
      if (task.state == TaskState::Built) {
        for (auto [key, value] : task.report.as_object())
          line.set(key, value);
        line.set("build_ms", JsonValue(task.build_ms));
      }
    }
    print_json(line);
  }
  failures += derived_failures;

  JsonValue summary = JsonValue::object();
  summary.set("built", JsonValue(built));
  summary.set("skipped", JsonValue(skipped));
  summary.set("failed", JsonValue(failures - derived_failures));
  if (!steps.empty()) summary.set("steps", std::move(step_counts));
  summary.set("textures", textures_json(texture_results, ~u32{0}, textures, true));
  summary.set("seconds", JsonValue(static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e9));
  print_json(summary);
  return failures == 0 && texture_failures == 0 && shape_failures == 0 ? k_exit_ok : k_exit_error;
}

int build_all_command(int argc, char** argv) {
  BuildAllCommandOptions options;
  Vector<std::string> positional;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--jobs") {
      if (!next_u32(argc, argv, i, options.jobs)) return k_exit_usage;
    } else if (a == "--page-bytes") {
      if (!next_u32(argc, argv, i, options.defaults.page_bytes)) return k_exit_usage;
    } else if (a == "--log") {
      if (!next_value(argc, argv, i, options.log_spec)) return k_exit_usage;
    } else if (a == "--ddc") {
      if (!next_value(argc, argv, i, options.ddc)) return k_exit_usage;
      options.ddc_named = true;
    } else if (a == "--no-textures") {
      options.textures = false;
    } else if (a == "--cache") {
      options.cache = true;
    } else if (a == "--strict") {
      options.strict = true;
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option for build-all");
    } else {
      positional.push_back(std::string(a));
    }
  }
  if (positional.size() != 1) return usage("build-all takes one manifest file");
  options.manifest = positional[0];
  if (options.cache && options.ddc.empty()) {
    options.ddc = geometry::find_ddc_root(platform::executable_directory());
    if (options.ddc.empty())
      return usage("--cache found no repository root above the executable; pass --ddc <dir>");
  }
  if (options.jobs > 4096) return usage("--jobs is 1..4096, or absent for one per CPU");

  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  if (!start_logging(stderr_sink, options.log_spec)) return k_exit_usage;
  const int code = build_all(options);
  log::remove_sink(&stderr_sink);
  return code;
}

// ---- texture ------------------------------------------------------------------------------------

f64 ms_since(i64 start_ns) noexcept {
  return static_cast<f64>(time::monotonic_ns() - start_ns) / 1.0e6;
}

// A number JSON can hold: PSNR is infinite for an exact texture, and JSON has no infinity.
JsonValue finite_or_null(f64 value) {
  return std::isfinite(value) ? JsonValue(value) : JsonValue();
}

struct TextureCommandOptions {
  std::string input;
  std::string output;
  std::string log_spec;
  std::string ddc;
  texture::TextureBuildOptions build;
  u32 jobs = 0;
  bool cache = false;
};

// One image into a `.tex`: the same function the mesh build's texture step calls, with the options
// given on the command line instead of taken from a material slot, so a texture built here for the
// same bytes and options is the same bytes and the same cache entry.
void put_classes(JsonValue& summary, const Vector<u8>& record);  // below, beside `info`

int texture_command_run(const TextureCommandOptions& options) {
  const i64 start_ns = time::monotonic_ns();
  std::string bytes;
  const io::Status status = io::read_file(options.input, bytes);
  if (status != io::Status::Ok) {
    return failed("cannot read '" + options.input + "': " + io::status_name(status));
  }
  const std::span<const u8> encoded(reinterpret_cast<const u8*>(bytes.data()), bytes.size());
  const u64 source_hash = hash_bytes(encoded.data(), encoded.size());
  const u64 key = texture::texture_cache_key(source_hash, options.build);
  std::string output = options.output;
  if (options.cache) {
    output = texture::texture_cache_path(options.ddc, key);
    const io::Status made = io::make_directories(io::parent_path(output));
    if (made != io::Status::Ok) {
      return failed("cannot create the cache directory '" + std::string(io::parent_path(output)) +
                    "': " + io::status_name(made));
    }
  }
  jobs::JobSystem pool(job_config(options.jobs));
  texture::TextureData data;
  texture::TextureBuildReport report;
  std::string error;
  if (!texture::build_texture_from_encoded(encoded, options.build, data, &pool, &error, &report))
    return failed(std::string(k_rule_texture_build) + ": '" + options.input + "': " + error);
  if (!texture::write_texture_file(output, data, &error))
    return failed("output.unwritable: " + error);
  io::FileInfo info;
  const u64 written = io::stat_file(output, info) == io::Status::Ok ? info.size : 0;

  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(output));
  summary.set("cached", JsonValue(options.cache));
  summary.set("source", JsonValue(options.input));
  summary.set("source_bytes", JsonValue(static_cast<u64>(bytes.size())));
  summary.set("source_channels", JsonValue(data.source_channels));
  summary.set("source_hash", JsonValue(data.source_hash));
  summary.set("build_key", JsonValue(data.build_key));
  summary.set("format", JsonValue(texture::texture_format_name(data.format)));
  summary.set("color_space", JsonValue(texture::color_space_name(data.color_space)));
  summary.set("normal_map", JsonValue((data.flags & texture::k_texture_normal_map) != 0));
  summary.set("has_alpha", JsonValue((data.flags & texture::k_texture_has_alpha) != 0));
  summary.set("width", JsonValue(data.width));
  summary.set("height", JsonValue(data.height));
  summary.set("levels", JsonValue(data.levels.size()));
  // A mask's coverage, level by level, as the GPU will read it (decoded): the share of the
  // filtered surface at the cutoff, which the build holds to level 0's, and the share of texels,
  // which a nearest sampler would draw. An author reads level 0's to know how opaque the image is.
  if ((data.flags & texture::k_texture_alpha_coverage) != 0) {
    JsonValue mask = JsonValue::object();
    mask.set("cutoff", JsonValue(u32{options.build.alpha_cutoff}));
    JsonValue filtered = JsonValue::array();
    JsonValue texels = JsonValue::array();
    Vector<u8> decoded;
    for (u32 i = 0; i < data.levels.size(); ++i) {
      const texture::TextureFileLevel& level = data.levels[i];
      if (!texture::decode_level(data.format, data.level_bytes(i), level.width, level.height,
                                 decoded, nullptr)) {
        break;
      }
      const std::span<const u8> rgba(decoded.data(), decoded.size());
      filtered.push_back(JsonValue(texture::alpha_coverage_filtered(
          rgba, level.width, level.height, options.build.alpha_cutoff, options.build.edge_x,
          options.build.edge_y)));
      texels.push_back(JsonValue(
          texture::alpha_coverage(rgba, level.width, level.height, options.build.alpha_cutoff)));
    }
    mask.set("coverage", std::move(filtered));
    mask.set("texel_share", std::move(texels));
    summary.set("mask", std::move(mask));
  }
  summary.set("block_bytes", JsonValue(data.data.size()));
  summary.set("bytes", JsonValue(written));
  summary.set("psnr", finite_or_null(report.psnr));
  summary.set("max_error", JsonValue(report.max_error));
  JsonValue ms = JsonValue::object();
  ms.set("decode", JsonValue(report.decode_ms));
  ms.set("mips", JsonValue(report.mip_ms));
  ms.set("encode", JsonValue(report.encode_ms));
  ms.set("total", JsonValue(ms_since(start_ns)));
  summary.set("ms", std::move(ms));
  summary.set("jobs", JsonValue(pool.worker_count(jobs::Pool::Performance)));
  summary.set("hash", JsonValue(texture::texture_file_hash(data)));
  put_classes(summary, data.content_classes);
  print_json(summary);
  return k_exit_ok;
}

int texture_command(int argc, char** argv) {
  TextureCommandOptions options;
  Vector<std::string> positional;
  bool srgb_given = false;
  bool linear_given = false;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--format") {
      std::string value;
      if (!next_value(argc, argv, i, value)) return k_exit_usage;
      if (!texture::parse_format_choice(value, options.build.format))
        return usage("--format is auto, bc1, bc3, bc4, bc5, bc7 or rgba8");
    } else if (a == "--srgb") {
      srgb_given = true;
      options.build.color_space = texture::ColorSpace::srgb;
    } else if (a == "--linear") {
      linear_given = true;
      options.build.color_space = texture::ColorSpace::linear;
    } else if (a == "--normal") {
      options.build.normal_map = true;
    } else if (a == "--no-mips") {
      options.build.mips = false;
    } else if (a == "--alpha-cutoff") {
      // The image as a material that tests its alpha at this cutoff builds it (texture.md,
      // "Alpha-tested masks"): the same bytes and cache entry as the mesh build's texture step.
      // The 8-bit code the test reads: 128 for a material's cutoff of 0.5 (`alpha_cutoff_code`).
      u32 code = 0;
      if (!next_u32(argc, argv, i, code)) return k_exit_usage;
      if (code < 1 || code > 255) return usage("--alpha-cutoff is the 8-bit code, 1 to 255");
      options.build.alpha_cutoff = static_cast<u8>(code);
    } else if (a == "--wrap") {
      std::string value;
      if (!next_value(argc, argv, i, value)) return k_exit_usage;
      const usize comma = value.find(',');
      const std::string across = value.substr(0, comma);
      const std::string down = comma == std::string::npos ? across : value.substr(comma + 1);
      if (!texture::parse_edge_mode(across, options.build.edge_x) ||
          !texture::parse_edge_mode(down, options.build.edge_y)) {
        return usage("--wrap is clamp, repeat or mirror, or two of them: <across>,<down>");
      }
    } else if (a == "--jobs") {
      if (!next_u32(argc, argv, i, options.jobs)) return k_exit_usage;
    } else if (a == "--log") {
      if (!next_value(argc, argv, i, options.log_spec)) return k_exit_usage;
    } else if (a == "--ddc") {
      if (!next_value(argc, argv, i, options.ddc)) return k_exit_usage;
    } else if (a == "--cache") {
      options.cache = true;
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option for texture");
    } else {
      positional.push_back(std::string(a));
    }
  }
  if (srgb_given && linear_given) return usage("--srgb and --linear are each other's opposite");
  // A normal map is data whatever else was said, and saying --srgb of one is a mistake worth
  // naming rather than quietly overriding.
  if (options.build.normal_map && srgb_given) return usage("a --normal map is --linear data");
  if (options.build.normal_map) options.build.color_space = texture::ColorSpace::linear;
  if (positional.size() != (options.cache ? 1u : 2u)) {
    return usage(options.cache ? "texture --cache takes an input image and no output file"
                               : "texture takes an input image and an output file");
  }
  options.input = positional[0];
  if (!options.cache) options.output = positional[1];
  if (options.cache && options.ddc.empty()) {
    options.ddc = geometry::find_ddc_root(platform::executable_directory());
    if (options.ddc.empty())
      return usage("--cache found no repository root above the executable; pass --ddc <dir>");
  }
  if (options.jobs > 4096) return usage("--jobs is 1..4096, or absent for one per CPU");
  texture::TextureFormat resolved = texture::TextureFormat::bc7;
  std::string why;
  // The source's channel count is not known until it is read; this catches the combinations that
  // are wrong whatever it is (BC4 or BC5 asked for as sRGB colour).
  if (options.build.format != texture::FormatChoice::automatic &&
      !texture::resolve_texture_format(options.build, 4, resolved, &why)) {
    return usage(why.c_str());
  }

  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  if (!start_logging(stderr_sink, options.log_spec)) return k_exit_usage;
  const int code = texture_command_run(options);
  log::remove_sink(&stderr_sink);
  return code;
}

// ---- info ------------------------------------------------------------------------------------

// `info` on a `.tex`: the header, the section table with each payload's hash (so two textures can
// be compared section by section, as two containers can), and what the texture is.
int texture_info(const std::string& path) {
  std::string file;
  const io::Status status = io::read_file(path, file);
  if (status != io::Status::Ok) {
    return failed("cannot read '" + path + "': " + io::status_name(status));
  }
  const std::span<const u8> bytes(reinterpret_cast<const u8*>(file.data()), file.size());
  texture::TextureData data;
  std::string error;
  if (!texture::read_texture_file_memory(bytes, data, &error)) return failed(error);
  texture::TextureFileHeader header;
  Vector<texture::TextureFileSection> records;
  if (!texture::read_texture_file_table(bytes, header, records, &error)) return failed(error);

  JsonValue sections = JsonValue::array();
  for (const texture::TextureFileSection& section : records) {
    JsonValue entry = JsonValue::object();
    entry.set("kind", JsonValue(section.kind));
    entry.set("name", JsonValue(texture::texture_section_name(section.kind)));
    entry.set("element_size", JsonValue(section.element_size));
    entry.set("element_count", JsonValue(section.element_count));
    entry.set("offset", JsonValue(section.offset));
    const u64 payload = u64{section.element_size} * section.element_count;
    if (section.offset <= file.size() && payload <= file.size() - section.offset)
      entry.set("hash", JsonValue(hash_bytes(file.data() + section.offset, payload)));
    sections.push_back(std::move(entry));
  }
  JsonValue levels = JsonValue::array();
  for (const texture::TextureFileLevel& level : data.levels) {
    JsonValue entry = JsonValue::object();
    entry.set("width", JsonValue(level.width));
    entry.set("height", JsonValue(level.height));
    entry.set("bytes", JsonValue(level.bytes));
    levels.push_back(std::move(entry));
  }
  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(path));
  summary.set("kind", JsonValue("texture"));
  summary.set("version", JsonValue(header.version));
  summary.set("flags", JsonValue(header.flags));
  summary.set("total_bytes", JsonValue(header.total_bytes));
  summary.set("hash", JsonValue(header.content_hash));
  put_classes(summary, data.content_classes);
  summary.set("sections", std::move(sections));
  summary.set("format", JsonValue(texture::texture_format_name(data.format)));
  summary.set("color_space", JsonValue(texture::color_space_name(data.color_space)));
  summary.set("normal_map", JsonValue((data.flags & texture::k_texture_normal_map) != 0));
  summary.set("has_alpha", JsonValue((data.flags & texture::k_texture_has_alpha) != 0));
  summary.set("width", JsonValue(data.width));
  summary.set("height", JsonValue(data.height));
  summary.set("source_channels", JsonValue(data.source_channels));
  summary.set("block_bytes", JsonValue(data.data.size()));
  summary.set("levels", std::move(levels));
  summary.set("source_hash", JsonValue(data.source_hash));
  summary.set("build_key", JsonValue(data.build_key));
  print_json(summary);
  return k_exit_ok;
}

// A container's texture records, the ones that name a texture: which image, which slots, what the
// texture is built as, and — for an image the container carries — the key it is found under.
JsonValue texture_records_json(const geometry::ClusterFileData& data) {
  JsonValue rows = JsonValue::array();
  for (u32 i = 0; i < data.textures.size(); ++i) {
    const geometry::ClusterFileTexture& record = data.textures[i];
    if (record.options == 0) continue;
    JsonValue row = JsonValue::object();
    row.set("image", JsonValue(i));
    row.set("roles", JsonValue(record.roles));
    texture::TextureBuildOptions options;
    if (texture::unpack_texture_options(record.options, options)) {
      row.set("format", JsonValue(texture::format_choice_name(options.format)));
      row.set("color_space", JsonValue(texture::color_space_name(options.color_space)));
      row.set("normal_map", JsonValue(options.normal_map));
      row.set("mips", JsonValue(options.mips));
      row.set("edge_x", JsonValue(texture::edge_mode_name(options.edge_x)));
      row.set("edge_y", JsonValue(texture::edge_mode_name(options.edge_y)));
    } else {
      row.set("options", JsonValue(record.options));  // a newer build's word, shown as it is
    }
    row.set("key", JsonValue(record.key));
    row.set("source_hash", JsonValue(record.source_hash));
    rows.push_back(std::move(row));
  }
  return rows;
}

// **What a container costs before a scene loads it** (G14; texture.md, "Sized by the asset"): the
// file's bytes less the images it carries (the geometry and everything else the renderer keeps of
// it), and per image a material samples its size, the bytes its built texture's whole chain takes
// in the format its slots ask for (what a load uploads; a normal map's variance chain not
// counted), and the density its level 0 puts on the mesh: `texels_per_m` along the least stretched
// direction with all but 1% of the surface at least that dense (`texture::ImageDensity`), times
// the image's shorter side, at scale 1. An image whose file cannot be read reports no size, nor
// does any but a carried one with `image_files` false, which opens none. A material pack's that is
// not in the pack this program looks in, the repository's, is said to be `unresolved` by the name
// it was looked for under, and `unresolved_pack_images` counts them, so a `texture_bytes` short of
// them says so (G360). Beside them the least density over every triangle of every level
// (`texture::least_cluster_density`, what the texture bound holds a texture by; W445), and how many
// images it is 0 for: whole at every distance under that bound.
JsonValue cost_json(const geometry::ClusterFileData& data, u64 total_bytes, u64 image_bytes,
                    bool image_files) {
  JsonValue cost = JsonValue::object();
  cost.set("geometry_bytes", JsonValue(total_bytes - std::min(total_bytes, image_bytes)));
  Vector<texture::ImageDensity> density;
  texture::measure_cluster_density(data.mesh,
                                   {data.cluster_material.data(), data.cluster_material.size()},
                                   {data.materials.data(), data.materials.size()},
                                   {data.material_sampling.data(), data.material_sampling.size()},
                                   static_cast<u32>(data.image_paths.size()), density);
  Vector<f64> least;
  texture::least_cluster_density(data.mesh,
                                 {data.cluster_material.data(), data.cluster_material.size()},
                                 {data.materials.data(), data.materials.size()},
                                 {data.material_sampling.data(), data.material_sampling.size()},
                                 static_cast<u32>(data.image_paths.size()), least);
  const materials::Pack* pack = pack_of_container(data, platform::executable_directory());
  u32 unresolved = 0;
  for (u32 i = 0; i < data.image_paths.size(); ++i)
    unresolved += unresolved_pack_image(data, i, pack) ? 1u : 0u;
  JsonValue rows = JsonValue::array();
  u64 texture_bytes = 0;
  u32 at_zero = 0;
  for (u32 i = 0; i < data.textures.size() && i < density.size() && i < least.size(); ++i) {
    const geometry::ClusterFileTexture& record = data.textures[i];
    texture::TextureBuildOptions options;
    if (record.options == 0 || !texture::unpack_texture_options(record.options, options)) continue;
    JsonValue row = JsonValue::object();
    row.set("image", JsonValue(i));
    row.set("triangles", JsonValue(density[i].triangles));
    row.set("surface_m2", JsonValue(density[i].surface_m2));
    row.set("uv_area", JsonValue(density[i].uv_area));
    row.set("uv_per_m", JsonValue(density[i].uv_per_m));
    row.set("uv_per_m_mean", JsonValue(density[i].uv_per_m_mean));
    row.set("uv_per_m_least", JsonValue(least[i]));
    at_zero += least[i] > 0.0 ? 0u : 1u;
    // The bytes: carried in the container, or the file beside the source or in the pack.
    std::string file;
    std::span<const u8> bytes;
    if (i < data.images.size() && !data.images[i].bytes.empty()) {
      bytes = {data.images[i].bytes.data(), data.images[i].bytes.size()};
    } else if (const std::string path =
                   image_files ? container_image_file(data, i, pack) : std::string();
               !path.empty()) {
      if (io::read_file(path, file) == io::Status::Ok)
        bytes = {reinterpret_cast<const u8*>(file.data()), file.size()};
    }
    image::ImageInfo probe;
    texture::TextureFormat format = texture::TextureFormat::bc7;
    if (!bytes.empty() && image::probe_image(bytes, probe) &&
        texture::resolve_texture_format(options, probe.channels, format)) {
      u64 chain = 0;
      for (u32 w = probe.width, h = probe.height;;
           w = std::max(1u, w >> 1), h = std::max(1u, h >> 1)) {
        chain += texture::texture_level_bytes(format, w, h);
        if ((w == 1 && h == 1) || !options.mips) break;
      }
      texture_bytes += chain;
      const u32 shorter = std::min(probe.width, probe.height);
      row.set("width", JsonValue(probe.width));
      row.set("height", JsonValue(probe.height));
      row.set("format", JsonValue(texture::texture_format_name(format)));
      row.set("built_bytes", JsonValue(chain));
      row.set("texels_per_m", JsonValue(density[i].uv_per_m * static_cast<f64>(shorter)));
      row.set("texels_per_m_mean", JsonValue(density[i].uv_per_m_mean * static_cast<f64>(shorter)));
    } else if (unresolved_pack_image(data, i, pack)) {
      row.set("unresolved", JsonValue(data.image_paths[i]));
    }
    rows.push_back(std::move(row));
  }
  cost.set("texture_bytes", JsonValue(texture_bytes));
  cost.set("unresolved_pack_images", JsonValue(unresolved));
  cost.set("images", std::move(rows));
  cost.set("images_at_zero_density", JsonValue(at_zero));
  return cost;
}

// The class a container's section 54 or a texture's section 6 records (C62), as data, its ladders
// learned from the record itself, so `info` needs no categories file. Nothing for an unclassified
// file, whose line is what it was; a record that cannot be read says why.
void put_classes(JsonValue& summary, const Vector<u8>& record) {
  if (record.empty()) return;
  content_class::Categories categories;
  content_class::ContentClasses classes;
  Vector<content_class::MaterialClass> materials;
  std::string error;
  if (content_class::decode_classes(categories, std::span<const u8>(record.data(), record.size()),
                                    classes, error, &materials)) {
    summary.set("content_classes", content_class::classes_json(categories, classes, &materials));
    return;
  }
  JsonValue unreadable = JsonValue::object();
  unreadable.set("unreadable", JsonValue(error));
  summary.set("content_classes", std::move(unreadable));
}

int describe(const std::string& path, bool image_files) {
  // A clip, a texture or a container, told apart by the magic rather than by the file's name.
  int clip_code = k_exit_ok;
  if (content::clip_info(path, clip_code)) return clip_code;
  u8 magic[4] = {0, 0, 0, 0};
  u64 got = 0;
  if (io::read_file_range(path, 0, magic, sizeof(magic), got) == io::Status::Ok &&
      got == sizeof(magic) && texture::is_texture_file(std::span<const u8>(magic, sizeof(magic)))) {
    return texture_info(path);
  }
  std::string file;
  geometry::ClusterFileHeader header;
  Vector<geometry::ClusterFileSection> records;
  geometry::ClusterFileData data;
  std::string error;
  if (!load_container(path, file, header, records, data, error)) return failed(error);

  // The table is read straight from the bytes, so `info` reports the sections a newer build
  // wrote as well as the ones this build understands.
  JsonValue sections = JsonValue::array();
  for (const geometry::ClusterFileSection& section : records) {
    JsonValue entry = JsonValue::object();
    entry.set("kind", JsonValue(section.kind));
    entry.set("name", JsonValue(geometry::cluster_section_name(section.kind)));
    entry.set("element_size", JsonValue(section.element_size));
    entry.set("element_count", JsonValue(section.element_count));
    entry.set("offset", JsonValue(section.offset));
    // The payload's own hash, so two containers can be compared section by section: the header's
    // content hash covers every byte, the source path included, and that differs between two
    // machines that built the same mesh from two directories.
    const u64 payload = u64{section.element_size} * section.element_count;
    if (section.offset <= file.size() && payload <= file.size() - section.offset)
      entry.set("hash", JsonValue(hash_bytes(file.data() + section.offset, payload)));
    sections.push_back(std::move(entry));
  }

  const geometry::ClusterLodMesh& lod = data.mesh;
  JsonValue summary = JsonValue::object();
  summary.set("path", JsonValue(path));
  summary.set("pages", page_summary(data.pages));
  summary.set("version", JsonValue(header.version));
  summary.set("flags", JsonValue(header.flags));
  summary.set("total_bytes", JsonValue(header.total_bytes));
  summary.set("hash", JsonValue(header.content_hash));
  put_classes(summary, data.content_classes);
  summary.set("sections", std::move(sections));
  summary.set("clusters", JsonValue(lod.mesh.clusters.size()));
  summary.set("leaf_clusters",
              JsonValue(lod.level_cluster_counts.empty() ? 0u : lod.level_cluster_counts[0]));
  summary.set("triangles", JsonValue(lod.leaf_triangle_count));
  summary.set("lod_levels", JsonValue(lod.level_cluster_counts.size()));
  summary.set("vertices", JsonValue(lod.mesh.vertices.size()));
  summary.set("groups", JsonValue(lod.group_count));
  summary.set("materials", JsonValue(data.materials.size()));
  const geometry::ClusterImageSummary images = geometry::summarize_cluster_images(data);
  summary.set("images", JsonValue(images.count));
  summary.set("embedded_images", JsonValue(images.embedded));
  summary.set("deduplicated_images", JsonValue(images.deduplicated));
  summary.set("image_bytes", JsonValue(images.bytes));
  summary.set("textures", texture_records_json(data));
  summary.set("cost", cost_json(data, header.total_bytes, images.bytes, image_files));
  summary.set("morph_channels", JsonValue(lod.mesh.morph_channels.size()));
  summary.set("morph_deltas", JsonValue(lod.mesh.morph_delta_count));
  // The named parts (sections 56 to 58, G225): how many nodes of the source a pick can name, and
  // how many clusters are no part's; zero for a container with none.
  u32 unnamed_clusters = 0;
  for (const u32 part : data.cluster_named_part)
    unnamed_clusters += part == geometry::k_no_named_part ? 1u : 0u;
  summary.set("named_parts", JsonValue(data.named_parts.size()));
  summary.set("unnamed_clusters", JsonValue(data.named_parts.empty() ? 0u : unnamed_clusters));
  // A generated tree's impostor chain (section 38; flora.md, "The impostor chain"), only when it
  // has one: each authored level, what it stands for, its atlas and the error it switches at.
  if (!data.impostors.empty()) {
    JsonValue chain = JsonValue::array();
    // The sphere every transition of the chain carries (geometry.md, "Authored levels"), and where
    // each level switches in at 1080p with a 60-degree vertical field and a 1-pixel threshold:
    // error x cot(30 deg) x 540 + radius from the sphere's centre.
    const Vec4 sphere = geometry::authored_lod_sphere(lod, data.impostors[0].error);
    summary.set("impostor_sphere_m", JsonValue(static_cast<f64>(sphere.w)));
    for (const geometry::ClusterFileImpostor& r : data.impostors) {
      JsonValue level = JsonValue::object();
      level.set("kind", JsonValue(r.kind == 2u ? "tree" : "branch_group"));
      level.set("merge", JsonValue(r.merge));
      level.set("material", JsonValue(r.material));
      level.set("cards", JsonValue(r.groups));
      level.set("tile_px", JsonValue(r.tile_px));
      level.set("atlas_px", JsonValue(std::to_string(r.columns * r.tile_px) + "x" +
                                      std::to_string(r.rows * r.tile_px)));
      level.set("error_m", JsonValue(static_cast<f64>(r.error)));
      level.set("parallax_m", JsonValue(static_cast<f64>(r.parallax)));
      level.set("texel_m", JsonValue(static_cast<f64>(r.texel)));
      level.set("switch_1080p_m", JsonValue(static_cast<f64>(r.error) * 935.30743608719377 +
                                            static_cast<f64>(sphere.w)));
      // R91: the coverage error, the difference it was measured from, and the level's groups —
      // every card group switches on its own sphere (geometry.md, "An authored hierarchy") — with
      // where a group switches under the default foliage threshold, from its sphere's near side.
      level.set("coverage_m", JsonValue(static_cast<f64>(r.coverage)));
      level.set("difference", JsonValue(static_cast<f64>(r.difference)));
      f64 smallest = 0.0, largest = 0.0;
      u32 groups = 0;
      for (const geometry::ClusterLodDesc& d : lod.lod) {
        if (d.own_error != r.error) continue;
        const f64 radius = static_cast<f64>(d.own.w);
        smallest = groups == 0 || radius < smallest ? radius : smallest;
        largest = radius > largest ? radius : largest;
        ++groups;
      }
      level.set("group_radius_min_m", JsonValue(smallest));
      level.set("group_radius_max_m", JsonValue(largest));
      if (!data.lod_coverage.empty() && r.coverage > 0.0f) {
        const f64 geometric = static_cast<f64>(r.error) * 935.30743608719377;
        const f64 foliage = static_cast<f64>(r.coverage) * 935.30743608719377 /
                            static_cast<f64>(geometry::k_default_foliage_px);
        level.set("foliage_switch_1080p_m", JsonValue(foliage < geometric ? foliage : geometric));
      }
      chain.push_back(std::move(level));
    }
    summary.set("impostors", std::move(chain));
  }
  // The canonical vertex ids: how many (one per cluster vertex, or none) and what id space they
  // are in, which is what a file written beside this mesh checks before it names a vertex.
  summary.set("vertex_ids", JsonValue(lod.mesh.vertex_ids.size()));
  summary.set("vertex_id_source",
              JsonValue(geometry::vertex_id_source_name(lod.mesh.vertex_id_source)));
  summary.set("source_path", JsonValue(data.source_path));
  summary.set("source_hash", JsonValue(data.source_hash));
  summary.set("build_key", JsonValue(data.build_key));
  // What generated the mesh (section 34): a palm's container says what species and parameters it
  // is; an imported mesh's has none.
  if (!data.generator.empty()) {
    JsonValue generator = JsonValue::object();
    generator.set("name", JsonValue(data.generator));
    generator.set("kind", JsonValue(data.generator_kind));
    JsonValue params;
    generator.set("params", parse_json(data.generator_params, params).ok
                                ? std::move(params)
                                : JsonValue(data.generator_params));
    summary.set("generator", std::move(generator));
  }
  // The seat (section 42, G201): what a host seats an instance of a tree by.
  if (data.has_seat()) {
    JsonValue seat = JsonValue::object();
    seat.set("radius_m", JsonValue(data.seat.radius_m));
    seat.set("rim_y_m", JsonValue(data.seat.rim_y_m));
    seat.set("skirt_y_m", JsonValue(data.seat.skirt_y_m));
    summary.set("seat", std::move(seat));
  }
  // The leaf area (section 59, G304): what a stand of leaves draws of the canopy it stands for.
  if (data.has_leaf_area()) {
    JsonValue area = JsonValue::object();
    area.set("drawn", JsonValue(static_cast<f64>(data.leaf_area.drawn_centi) / 100.0));
    area.set("canopy", JsonValue(static_cast<f64>(data.leaf_area.canopy_centi) / 100.0));
    summary.set("leaf_area", std::move(area));
  }
  print_json(summary);
  return k_exit_ok;
}

int info(const std::string& path) { return describe(path, true); }
int info_no_image_files(const std::string& path) { return describe(path, false); }

// ---- stats ------------------------------------------------------------------------------------

// The metrics docs/plan/07-content-pipeline.md §7.3 wants a content build to report about what it
// produced (`content_build::container_stats`, which the protocol's `content.build` returns too):
// one JSON line on stdout, so a script can watch them move between builds, and the tables a person
// reads on stderr.
int stats(const std::string& path) {
  JsonValue summary;
  std::string human;
  std::string error;
  if (!content_build::container_stats(path, summary, human, error)) return failed(error);
  std::fwrite(human.data(), 1, human.size(), stderr);
  print_json(summary);
  return k_exit_ok;
}

// The fold census of a heightfield's container (geometry.md, "Heightfield levels never fold"): per
// DAG level, the triangles facing away from +y and the triangles overlapping another of their own
// cluster seen from above, on the builder's floats and on the 16-bit grid the rasterizers draw. A
// terrain level must show zero of both everywhere; on any other mesh the numbers mean nothing.
int folds(const std::string& path) {
  geometry::ClusterFileData data;
  std::string error;
  if (!geometry::read_cluster_file(path, data, &error)) return failed(error);
  constexpr Vec3 k_up{0.0f, 1.0f, 0.0f};
  Vector<geometry::LodFoldLevel> on_floats;
  Vector<geometry::LodFoldLevel> on_grid;
  if (!geometry::count_lod_folds(data.mesh, k_up, false, on_floats, &error)) return failed(error);
  const bool grid = data.mesh.mesh.quantized.size() >= data.mesh.mesh.vertices.size() * 3;
  if (grid && !geometry::count_lod_folds(data.mesh, k_up, true, on_grid, &error))
    return failed(error);
  const auto counts = [](const geometry::LodFoldLevel& level) {
    JsonValue row = JsonValue::object();
    row.set("upside_down", JsonValue(level.upside_down));
    row.set("overlapping", JsonValue(level.overlapping));
    row.set("folded_clusters", JsonValue(level.folded_clusters));
    return row;
  };
  JsonValue levels = JsonValue::array();
  geometry::LodFoldLevel total_floats;
  geometry::LodFoldLevel total_grid;
  for (u32 l = 0; l < on_floats.size(); ++l) {
    JsonValue row = JsonValue::object();
    row.set("level", JsonValue(l));
    row.set("clusters", JsonValue(on_floats[l].clusters));
    row.set("triangles", JsonValue(on_floats[l].triangles));
    row.set("floats", counts(on_floats[l]));
    if (grid) row.set("grid", counts(on_grid[l]));
    levels.push_back(std::move(row));
    total_floats.upside_down += on_floats[l].upside_down;
    total_floats.overlapping += on_floats[l].overlapping;
    total_floats.folded_clusters += on_floats[l].folded_clusters;
    if (grid) {
      total_grid.upside_down += on_grid[l].upside_down;
      total_grid.overlapping += on_grid[l].overlapping;
      total_grid.folded_clusters += on_grid[l].folded_clusters;
    }
  }
  JsonValue summary = JsonValue::object();
  summary.set("file", JsonValue(path));
  summary.set("clusters", JsonValue(data.mesh.mesh.clusters.size()));
  summary.set("floats", counts(total_floats));
  if (grid) summary.set("grid", counts(total_grid));
  summary.set("levels", std::move(levels));
  print_json(summary);
  return k_exit_ok;
}

// What a container draws by distance (geometry.md, "Loose islands: removed whole, the rest
// grown"): the cut the default thresholds select from 3 m to 1 km at 1080p and at 2160p (a 60
// degree field of view, the camera level with the mesh's centre), as clusters, triangles, and the
// share of the finest level's area and silhouette it keeps. A mesh of loose cards that sheds them
// shows it here as a share falling while every error stays under a pixel.
int cuts(const std::string& path) {
  geometry::ClusterFileData data;
  std::string error;
  if (!geometry::read_cluster_file(path, data, &error)) return failed(error);
  const geometry::ClusterLodMesh& lod = data.mesh;
  Vector<u32> cut;
  geometry::select_lod_raw(lod, 0.0f, cut);
  geometry::LodCutCover finest;
  if (!geometry::measure_lod_cover(lod, cut, finest, &error)) return failed(error);
  Vec3 lo = lod.mesh.vertices[0], hi = lo;
  for (const Vec3& p : lod.mesh.vertices) {
    lo = Vec3{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = Vec3{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  const Vec3 centre{(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f};
  const auto share = [](f64 part, f64 whole) { return whole > 0.0 ? part / whole : 0.0; };
  // The finest level's area by material, for the rows' shares by material.
  const u32 materials = data.materials.size();
  Vector<f64> finest_part(materials, 0.0);
  if (materials > 1 && data.cluster_material.size() == lod.mesh.clusters.size()) {
    for (u32 m = 0; m < materials; ++m) {
      Vector<u32> part_cut;
      for (const u32 c : cut)
        if (data.cluster_material[c] == m) part_cut.push_back(c);
      geometry::LodCutCover part;
      if (!part_cut.empty() && !geometry::measure_lod_cover(lod, part_cut, part, &error))
        return failed(error);
      finest_part[m] = part.area;
    }
  }
  JsonValue rows = JsonValue::array();
  for (const f32 height : {1080.0f, 2160.0f}) {
    for (const f32 distance : {3.0f, 10.0f, 30.0f, 100.0f, 300.0f, 1000.0f}) {
      geometry::LodView view;
      view.camera = Vec3{centre.x, centre.y, centre.z + distance};
      view.proj_scale = 1.7320508f * height * 0.5f;  // cot(30 degrees) * height / 2
      view.threshold_px = 1.0f;
      view.foliage_px = geometry::k_default_foliage_px;
      cut.clear();
      geometry::select_lod(
          lod, view, std::span<const u32>(data.lod_coverage.data(), data.lod_coverage.size()), cut);
      geometry::LodCutCover cover;
      if (!geometry::measure_lod_cover(lod, cut, cover, &error)) return failed(error);
      // The least of the three views' shares, over the views the finest level shows anything in:
      // a flat card seen along its own plane fills no pixel at any level, and counting that view
      // as a share of nothing lost made one card's silhouette read 0 %.
      f64 silhouette = 1.0;
      JsonValue views = JsonValue::array();  // along x, y and z, so a low share says which view
      for (u32 axis = 0; axis < 3; ++axis) {
        const f64 view_share = share(static_cast<f64>(cover.silhouette[axis]),
                                     static_cast<f64>(finest.silhouette[axis]));
        views.push_back(JsonValue(view_share));
        if (finest.silhouette[axis] == 0) continue;
        silhouette = std::min(silhouette, view_share);
      }
      JsonValue row = JsonValue::object();
      row.set("height", JsonValue(static_cast<u32>(height)));
      row.set("distance", JsonValue(static_cast<f64>(distance)));
      row.set("clusters", JsonValue(cover.clusters));
      row.set("triangles", JsonValue(cover.triangles));
      row.set("area_share", JsonValue(share(cover.area, finest.area)));
      row.set("silhouette_share", JsonValue(silhouette));
      row.set("silhouette_views", std::move(views));
      // The same by material, so a tree says which of its leaves and its wood a number is.
      if (materials > 1 && data.cluster_material.size() == lod.mesh.clusters.size()) {
        JsonValue parts = JsonValue::array();
        for (u32 m = 0; m < materials; ++m) {
          Vector<u32> part_cut;
          for (const u32 c : cut)
            if (data.cluster_material[c] == m) part_cut.push_back(c);
          geometry::LodCutCover part;
          if (!part_cut.empty() && !geometry::measure_lod_cover(lod, part_cut, part, &error))
            return failed(error);
          JsonValue entry = JsonValue::object();
          entry.set("material", JsonValue(m));
          entry.set("triangles", JsonValue(part.triangles));
          entry.set("area_share", JsonValue(share(part.area, finest_part[m])));
          parts.push_back(std::move(entry));
        }
        row.set("materials", std::move(parts));
      }
      rows.push_back(std::move(row));
    }
  }
  JsonValue summary = JsonValue::object();
  summary.set("file", JsonValue(path));
  summary.set("clusters", JsonValue(lod.mesh.clusters.size()));
  summary.set("levels", JsonValue(lod.level_cluster_counts.size()));
  summary.set("triangles", JsonValue(finest.triangles));
  summary.set("area", JsonValue(finest.area));
  summary.set("coverage_errors", JsonValue(!data.lod_coverage.empty()));
  // What each level of each material holds and admits to: its clusters and triangles, and the
  // median and the largest error its clusters' parents stand at (the terminal ones left out), so
  // a mesh whose errors climb faster than its triangles fall shows where.
  JsonValue level_rows = JsonValue::array();
  const bool by_material = data.cluster_material.size() == lod.mesh.clusters.size();
  for (u32 m = 0; m < (by_material ? materials : 1u); ++m) {
    for (u32 level = 0; level < lod.level_cluster_counts.size(); ++level) {
      u32 clusters = 0, triangles = 0;
      std::vector<f32> errors;
      for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
        if (lod.lod[c].level != level || (by_material && data.cluster_material[c] != m)) continue;
        ++clusters;
        triangles += lod.mesh.clusters[c].triangle_count;
        if (lod.lod[c].parent_error < geometry::k_lod_terminal_error)
          errors.push_back(lod.lod[c].parent_error);
      }
      if (clusters == 0) continue;
      std::sort(errors.begin(), errors.end());
      JsonValue row = JsonValue::object();
      row.set("material", JsonValue(m));
      row.set("level", JsonValue(level));
      row.set("clusters", JsonValue(clusters));
      row.set("triangles", JsonValue(triangles));
      row.set("refined", JsonValue(static_cast<u32>(errors.size())));
      row.set("parent_error_median",
              JsonValue(errors.empty() ? 0.0 : static_cast<f64>(errors[errors.size() / 2])));
      row.set("parent_error_max",
              JsonValue(errors.empty() ? 0.0 : static_cast<f64>(errors.back())));
      level_rows.push_back(std::move(row));
    }
  }
  summary.set("levels_by_material", std::move(level_rows));
  summary.set("cuts", std::move(rows));
  print_json(summary);
  return k_exit_ok;
}

// `no_image_files`: what `--no-image-files` runs in place of `run`, for a command that takes it.
int read_command(int argc, char** argv, const char* name, int (*run)(const std::string&),
                 int (*no_image_files)(const std::string&) = nullptr) {
  std::string log_spec;
  Vector<std::string> positional;
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--log") {
      if (!next_value(argc, argv, i, log_spec)) return k_exit_usage;
    } else if (a == "--no-image-files" && no_image_files != nullptr) {
      run = no_image_files;
    } else if (!a.empty() && a[0] == '-') {
      return usage("unknown option");
    } else {
      positional.push_back(std::string(a));
    }
  }
  if (positional.size() != 1) {
    const std::string message = std::string(name) + " takes one file";
    return usage(message.c_str());
  }

  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  if (!start_logging(stderr_sink, log_spec)) return k_exit_usage;
  const int code = run(positional[0]);
  log::remove_sink(&stderr_sink);
  return code;
}

// **`--tunable`, on any command and anywhere on its line** (F65; apps.md, "A tunable for any
// command"): taken out here, before a command reads its own flags, so the thirty parsers behind
// `main` need no arm each and none can read it another way. False when its value is missing.
bool take_tunable_flags(int& argc, char** argv, std::string& overrides) {
  int kept = 0;
  for (int i = 0; i < argc; ++i) {
    if (i == 0 || std::string_view(argv[i]) != "--tunable") {
      argv[kept++] = argv[i];
      continue;
    }
    std::string value;
    if (!next_value(argc, argv, i, value)) return false;
    tunables::add_override_flag(overrides, value);
  }
  argc = kept;
  return true;
}

}  // namespace

namespace engine::content {

JsonValue generated_textures(const geometry::ClusterFileData& data, const std::string& source,
                             const materials::Pack* pack, const std::string& ddc, u32& failures) {
  failures = 0;
  if (ddc.empty()) return textures_json(Vector<TextureResult>{}, ~u32{0}, false, true);
  Vector<TextureSource> sources;
  collect_texture_sources(data, io::parent_path(source), pack, sources);
  Vector<const TextureSource*> pointers;
  for (const TextureSource& s : sources)
    pointers.push_back(&s);
  const Vector<u32> mesh_of(pointers.size(), 0u);
  jobs::JobSystem pool(job_config(0));
  Vector<TextureResult> results;
  run_texture_step(std::span<const TextureSource* const>(pointers.data(), pointers.size()),
                   std::span<const u32>(mesh_of.data(), mesh_of.size()), ddc, pool, results);
  failures = report_texture_problems(results);
  return textures_json(results, ~u32{0}, true, true);
}

}  // namespace engine::content

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();  // ADR-0031, first statement
  std::string overrides;
  if (!take_tunable_flags(argc, argv, overrides)) return k_exit_usage;
  if (argc < 2) return usage(nullptr);
  const std::string_view command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    std::fputs(k_usage, stdout);
    return k_exit_ok;
  }
  if (command == "--version") {
    // The build stamp (cmake/EngineBuildStamp.cmake): tools/e10-harness.ps1 refuses to measure
    // with a binary built from an older commit than the source it reports.
    std::printf("{\"tool\":\"engine-content\",\"commit\":\"%s\",\"dirty\":%s}\n",
                build_stamp::commit(), build_stamp::dirty() ? "true" : "false");
    return k_exit_ok;
  }
  if (!tunables::apply_override_flags("engine-content", overrides, stderr)) return k_exit_usage;
  if (command == "build") return build_command(argc, argv);
  if (command == "build-all") return build_all_command(argc, argv);
  if (command == "texture") return texture_command(argc, argv);
  if (command == "info") return read_command(argc, argv, "info", info, info_no_image_files);
  if (command == "stats") return read_command(argc, argv, "stats", stats);
  if (command == "folds") return read_command(argc, argv, "folds", folds);
  if (command == "cuts") return read_command(argc, argv, "cuts", cuts);
  if (command == "tissue") return content::tissue_command(argc, argv);
  if (command == "limit-dump") return content::limit_dump_command(argc, argv);
  if (command == "normal-cases") return content::normal_cases_command(argc, argv);
  if (command == "ruins") return content::ruins_command(argc, argv);
  if (command == "ruins-kit") return content::ruins_kit_command(argc, argv);
  if (command == "ruins-block-kit") return content::ruins_block_kit_command(argc, argv);
  if (command == "static-kit") return content::static_kit_command(argc, argv);
  if (command == "town-kit") return content::town_kit_command(argc, argv);
  if (command == "piece-kit") return content::piece_kit_command(argc, argv);
  if (command == "alpha-merge") return content::alpha_merge_command(argc, argv);
  if (command == "terrain") return content::terrain_command(argc, argv);
  if (command == "terrain-synth" || command == "terrain-tiles" || command == "terrain-masks" ||
      command == "terrain-read")
    return content::tileset_command(argc, argv);
  if (command == "masks") return content::masks_check_command(argc, argv);
  if (command == "ground") return content::ground_command(argc, argv);
  if (command == "facts") return content::facts_command(argc, argv);
  if (command == "micromaps") return content::micromaps_command(argc, argv);
  if (command == "city") return content::city_command(argc, argv);
  if (command == "npcs") return content::npcs_command(argc, argv);
  if (command == "soil-cook") return content::soil_command(argc, argv);
  if (command == "flora") return content::flora_command(argc, argv);
  if (command == "rocks") return content::rocks_command(argc, argv);
  if (command == "channels") return content::channels_command(argc, argv);
  if (command == "falls") return content::falls_command(argc, argv);
  if (command == "flow") return content::flow_command(argc, argv);
  if (command == "landform") return content::landform_command(argc, argv);
  if (command == "matgen") return content::matgen_command(argc, argv);
  if (command == "routes") return content::routes_command(argc, argv);
  if (command == "bridges") return content::bridges_command(argc, argv);
  if (command == "dwelling") return content::dwelling_command(argc, argv);
  if (command == "village") return content::village_command(argc, argv);
  if (command == "cave-plan") return content::caves_command(argc, argv);
  if (command == "vine") return content::vine_command(argc, argv);
  if (command == "cover") return content::cover_command(argc, argv);
  if (command == "morphs") return content::morphs_command(argc, argv);
  return usage("unknown command");
}
