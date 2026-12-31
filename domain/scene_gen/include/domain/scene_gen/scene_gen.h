#pragma once

// Scene generators (docs/subsystems/scene_gen.md; ADR-0046): the registry the scene reader and the
// world ring look generators up in by the name a scene gives, and the two kinds a generator is.
//
// **Why a registry, and why here.** A scene names what generates part of it — its terrain's ground
// (`engine.scene.Terrain.provider`: the renderer's waves, the terrain capability's dunes) and its
// placements (`engine.scene.Scene.ruins`, `placements`: the ruins capability, the city) — and two
// modules that are not capabilities act on those names: the renderer's scene reader expands a
// scene, and the world capability's ring streams it a tile at a time. Before this module each
// generator reached them through an `#if` and a dependency declared only where the capability was
// configured (ADR-0037), which is the surface ADR-0027 decision 1 forbids and which grew by one per
// generator. So a generator registers a constant-initialized descriptor from its own source, a
// host links the capabilities its configuration has, and nothing below the host names one: the
// reader and the ring find a generator by name here, and refuse a name this executable does not
// carry with a sentence (`unknown_ground`, `unknown_placement`).
//
// **Two kinds, one order.** A *ground provider* is a function of position and time — a height, the
// floor a building stands on, a grid of itself at a spacing and the same grid at another time — and
// optionally the rings round a camera and the per-tile state a world keeps. A *placement generator*
// is a function of the scene entry, the world seed and a tile — `expand` the whole entry, `tile`
// one tile of it, which must agree — and its output is instances of named meshes with a tag. Ground
// is what placements stand on, so it is built first, and placements follow in the scene's order,
// each seeing the ground and nothing of another generator (the `Context`): every generator stays a
// function of (entry, seed, tile, ground), which is the per-tile determinism the ruins and the city
// rest on.
//
// **What it is not.** It carries no state beyond the table of descriptors, adds no seam for one
// capability to reach another, and costs nothing per frame: a lookup by name and a call through a
// function pointer per scene read or tile activation. A provider's per-point height is a call
// through a pointer too, which is why the grids — the mesh's, the time-lapse's, a ring's — are one
// call a block rather than one a point.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/footprint_list.h>
#include <domain/scene_gen/ground_masks.h>
#include <domain/scene_gen/seat.h>
#include <domain/scene_gen/site.h>
#include <domain/scene_gen/tile_source.h>

#include <limits>
#include <schemas/scene.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::jobs {
class JobSystem;
}

namespace engine::scene_gen {

// A tile of the world's grid: tile (x, z) covers [x, x + 1) * tile_size in world x and z (y up) —
// the cell the world ring, `ruins::TileCoord` and `city::TileCoord` name at the same size.
struct TileCoord {
  i32 x = 0;
  i32 z = 0;
  constexpr bool operator==(const TileCoord&) const = default;
};

// ---- the ground a placement stands on -----------------------------------------------------------

// The nearest whole millimetre to a coordinate in metres, halves up: the world's lattice is
// integer millimetres, and a position reaches it in f64 (ADR-0053). The terrain's own `to_mm`
// rounds a float32 metre the same way.
i64 nearest_mm(f64 metres) noexcept;

// A height in metres under a point given in **whole millimetres from the world's origin**: a plain
// function and a context, because a placement generator asks it a few dozen times a building and
// is in the domain layer, below whoever made the ground. The place is integers (ADR-0053;
// scene_gen.md, "Far from the origin"), which is what the ground's own lattice and the walker's
// queries speak (`GroundOps::height_mm`), so a building 10,000 km out is asked about the
// millimetre it stands on and not the metre a float32 holds there; and an integer the generators
// that decide in centimetres (the ruins, the city) reach exactly. The height is f64 so a ground
// with more than a float's worth of height can hand it over; every ground here answers a float.
using HeightFn = f64 (*)(const void* context, i64 x_mm, i64 z_mm) noexcept;

class TerrainSpaces;  // terrain_spaces.h

// The view of the scene's ground a placement generator is handed (`Context::ground`): the surface
// at the scene's time, and the **floor** — what a building stands on, the ground that does not move
// while the surface does (the dunes migrate over the interdune floor and bury what stands there;
// with the waves the two are the same). No surface is flat ground at 0: a scene with no terrain.
struct Ground {
  HeightFn surface_fn = nullptr;
  HeightFn floor_fn = nullptr;  // null: the surface
  const void* context = nullptr;
  // Borrow the same cooked mask level the tile source exposes. False propagates a cook error;
  // true with an invalid view means no masks, never an implicit uniform grass field.
  bool (*masks_fn)(const void*, GroundMasks&, std::string*) = nullptr;
  bool masks(GroundMasks& out, std::string* error = nullptr) const {
    out = {};
    return masks_fn == nullptr || masks_fn(context, out, error);
  }
  bool present() const noexcept { return surface_fn != nullptr; }
  f64 surface_mm(i64 x_mm, i64 z_mm) const noexcept {
    return surface_fn != nullptr ? surface_fn(context, x_mm, z_mm) : 0.0;
  }
  f64 floor_mm(i64 x_mm, i64 z_mm) const noexcept {
    return floor_fn != nullptr ? floor_fn(context, x_mm, z_mm) : surface_mm(x_mm, z_mm);
  }
  // Under a world position: its x and z to the nearest millimetre; its y is not read.
  f64 surface(WorldPos at) const noexcept { return surface_mm(nearest_mm(at.x), nearest_mm(at.z)); }
  f64 floor(WorldPos at) const noexcept { return floor_mm(nearest_mm(at.x), nearest_mm(at.z)); }
  // The spaces the scene declares under this ground (terrain_spaces.h; terrain.md, "Spaces under
  // the ground"; W323), for a reader that holds a **point**; null: none, or a ground whose readers
  // ask by place. Nothing above reads it. Only a host sets it, on the walker's view alone: the
  // generators' `Context::ground` has none. A reader of such a view that has no height to pass
  // reads the surface and asks nothing that reads this (`water::depth_at` does).
  const TerrainSpaces* spaces = nullptr;
};

// ---- what a generator sees ----------------------------------------------------------------------

// **An earlier entry's placement, as a later one is handed it** (ADR-0046 decision 4, "the
// placements it is handed in the declared order"; scene_gen.md, "Earlier placements"): a
// `Footprint` (exclusion.h, where it is declared so the exclusion can hold one): where it stands,
// in whole millimetres of the world, and how far its mesh reaches on the ground there — the radius
// of the mesh's bounds in the ground's plane, times its scale — which the host computes from the
// meshes it loaded, since a generator names its meshes by path and never reads another's. Since
// W98 a footprint may be a band or a polygon as well as a disc (scene_gen.md, "Footprints as
// shapes"); its disc then holds the whole shape, so a reader that knows only discs keeps clear.

// Everything a generator is handed besides its entry, and nothing of any other generator (ADR-0046
// decision 4). A generator that wants another's output asks the ground it is handed, never the
// registry — or reads `earlier`, which the host fills in the scene's order.
struct Context {
  // The scene's seed: its terrain's `seed`, 0 for a scene with none. An entry with a seed of its
  // own (a ruins scatter's) uses that; this is the one a generator with none of its own draws from.
  u64 world_seed = 0;
  // The world's tile edge, metres: a streamed world's ring tiles (`engine.scene.WorldRings`), which
  // a `tile` call's `TileCoord` is on and an entry's own grid must match. 32 outside a world.
  f32 tile_size = 32.0f;
  // What an entry's relative paths resolve against: the scene file's directory, or empty.
  std::string_view dir;
  // Where the entry is, for a sentence: "scene.json: ruins 0".
  std::string_view where;
  // **The derived-data root** a generator keeps its plans, recipes and meshes under: what the host
  // decided by the one rule (derived_root.h, `host_derived_root`; scene_gen.md, "The derived-data
  // root"; T119) — its `--ddc` or `render.load`'s `ddc`, else the scene's own, else the
  // repository's found from the executable, never the working directory. Every host fills it; a
  // generator handed an empty one refuses by name (`generator_derived_dir`) rather than guess.
  std::string_view ddc;
  // **Whether the host keeps derived data** (W458; scene_gen.md, "The derived-data root"): the
  // load's own `cache`, set by the scene file's readers and, for an entry a streamed world opens
  // again, from what its read was told (`renderer::StreamedPlacements::keep`, W459). False: this
  // load reads no derived data it could make itself and leaves no file, so a generator neither
  // looks under `ddc` nor writes or makes a directory there. A mesh or a recipe it would have
  // written is handed as its bytes (`PlacementMesh::stand_for_file`, and `beside` for a file read
  // with it), under the path it would have had; a plan or a solve of its own is made again and kept
  // in memory (a plan an entry names by its key is an input made ahead, and is still read); and a
  // file it would read while the scene stands is held instead. An empty `ddc` does not say this: it
  // only moves the files. The page names the one generator that does not ask it.
  bool keep = true;
  Ground ground;
  // **The moving ground** (scene_gen.md, "Context::stand"): the surface as it stands now, when a
  // host's ground has moved on from the scene's time (the dunes under a time-lapse). A generator
  // decides on `ground` — so a placement's place, turn and scale do not move with the sand — and
  // stands what stands on the surface on this: its height and its normal. Absent: `ground`.
  Ground stand;
  // **The placements the entries before this one made**, in the scene's order (ADR-0046 decision
  // 4, as built 2026-10-12): for `tile`, the earlier entries' placements of the same tile; for
  // `expand`, every earlier entry's whole read. Read-only, and part of what the generator's output
  // is a function of. Empty for the first entry, and for a host that hands none.
  std::span<const Footprint> earlier;
  // A streamed world's block (its rings, innermost first, and what each draws) and the ring a
  // `tile` call is for: what a generator with a representation per ring (the ruins' blocks near,
  // sections far) decides it by. Null and `k_no_ring` outside a streamed world, and for `expand`.
  const scene::WorldRings* world = nullptr;
  u8 ring = 0xFFu;
  // The job system's performance pool, made on first ask (a read of a few tiles never starts one):
  // `jobs()` is null when the caller offers none. The output of every generator is the same on any
  // number of threads.
  jobs::JobSystem* (*jobs_fn)(void* context) = nullptr;
  void* jobs_context = nullptr;
  jobs::JobSystem* jobs() const { return jobs_fn != nullptr ? jobs_fn(jobs_context) : nullptr; }
  // **Where nothing is placed** (G135; scene_gen.md, "Exclusion"): the scene's holes, channels and
  // water, built once by the host from the scene entry and read by every generator that chooses
  // candidate points on the ground. Null: nothing is excluded, and every answer below is the
  // unfiltered one, so a host that hands none (and a scene with none) places what it always did.
  const Exclusion* exclusion = nullptr;
  // Whether the point (whole millimetres) is excluded by any of the `kinds`.
  bool excluded_mm(i64 x_mm, i64 z_mm, u32 kinds = k_exclude_all) const noexcept {
    return exclusion != nullptr && exclusion->excluded_mm(ground, x_mm, z_mm, kinds);
  }
  // The density a bank leaves at the point, [k_riparian_floor, 1]; exactly 1 with none.
  f64 riparian_factor_mm(i64 x_mm, i64 z_mm) const noexcept {
    return exclusion != nullptr ? exclusion->riparian_factor_mm(x_mm, z_mm) : 1.0;
  }
  // **The site a placement reads** (G144; scene_gen.md, "The site"): elevation, slope, the
  // downslope direction, heat load, curvature and the distances to water at the point, built once
  // by the host from the scene's sky and water. Null: `Site::fallback()`, the default latitude and
  // no water, so a rule still reads the ground. A generator with no rule never asks.
  const Site* site = nullptr;
  SiteSample site_mm(i64 x_mm, i64 z_mm, u32 fields = k_site_all) const noexcept {
    return (site != nullptr ? *site : Site::fallback()).sample_mm(ground, x_mm, z_mm, fields);
  }
  // **The scene's formation** (R142; scene_gen.md, "The formation and the ground before its cuts";
  // `engine.scene.Scene.formation`, W85): the beds a rock solver reads its members, joints and
  // lithology from, the same record the ground's bands are shaded by, so a cliff, its scree and a
  // wall built of its stone agree without each entry repeating it. Null: the scene names none, and
  // `has_formation()` is how a generator that needs one refuses with a sentence.
  const scene::Formation* formation = nullptr;
  bool has_formation() const noexcept { return formation != nullptr; }
  // **The ground as it was before its channels were cut** (R142; the same section): what a solver
  // that *plans* the cuts stands its plan on, so a plan can be made again from the scene at load
  // instead of being pasted into it. Made on the first ask — a second provider of the terrain entry
  // less its cuts, which most generators never want — and `ground` itself for a scene with no cuts
  // or a host that offers none, where the two are the same surface.
  struct UncutGround {
    bool (*fn)(void* context, Ground& out) = nullptr;
    void* context = nullptr;
  } uncut_ground;
  Ground uncut() const {
    Ground before;
    return uncut_ground.fn != nullptr && uncut_ground.fn(uncut_ground.context, before) ? before
                                                                                       : ground;
  }
  // **What is large enough to keep in this ring** (W84; scene_gen.md, "The scale a ring keeps"):
  // for each mesh `meshes` listed, in its order, the least scale (the largest axis's) at which a
  // placement of it is still seen from the ring's nearest point. A generator with a distance rule
  // of its own, which places a kind to a distance and no farther, keeps a placement at or over it
  // past that distance, and says the ring's `representation` is another where that changes what
  // the tile holds. Empty, which is the default and every host's but a world's that asks for it:
  // the generator's own rule alone. A generator with no such rule never reads it.
  std::span<const f32> kept_scale;
  // The least scale kept of mesh `mesh`: infinity, no scale, where the host says none.
  f32 kept_scale_of(u32 mesh) const noexcept {
    return mesh < kept_scale.size() ? kept_scale[mesh] : std::numeric_limits<f32>::infinity();
  }
};
inline constexpr u8 k_no_ring = 0xFFu;

// ---- placements ---------------------------------------------------------------------------------

// **The band a mesh's placements hand over in, declared by size** (G246;
// docs/experiments/sward-band-by-leaf-width.md): a mesh whose finest feature is `w` metres wide and
// is to hand over where that feature covers `n` pixels says `pixel_m = w / n`, the size one pixel
// covers at the band's centre, and `fade`, the band's width as a share of the centre's distance.
// The host turns it into metres with its projection. `pixel_m` 0, the default, is the host's own
// band. It is a property of the mesh and of no kind of thing, so any generator may declare it; a
// patch's near and far forms must declare the same one, or the two would leave a gap or a double
// cover between them. It is read for the placements that carry a hand-off role. One file declared
// under two bands is two scene meshes; a recipe is one mesh however many hand it, in the first's.
struct HandoffBand {
  f32 pixel_m = 0.0f;
  f32 fade = 0.0f;
  friend bool operator==(const HandoffBand&, const HandoffBand&) = default;
};

// **`PlacementMesh::reach` of a mesh whose bytes stand in place of its file** (W459): the host
// measures it from the built mesh, as it does a file's, so the entries after it are handed the
// same footprints whether the load keeps derived data or not. Any reach under zero says so.
inline constexpr f32 k_reach_measured = -1.0f;

// A mesh a placement instances: a path the reader resolves through the derived-data cache as it
// does any scene mesh (glTF, GLB or `.clusters`), the name a summary knows it by, and the content
// hash its bytes must have (0: unchecked).
//
// **A mesh a solver makes is handed as its recipe, not written** (R142; scene_gen.md, "A tile's
// meshes"): `recipe` is the bytes of the mesh generator's file `path` names
// (`<anything>.<generator>.json`, domain/assets/mesh_generator.h), and with it nothing is read
// from disk — `path` is then where the file *would* be, which is what its relative image paths
// resolve against and what a sentence calls it. The host builds it through the mesh generator
// registry and the derived-data cache, keyed by what the recipe says (the generator's
// `source_hash`), so the same recipe handed by two tiles, two runs or two hosts is one cache entry
// and one resident mesh. `reach` is how far the mesh reaches on the ground from its own origin,
// metres at scale 1: the generator says it, because a later entry is handed this placement's
// footprint (`Context::earlier`) before any host has built the mesh; 0 is a point. It is read for
// a mesh with a recipe only — a file's reach is measured from the file.
//
// **A `.glb` is handed the same way by a host that keeps nothing** (`Context::keep`, W458): `path`
// ends in `.glb` and `recipe` is that file's bytes, which the load imports as it would the file.
// `beside` is then the bytes of the file that stands beside the mesh under its name, for a mesh
// that has one (the water's `.depth`); empty when it was written, or there is none. So is a
// recipe a generator would have written (W459): `stand_for_file` hands either.
//
// **It has a constructor, so a generator that names a file writes `{path, name, hash}` and is
// whole.** As an aggregate, the two members a recipe added made every such three-value initialiser
// in the tree — the sward's, the wetland's, the litter's — a missing-field error on Clang and GCC
// (`-Wmissing-field-initializers`; MSVC says nothing), in files that had nothing to say about a
// recipe. The arguments past the name default to what a file's mesh has.
//
// **`finest_only`: the mesh draws at its finest level at any threshold** (W226; scene_gen.md, "A
// mesh drawn at its finest level"): the reader builds its file at one level
// (`geometry::ClusterLodOptions::finest_only`), under a cache key of its own. For a mesh whose
// coarse levels' errors do not say what they lose — a rest pose another pass moves, which a
// simplifier measures as flat — so any generator may set it; the reader honours it where it
// builds a DAG from a glTF, a `.glb` handed as its bytes included, and nowhere else (a `.clusters`
// file and a mesh generator's recipe are built as they say).
//
// **`leaf_width_m`: how wide the mesh's blades are drawn** (G366; renderer.md, "How wide a blade
// is"), metres at scale 1, for a mesh posed as a field; 0, the default, says nothing. A mesh knows
// its vertices and not which of them span a blade, and a far form's strips are wider than the
// blades they stand for, so the generator says it, on the near and the far forms alike. It changes
// no picture by itself. One file under two widths is one scene mesh, in the first's.
struct PlacementMesh {
  std::string path;
  std::string name;
  u64 hash = 0;
  std::string recipe;
  f32 reach = 0.0f;
  bool finest_only = false;
  HandoffBand handoff;  // G246: the band its placements with a hand-off role carry
  std::string beside;   // W458: the bytes of the file beside a `.glb` handed as its bytes
  f32 leaf_width_m = 0.0f;

  PlacementMesh() = default;
  PlacementMesh(std::string mesh_path, std::string mesh_name, u64 mesh_hash = 0,
                std::string mesh_recipe = {}, f32 mesh_reach = 0.0f)
      : path(std::move(mesh_path)),
        name(std::move(mesh_name)),
        hash(mesh_hash),
        recipe(std::move(mesh_recipe)),
        reach(mesh_reach) {}

  // The bytes `path`'s file would have had, for a host that keeps nothing (`Context::keep`;
  // W459). Its reach is measured, as the file's would have been.
  void stand_for_file(std::string bytes) {
    recipe = std::move(bytes);
    reach = k_reach_measured;
  }
};

// One instance: a mesh, where it stands in the world and how it is turned and scaled there, and a
// tag the generator gives it and the host may read (the ruins' 1 is rubble: a debris member or a
// fallen block, what engine-view's handover pass splits a pop by). A mesh's materials are its own,
// as every scene instance's are. 72 bytes, 8-aligned (tests/size_table.cpp): 64 until G301 gave
// it `lift`.
//
// **The position is a `WorldPos`** (ADR-0053; scene_gen.md, "Far from the origin"): the f64 point
// the mesh's frame stands at, which a reader composes with the mesh's fit in f64 and hands to the
// GPU as a cell and a local (`renderer::instance_translation`), so a placement lands within 2 µm of
// where its generator put it anywhere a cell reaches. Until 2026-10-06 it was a float32
// `Transform3`, an absolute position that 420 km out was on a 3.1 cm grid and 10,000 km out on a
// metre's, and two pieces a generator laid to touch opened a gap of up to a float's step. The
// rotation and the scale are the mesh's own frame and stay float32.
struct Placement {
  WorldPos position{};
  Quat rotation = Quat::identity();
  Vec3 scale = Vec3::one();
  u32 mesh = 0;
  u8 tag = 0;
  // **The hand-off role** (G136; renderer.md, "The hand-off by distance"): a generator that places
  // one thing as two forms near the camera — the sward's patch, as its near form and its card —
  // names each `k_handoff_near` or `k_handoff_far`, and the renderer hands one to the other across
  // a band of distance instead of at the tile's edge. 0 for everything else. It sits in padding.
  // Bits 2-6 carry the sward's density share (G272, `k_handoff_thin_mask` below) and bit 7 its
  // painted edge (G278, `k_handoff_edge`): read the role through `handoff_role`.
  u8 handoff = 0;
  // **How it collides** (W206; scene_collision.md, "How an instance collides"): 0, by its mesh's
  // proxy, which every generator's placement does; `n`, the scene's declared body `n - 1`
  // (`renderer::SceneData::colliders`), which only the `authored` generator sets, from its
  // instance's `Instance.collision`. In the two bytes of padding after `handoff`.
  u16 collider = 0;
  // A stable name the generator gives the placement within its entry, 0 for none: the same
  // whenever and in whatever order its tile comes in (the `authored` generator's, its place in the
  // scene file's own list plus one). It sits in what was padding, so the struct is 64 bytes still.
  u32 id = 0;
  // **Its base lifted onto the ground** (G301; docs/experiments/sward-on-steep-slopes.md): a
  // vertical shear of the placed mesh, every point raised by `lift.x() * x + lift.z() * z` of its
  // offset from the position (world metres), applied after the rotation and scale. A generator
  // whose instance stands on ground steeper than the plane its rotation lays its base on (the
  // sward's patch past its tilt cap) names the rest of the ground's gradient here, so the base
  // meets the ground without the blades leaning further. Zero for every other placement, which is
  // then drawn as it always was. It took the struct from 64 bytes to 72: it had no padding left.
  GroundSlope lift{};
  // The rotation and scale as a transform with no translation: what a reader turns the mesh's fit
  // by, in float32 at the size of the mesh, before it adds `position` in f64.
  Transform3 turn() const noexcept { return Transform3{Vec3{}, rotation, scale}; }
};

inline constexpr u8 k_handoff_near = 1;
inline constexpr u8 k_handoff_far = 2;
// **The density share** (G272; grass-sward.md, "Classes that meet within a cell"): `handoff`'s
// bits 0-1 are the role above and bits 2-6 a thinning code `c` the renderer keeps
// `(31 - c) / 31` of the patch's parts by (`gfx::InstanceDesc::band`'s same five bits), so a cell
// drawn from a density class above its painted density thins towards it. 0 for everything else.
inline constexpr u8 k_handoff_role_mask = 3;
inline constexpr u8 k_handoff_thin_shift = 2;
inline constexpr u8 k_handoff_thin_mask = 31u << k_handoff_thin_shift;
constexpr u8 handoff_role(u8 handoff) noexcept { return handoff & k_handoff_role_mask; }
constexpr u32 handoff_thinning(u8 handoff) noexcept {
  return static_cast<u32>(handoff & k_handoff_thin_mask) >> k_handoff_thin_shift;
}
// **A painted edge across the cell** (G278; grass-sward.md, "A painted edge that is not the cell
// grid"): bit 7 of `handoff`, set where a painted edge (a trail's) crosses a 1 m cell. Its five
// thinning bits are then the edge's code (`edge_share`), not an even share: the renderer keeps a
// part by where its root stands across the line, so the kept parts follow the paint inside the
// cell; the sward turns the patch a quarter turn at a time so that the line meets the paint's.
// `gfx::k_band_edge` carries it to the record.
inline constexpr u8 k_handoff_edge = 1u << 7;
// The edge's feather across its line, metres: the walked meadow's mask step, over which its paint
// climbs from none to full.
inline constexpr f32 k_edge_feather_m = 0.5f;
// The share an edge cell keeps at (`x`, `z`) of its patch's own frame (metres, the 1 m square's
// centre at the origin), from its five-bit `code`: bit 4 the amplitude (1, whole; 0, two thirds),
// bit 3 the line's direction (0 across the patch's x, 1 across its diagonal x + z), bits 0-2 the
// line's place, an eighth of the square's reach a step from nearly all kept (0) to nearly none
// (7); the kept side is the one the direction points to, the share falling to none over the
// feather. `gfx::handoff_density_at` and scene.slang's, operation for operation.
constexpr f32 edge_share(u32 code, f32 x, f32 z) noexcept {
  const bool diagonal = (code & 8u) != 0;
  const f32 amplitude = (code & 16u) != 0 ? 1.0f : 0.6666667f;
  const f32 along = diagonal ? (x + z) * 0.70710678f : x;
  const f32 reach = diagonal ? 0.70710678f : 0.5f;
  const f32 line = reach * (static_cast<f32>(2u * (code & 7u)) - 7.0f) * 0.125f;
  const f32 keep = 0.5f + (along - line) * (1.0f / k_edge_feather_m);
  return amplitude * (keep < 0.0f ? 0.0f : (keep > 1.0f ? 1.0f : keep));
}

// **A cell's paint below the cell** (G308; docs/experiments/sward-brush-paint.md, "How a shared
// patch is cut below the cell"): where the paint is not even across a shared patch's square, the
// sward hands the share of the patch's class the paint asks for at each texel of a block over the
// square in the patch's own frame (its mesh space: texel (i, j) centred at x = (i + 0.5) pitch -
// half, z likewise), read at the tile build from the paint at that texel's world point. It replaces
// G278's one coded line and G282's cover beneath for that patch (its `handoff` carries neither), so
// an edge of any shape is laid at the block's pitch. The placement's own record is unchanged
// (`Placement` is full): the block names it by its index in `Placements::instances`. Written by the
// sward behind `SwardPlacements.paint_blocks` (off); since stage 2 (2026-12-20) the patch's own
// thinning code is the block's mean, which a reader with no block draws, and a read-whole scene's
// blocks reach the pool pass and the cull (`gfx::paint_pool_share`, its mirror below).
inline constexpr f32 k_paint_block_pitch_m = 0.125f;
inline constexpr u32 k_paint_block_max_side = 16;  // a 2 m cell at the pitch
struct PaintBlock {
  u32 instance = 0;   // the placement it lays: an index of `Placements::instances`
  f32 half_m = 0.5f;  // the square's half-extent in the patch's frame, metres
  u32 side = 8;       // texels a side, 2..k_paint_block_max_side
  // The share of the patch's class, of 255, rows of x in order of z.
  u8 share[k_paint_block_max_side * k_paint_block_max_side]{};
};
// The share a block lays at (`x`, `z`) of its patch's own frame: bilinear between the texels'
// centres and clamped to them (a root never leaves its cell, so the outer half-texel takes its
// texel's value). `gfx::paint_pool_share` and scene.slang's mirror it operation for operation.
inline f32 paint_block_share(const PaintBlock& block, f32 x, f32 z) noexcept {
  const f32 per = static_cast<f32>(block.side) / (2.0f * block.half_m);
  const f32 last = static_cast<f32>(block.side - 1u);
  f32 tx = (x + block.half_m) * per - 0.5f;
  f32 tz = (z + block.half_m) * per - 0.5f;
  tx = tx < 0.0f ? 0.0f : (tx > last ? last : tx);
  tz = tz < 0.0f ? 0.0f : (tz > last ? last : tz);
  u32 ix = static_cast<u32>(tx), iz = static_cast<u32>(tz);
  if (ix > block.side - 2u) ix = block.side - 2u;
  if (iz > block.side - 2u) iz = block.side - 2u;
  const f32 fx = tx - static_cast<f32>(ix), fz = tz - static_cast<f32>(iz);
  const u32 at = iz * block.side + ix;
  const f32 s00 = static_cast<f32>(block.share[at]), s10 = static_cast<f32>(block.share[at + 1u]);
  const f32 s01 = static_cast<f32>(block.share[at + block.side]);
  const f32 s11 = static_cast<f32>(block.share[at + block.side + 1u]);
  return ((s00 * (1.0f - fx) + s10 * fx) * (1.0f - fz) + (s01 * (1.0f - fx) + s11 * fx) * fz) *
         (1.0f / 255.0f);
}

// What a generator made. `expand` fills `meshes` with what its instances index.
//
// **`tile` hands its meshes with its placements** (R142; scene_gen.md, "A tile's meshes"): a
// tile's placement indexes one list, the generator's resident meshes first (its `meshes` entry's,
// possibly none) and then this call's `meshes` — index `resident + k` is `meshes[k]` — so a mesh
// only this tile draws is named here and nowhere else, and exists on no host before the tile does.
// A host keeps each by reference: built when the first tile that names it activates, resident while
// any tile held names it, and let go after the last (world.md, "A tile's meshes: residency by
// reference"). What a tile hands must be what `expand` lists for the same placements, recipe for
// recipe, since a scene read whole is the same scene.
//
// **The shapes it occupies** (R144; scene_gen.md, "The shapes a tile occupies"): the third list of
// a hand-over, beside the placements and the meshes — what of the ground the entry's things stand
// on that is not a placement's bounds: a tread's bands, a wall's foot, a pad's or a cave mouth's
// apron's polygon (`Footprint`, whole millimetres). The host adds them to the exclusion the
// entries after this one are handed (`Exclusion::add_footprints`, so `Context::excluded_mm`
// answers by the shape) and to their `Context::earlier`, after the placements' discs. `expand`
// hands every shape of the entry; `tile` every shape that reaches the tile or stands within the
// reach a later entry may ask about it, so a point of the tile gets the whole read's answer. The
// list owns a polygon's points (`FootprintList`), so a generator hands a shape built over its
// scratch and the points outlive the call.
struct Placements {
  Vector<PlacementMesh> meshes;
  Vector<Placement> instances;
  FootprintList shapes;
  // G308: the paint blocks of the instances whose paint is uneven across their square
  // (`PaintBlock`), in the order of the instances they name. Empty unless a generator writes them
  // (the sward, behind `paint_blocks`).
  Vector<PaintBlock> blocks;
  // The things made — buildings — for a host's summary.
  u32 things = 0;
  // For `tile`: which representation it drew the tile in, the generator's own numbering (the
  // ruins': 0 blocks, 1 sections, 2 walls), what a streaming host counts its work by.
  u8 kind = 0;
  void clear() noexcept {
    meshes.clear();
    instances.clear();
    shapes.clear();
    blocks.clear();
    things = 0;
    kind = 0;
  }
};

// **What an entry plans for the ground** (R144; scene_gen.md, "What an entry plans for the
// ground"): one hand-over, two lists, because the ground takes the two in different places.
//
//  * `edits` change heights. They are the tile set's (`engine.scene.TerrainTileSet.edits`,
//    tileset.md): written into the set when it is built, part of its key. The host appends them
//    after the scene's own, in the entries' order.
//  * `holes` are where the ground has **no surface** (`engine.scene.Terrain.holes`, terrain.md,
//    "Holes"): a cave's mouth, a shaft. They are the terrain's, whatever provider makes it — every
//    level's mesh, the collision and the exclusion read them — and no height says them, which is
//    why an opening is not a fourth kind of edit: it would sit in the tile set's key and its list
//    of edits as something the set cannot apply, and a ground with no tile set would have nowhere
//    to carry it. The host appends them after the scene's own.
//
// So a planned edit and the same edit written into the scene are one entry of one list, and build
// the same ground byte for byte. Coordinates are the plan's: whole millimetres, as metres.
struct GroundPlan {
  Vector<scene::TerrainEdit> edits;
  Vector<scene::TerrainHole> holes;
  bool empty() const noexcept { return edits.empty() && holes.empty(); }
};

// A placement generator (ADR-0046 decision 1): a function of its scene entry, the world seed, a
// tile and the ground. Every entry point but `name`, `open`, `close` and `expand` may be null — a
// generator with no `tile` cannot be streamed, and a scene that streams it is refused.
struct PlacementGeneratorDesc {
  const char* name = nullptr;
  // Reads what the entry names (its kits, its plan) and checks its parameters, once: the state
  // every other call runs against. `params` is the entry's JSON
  // (`engine.scene.PlacementEntry.params`, or a legacy field's object). False, with a sentence and
  // nothing to close, for an entry the generator cannot run.
  bool (*open)(const JsonValue& params, const Context& context, void** state,
               std::string* error) = nullptr;
  void (*close)(void* state) noexcept = nullptr;
  // The whole entry, standing on `context.ground`: a scene read whole.
  bool (*expand)(void* state, const Context& context, Placements& out,
                 std::string* error) = nullptr;
  // **What must be resident from the start**: a kit every tile draws from (the ruins' blocks, a
  // sward's patches), in the order `tile`'s placements index it. Read once, when the scene is, and
  // held for the run — so it lists only what most tiles name, and it costs its bytes whether or not
  // anyone is near. Null, or an empty list: the entry holds nothing before a tile asks, which is
  // what a solver whose meshes are a tile's own wants (`Placements`, above). A generator may do
  // both: a kit here, and a tile's merged mesh with the tile.
  bool (*meshes)(void* state, const Context& context, Vector<PlacementMesh>& out,
                 std::string* error) = nullptr;
  // One tile of it in `context.ring`: the whole expansion restricted to the tile, in that ring's
  // representation, with the meshes only it names (`Placements::meshes`). Empty for a tile the
  // entry puts nothing on. It builds no mesh: it says what each is made from, and the host builds
  // it off the frame's thread.
  bool (*tile)(void* state, TileCoord tile, const Context& context, Placements& out,
               std::string* error) = nullptr;
  // Whether the entry puts anything on `tile`: what a host asks before it treats a ring change as a
  // handover. Null: every tile might.
  bool (*occupies)(const void* state, TileCoord tile) noexcept = nullptr;
  // The representation `ring` draws, the generator's own numbering: a tile moving between two
  // rings of one representation is not built again. Null: every ring its own.
  u8 (*representation)(const void* state, const Context& context) noexcept = nullptr;
  // **Its tiles hand meshes** (`Placements::meshes` from `tile`): what a host reads before it has
  // seen a tile, to make the room such meshes arrive into — which costs its budget whether or not
  // a mesh is in it, so a scene none of whose generators says this reserves none and a tile that
  // hands one anyway is refused with a sentence. Last, so every descriptor written before it reads
  // as it did.
  bool tile_meshes = false;
  // **Those meshes may be alpha-tested** (R145; renderer.md, "Alpha-tested geometry"): a host
  // chooses its masked pipelines when the scene is made, from the materials it can see then, and a
  // tile's mesh is not among them. A generator whose tiles may hand a material with an alpha mask
  // (foliage, a fence) says so here, and the scene draws through the masked pipelines from its
  // first frame; one that hands such a material without saying so has it drawn opaque, said once
  // by name. It costs a scene what its first alpha-tested material costs any scene, so a solver of
  // rock leaves it false.
  bool tile_meshes_masked = false;
  // **Those meshes may declare their own reflectance** (R234; renderer.md, "A scene with none pays
  // nothing"): a material stating `KHR_materials_ior` or `KHR_materials_specular` at other than
  // their defaults. The rule is the masked one above: the resolve's declared lines are chosen when
  // the scene is made, so a generator whose tiles may hand such a material says so here, and one
  // that hands it without saying so has it drawn at the stand-in's 4 %, said once a mesh for the
  // scene's life. It costs a scene what its first declared material costs any scene (about 0.12 ms
  // of resolve on the erg).
  bool tile_meshes_specular = false;
  // **What the entry plans for the ground** (R144; `GroundPlan`; scene_gen.md, "What an entry
  // plans for the ground"): its edits of the heights and its openings, for the host to add to the
  // scene's own **before the ground is made**. Called once a scene read, after an `open` of its
  // own and before any other entry point, on a `Context` whose `ground` is the ground **as it was
  // before any edit** — the scene's own and every entry's left out — so a plan is a function of
  // the entry, the seed and that ground, and never of another entry's edits or of the order the
  // entries are in. The state is closed after it, and the entry is opened again on the edited
  // ground for everything else; there `Context::uncut()` is the same unedited ground, which is
  // what a generator that plans stands its plan on in `open`, so the two opens make one plan.
  // Null: the entry leaves the ground as it is, and is opened once, as it always was.
  bool (*plan_ground)(void* state, const Context& context, GroundPlan& out,
                      std::string* error) = nullptr;
  // **Its `tile` may be asked on several threads at once, of one state** (T169; scene_gen.md,
  // "A tile asked on several threads"): the call writes nothing another call reads — no member of
  // the state, nothing static — or guards what it shares itself, and its answer is a function of
  // the state, the tile and the context alone, so a tile built beside others is the tile built
  // alone, to the bit. What lets a host build a ring's tiles side by side: the walker's collision
  // asks every other generator's `tile` under one lock, one thread at a time. False keeps that,
  // so a generator that says nothing is never asked twice at once. Last, so every descriptor
  // written before it reads as it did.
  bool tile_reentrant = false;
};

// ---- ground -------------------------------------------------------------------------------------

// **A lattice** a grid of the ground is sampled on (renderer.md, "The dunes in time-lapse"): the
// scene's own terrain grid, its coordinates computed exactly as the renderer's mesh computes them —
// `-extent + 2 extent (i / (size - 1))` in f32 — so a grid on it is the mesh's heights to the bit;
// or the world's grid at a spacing in millimetres counted from the world's origin (terrain.md,
// "Rings"), so a ring that moves samples the points it did.
struct Lattice {
  f64 origin_x = 0.0;  // metres of lattice point (0, 0)
  f64 origin_z = 0.0;
  f64 spacing = 1.0;  // metres between points
  bool scene_grid = false;
  f32 extent = 0.0f;
  u32 size = 0;
  i64 spacing_mm = 0;
  // **The width a point stands for**, mm (renderer.md, "Ground to the horizon"): 0, the ground at
  // the point; otherwise the ground as a lattice this coarse can carry it — what of it varies over
  // much more than this width at the point, and what varies faster than that as its mean, so a
  // coarse lattice neither aliases nor shimmers as the ground moves under it. A provider with
  // nothing finer than its lattices can carry answers the point either way.
  i64 filter_mm = 0;
  // A point's coordinate in metres, as float32: what a provider's float arithmetic (the fixed
  // features, a height function of metres) is handed. Exact for the world's lattice only while a
  // float holds the millimetre — to 16 km for any spacing, and to 2^24 spacings for a spacing that
  // is a power-of-two fraction of a metre (4,000 km at 25 cm) — so it is never the way to a
  // lattice point's place.
  f32 x(i32 i) const noexcept;
  f32 z(i32 j) const noexcept;
  // **A point's place in whole millimetres from the world's origin** (ADR-0053): for the world's
  // lattice `i * spacing_mm`, exact for every index; for a scene grid the nearest millimetre of
  // its float coordinate, which is what that coordinate always meant. What a provider samples its
  // field at, so a lattice index never reaches the field through a float32 metre.
  i64 x_mm(i64 i) const noexcept;
  i64 z_mm(i64 j) const noexcept;
};
Lattice scene_lattice(f32 extent, u32 size) noexcept;
Lattice ring_lattice(i64 spacing_mm, i64 filter_mm = 0) noexcept;

// A grid is cut into 64 x 64 blocks of lattice points, and a provider evaluates a range of them per
// call, so a caller hands the blocks to as many jobs as it likes and gets the same bytes: blocks
// run in rows of x, in order of z.
inline constexpr u32 k_height_block = 64;
u32 window_blocks(u32 nx, u32 nz) noexcept;

// ---- the rings round a camera -------------------------------------------------------------------

// The most rings a ground's ring set has, the scene's own grid counted as its outer ring.
inline constexpr u32 k_max_rings = 4;

// One ring, millimetres: half the square's side, its grid's spacing, how deep its skirts hang, and
// the side of the world-aligned chunks it is built in.
struct RingSpec {
  i64 half_mm = 0;
  i64 spacing_mm = 0;
  i64 skirt_mm = 0;
  i64 chunk_mm = 0;
};
// Where each ring is, innermost first, millimetres.
struct RingPlace {
  i64 cx = 0;
  i64 cz = 0;
  i64 half = 0;
};
struct RingsLayout {
  u32 count = 0;
  RingPlace ring[k_max_rings];
};
// One chunk of one ring as last built: its world chunk indices, the key that decides its mesh
// besides the heights (equal keys, equal meshes), where its skirt vertices start, and its DAG,
// which the caller may move out of. **The DAG is in the chunk's corner's frame** (ADR-0053;
// renderer.md, "The ground's tiles are placed at their corners"): its positions are metres from
// the corner (i, j) * `RingSpec::chunk_mm`, millimetres from the world's origin, at height zero,
// and its UVs are measured from that corner in the scale of the terrain's UV frame (the scene
// grid's: side 2 · extent), so a chunk's DAG is a function of its key and its heights and not of
// where it stands; the caller puts the corner back.
struct RingChunkRef {
  i32 i = 0;
  i32 j = 0;
  u64 key = 0;
  u32 grid_vertices = 0;
  geometry::ClusterLodMesh* lod = nullptr;
};
// Where a ring's heights come from: an `nx` x `nz` grid from (x0, z0) `spacing_mm` apart, µm, rows
// of x in order of z. The caller's — the renderer reads them from its newest field where it covers
// the chunk and evaluates them where it does not.
struct RingHeights {
  void (*fn)(const void* context, i64 x0, i64 z0, u32 nx, u32 nz, i64 spacing_mm,
             jobs::JobSystem* jobs, Vector<i64>& out_um) = nullptr;
  const void* context = nullptr;
};
struct GroundRingsOps {
  void (*destroy)(void* rings) noexcept = nullptr;
  u32 (*count)(const void* rings) noexcept = nullptr;  // the scene's grid included, as the last
  RingSpec (*spec)(const void* rings, u32 ring) noexcept = nullptr;  // innermost first
  // Lays the rings out round the camera and builds those in `build_mask` (bit k, ring k).
  bool (*reset)(void* rings, i64 camera_x, i64 camera_z, const RingHeights& heights,
                const geometry::ClusterLodOptions& options, jobs::JobSystem* jobs, u32 build_mask,
                std::string* error) = nullptr;
  // The re-centre rule for the camera's new position: `rebuilt` is a mask of the rings rebuilt.
  bool (*update)(void* rings, i64 camera_x, i64 camera_z, jobs::JobSystem* jobs, u32& rebuilt,
                 std::string* error) = nullptr;
  void (*layout)(const void* rings, RingsLayout& out) noexcept = nullptr;
  // Where the re-centre rule puts the rings for a camera at (x, z) when they stand at `from`: it
  // reads only the ring parameters, so it may be asked while `update` runs on another thread.
  void (*next_layout)(const void* rings, i64 camera_x, i64 camera_z, const RingsLayout& from,
                      RingsLayout& out) noexcept = nullptr;
  u32 (*chunk_count)(const void* rings, u32 ring) noexcept = nullptr;
  RingChunkRef (*chunk)(void* rings, u32 ring, u32 index) noexcept = nullptr;
  u32 (*last_built)(const void* rings) noexcept = nullptr;
  u32 (*last_reused)(const void* rings) noexcept = nullptr;
};

// A ground's rings, owned: the provider's state behind a table of plain functions.
class GroundRings {
 public:
  GroundRings() noexcept = default;
  GroundRings(const GroundRingsOps* ops, void* state) noexcept : ops_(ops), state_(state) {}
  ~GroundRings() { reset(); }
  GroundRings(GroundRings&& other) noexcept : ops_(other.ops_), state_(other.state_) {
    other.ops_ = nullptr;
    other.state_ = nullptr;
  }
  GroundRings& operator=(GroundRings&& other) noexcept;
  GroundRings(const GroundRings&) = delete;
  GroundRings& operator=(const GroundRings&) = delete;
  void reset() noexcept;

  bool valid() const noexcept { return ops_ != nullptr; }
  u32 count() const noexcept { return ops_->count(state_); }
  RingSpec spec(u32 ring) const noexcept { return ops_->spec(state_, ring); }
  bool build(i64 camera_x, i64 camera_z, const RingHeights& heights,
             const geometry::ClusterLodOptions& options, jobs::JobSystem* jobs, u32 build_mask,
             std::string* error) {
    return ops_->reset(state_, camera_x, camera_z, heights, options, jobs, build_mask, error);
  }
  bool update(i64 camera_x, i64 camera_z, jobs::JobSystem* jobs, u32& rebuilt, std::string* error) {
    return ops_->update(state_, camera_x, camera_z, jobs, rebuilt, error);
  }
  void layout(RingsLayout& out) const noexcept { ops_->layout(state_, out); }
  void next_layout(i64 camera_x, i64 camera_z, const RingsLayout& from,
                   RingsLayout& out) const noexcept {
    ops_->next_layout(state_, camera_x, camera_z, from, out);
  }
  u32 chunk_count(u32 ring) const noexcept { return ops_->chunk_count(state_, ring); }
  RingChunkRef chunk(u32 ring, u32 index) noexcept { return ops_->chunk(state_, ring, index); }
  u32 last_built() const noexcept { return ops_->last_built(state_); }
  u32 last_reused() const noexcept { return ops_->last_reused(state_); }

 private:
  const GroundRingsOps* ops_ = nullptr;
  void* state_ = nullptr;
};

// ---- the ground's tiles in a world --------------------------------------------------------------

// Where a ground keeps a tile's record between activations (the world's store, when it has one):
// bytes under the tile, whatever the ground makes of them.
struct TileRecords {
  void* context = nullptr;
  bool (*load)(void* context, TileCoord tile, Vector<u8>& out) = nullptr;  // false: none
  bool (*save)(void* context, TileCoord tile, std::span<const u8> bytes) = nullptr;
  void (*erase)(void* context, TileCoord tile) = nullptr;
};

// The tiles of a ground a world ring holds (world.md, "The consumers"): a tile built when the ring
// takes it in at the ring's resolution, kept while it is held, its record written when it goes.
struct GroundTilesOps {
  void (*destroy)(void* tiles) noexcept = nullptr;
  bool (*activate)(void* tiles, TileCoord tile, u8 ring) = nullptr;
  bool (*change_ring)(void* tiles, TileCoord tile, u8 ring) = nullptr;
  void (*deactivate)(void* tiles, TileCoord tile) = nullptr;
  // The tiles built or rebuilt since the last call, in the order they were.
  void (*take_built)(void* tiles, Vector<TileCoord>& out) = nullptr;
  // The game time the next activations are built at, µs. Never backwards.
  void (*set_time)(void* tiles, i64 time_us) = nullptr;
};

class GroundTiles {
 public:
  GroundTiles() noexcept = default;
  GroundTiles(const GroundTilesOps* ops, void* state) noexcept : ops_(ops), state_(state) {}
  ~GroundTiles() { reset(); }
  GroundTiles(GroundTiles&& other) noexcept : ops_(other.ops_), state_(other.state_) {
    other.ops_ = nullptr;
    other.state_ = nullptr;
  }
  GroundTiles& operator=(GroundTiles&& other) noexcept;
  GroundTiles(const GroundTiles&) = delete;
  GroundTiles& operator=(const GroundTiles&) = delete;
  void reset() noexcept;

  bool valid() const noexcept { return ops_ != nullptr; }
  bool activate(TileCoord tile, u8 ring) { return ops_->activate(state_, tile, ring); }
  bool change_ring(TileCoord tile, u8 ring) { return ops_->change_ring(state_, tile, ring); }
  void deactivate(TileCoord tile) { ops_->deactivate(state_, tile); }
  void take_built(Vector<TileCoord>& out) { ops_->take_built(state_, out); }
  void set_time(i64 time_us) { ops_->set_time(state_, time_us); }
  // For the capability that made it, which alone knows what the state is (its typed accessor).
  const GroundTilesOps* ops() const noexcept { return ops_; }
  void* state() const noexcept { return state_; }

 private:
  const GroundTilesOps* ops_ = nullptr;
  void* state_ = nullptr;
};

// ---- a ground provider --------------------------------------------------------------------------

// What one ground provider is, made for one scene's terrain: a table of plain functions over the
// state its `make` allocated. `height` is required; everything else may be null.
struct GroundOps {
  void (*destroy)(void* state) noexcept = nullptr;
  // The surface at (x, z) at the ground's own time (the entry's), metres. Thread-safe.
  f32 (*height)(const void* state, f32 x, f32 z) noexcept = nullptr;
  // What a building stands on (`Ground::floor`). Null: the surface.
  f32 (*floor)(const void* state, f32 x, f32 z) noexcept = nullptr;
  // `nx * nz` heights at its own time on lattice points (i0 + i, j0 + j), rows of x in order of z:
  // what the renderer builds the scene's mesh from. Null: `height` at each point.
  void (*grid)(const void* state, const Lattice& lattice, i32 i0, i32 j0, u32 nx, u32 nz,
               std::span<f32> heights) noexcept = nullptr;
  // The same window at another game time, blocks [begin, end) of it (`k_height_block`): the
  // time-lapse's re-evaluation. Null for a ground with no time.
  bool (*evaluate)(const void* state, f64 time_s, const Lattice& lattice, i32 i0, i32 j0, u32 nx,
                   u32 nz, u32 block_begin, u32 block_end,
                   std::span<f32> heights) noexcept = nullptr;
  // How far the ground's fastest feature travels between two game times, metres: what a moving
  // ground's cadence is timed by — of the features a lattice of `filter_mm` carries (`Lattice::
  // filter_mm`; 0: every feature), since the mean a coarser one stands in for the rest with does
  // not move. Null: 0.
  f64 (*travel_m)(const void* state, f64 from_s, f64 to_s, i64 filter_mm) noexcept = nullptr;
  // The wind the ground's surface detail lies across at game time `time_s`: the direction the sand
  // moves over (x, z), a unit vector, continuous in time — what a renderer turns the ripples it
  // draws by (docs/subsystems/renderer.md, "The sand close up"). False, and nothing written, for a
  // ground with no wind to say. Thread-safe.
  bool (*wind)(const void* state, f64 time_s, f32& x, f32& z) noexcept = nullptr;
  // What moves the ripples at game time `time_s`: `moved_m2`, the sand the ground's wind has
  // carried across a metre of width since its epoch, m^2 (a path length, so it only grows; and
  // continuous in time, never rounded to a unit, since the ripples are drawn from it every frame
  // and a rounded one holds them still and then jumps them), and
  // `strength`, the wind's strength over its record's mean. The renderer turns the first into the
  // ripples' travel and flattens them by the second (renderer.md, "Ripples that move"). Null, or
  // false, for a ground with no transport to say. Thread-safe.
  bool (*transport)(const void* state, f64 time_s, f64& moved_m2, f32& strength) noexcept = nullptr;
  // The rings round a camera over a scene grid `extent_mm` either side at `spacing_mm` (terrain.md,
  // "Rings"). Null: this ground has none.
  bool (*make_rings)(const void* state, i64 extent_mm, i64 spacing_mm, GroundRings& out,
                     std::string* error) = nullptr;
  // Its tiles in a world whose tiles are `tile_mm`, their records kept in `records` (whose context
  // must outlive them). Null: a world streams nothing of this ground.
  bool (*open_tiles)(const void* state, const TileRecords& records, i64 tile_mm, GroundTiles& out,
                     std::string* error) = nullptr;
  // What the store files a tile's record under (a schema type's name), with `open_tiles`.
  const char* record = nullptr;
  // **The surface at a point given in whole millimetres** from the world's origin, at game time
  // `time_s` — a ground that does not move answers its one surface whatever the time (ADR-0053;
  // scene_gen.md, "Far from the origin"). What a walker asks between lattice points, anywhere: the
  // place is integers, so it never passes through a float32 metre, and it is not a lattice index,
  // so it does not overflow one (a 1 mm lattice's i32 index ends at 2,147 km). The same heights
  // as `evaluate` on a 1 mm lattice at that point. Null: `GroundProvider::height_mm` falls back
  // (below).
  f32 (*height_mm)(const void* state, f64 time_s, i64 x_mm, i64 z_mm) noexcept = nullptr;
  // **`height` and `floor` with the place in whole millimetres** (2026-10-06): the surface at the
  // ground's own time and what a building stands on, where a placement generator's `Ground` asks
  // (`view()`). The same heights as `height` and `floor` at a millimetre a float32 metre holds
  // (within 16 km), and the right ones past it, where a float32 metre is a neighbour's place.
  // `height_mm` cannot stand in for the first: it is asked at a time, and only the ground knows
  // its own. Null: `GroundProvider::surface_mm`/`floor_mm` fall back (below).
  f32 (*surface_mm)(const void* state, i64 x_mm, i64 z_mm) noexcept = nullptr;
  f32 (*floor_mm)(const void* state, i64 x_mm, i64 z_mm) noexcept = nullptr;
  // Native lattice requests, including their filter/refusal contract (ADR-0057). Null keeps the
  // procedural adapter through evaluate/grid. Non-owning: this state outlives every reader.
  TileSource (*tile_source)(const void* state) noexcept = nullptr;
  // **Its material masks** (ground_masks.h; tileset.md, "The mask level"): the per-tile palette
  // weights a terrain's `masks` block was built into, built on the first ask (a cache hit after).
  // Null, or true with an invalid answer: none, and the terrain draws its layers as before. False,
  // with a sentence: masks named and not built. Thread-safe; non-owning, like `tile_source`.
  bool (*masks)(const void* state, GroundMasks& out, std::string* error) = nullptr;
};

// **A mask region that names a scene water body takes its outline** (ground_masks.h): its polygon,
// or its circle's centre and radius, copied into the region, so the build and its key see the shape
// and never the name. False, with a sentence naming the region, for a body the scene does not have
// or a region that names a body and an outline of its own. Every host that reads a scene file calls
// it before the terrain entry reaches a provider.
bool resolve_mask_water(std::span<const scene::WaterBody> water, scene::TerrainMasks& masks,
                        std::string* error);

class GroundProvider {
 public:
  GroundProvider() noexcept = default;
  GroundProvider(const GroundOps* ops, void* state) noexcept : ops_(ops), state_(state) {}
  ~GroundProvider() { reset(); }
  GroundProvider(GroundProvider&& other) noexcept : ops_(other.ops_), state_(other.state_) {
    other.ops_ = nullptr;
    other.state_ = nullptr;
  }
  GroundProvider& operator=(GroundProvider&& other) noexcept;
  GroundProvider(const GroundProvider&) = delete;
  GroundProvider& operator=(const GroundProvider&) = delete;
  void reset() noexcept;

  bool valid() const noexcept { return ops_ != nullptr; }
  f32 height(f32 x, f32 z) const noexcept { return ops_->height(state_, x, z); }
  // The surface at (x_mm, z_mm) at `time_s` (`GroundOps::height_mm`). A provider without the entry
  // answers through `evaluate` on a 1 mm lattice where its i32 index reaches (2,147 km) and the
  // ground moves, and through `height` at the point's float32 metres otherwise — exact only while a
  // float holds the millimetre, which is why the dunes have the entry.
  f32 height_mm(f64 time_s, i64 x_mm, i64 z_mm) const noexcept;
  f32 floor(f32 x, f32 z) const noexcept {
    return ops_->floor != nullptr ? ops_->floor(state_, x, z) : ops_->height(state_, x, z);
  }
  // The surface at its own time and the floor at a point in whole millimetres
  // (`GroundOps::surface_mm`, `floor_mm`): what `view()` answers a placement generator with. A
  // provider without the entries answers through what it has — a still ground's `height_mm`, which
  // is its one surface at any time; otherwise `height` and `floor` at the point's float32 metres,
  // exact only while a float holds the millimetre (16 km), which is why the dunes have them.
  f32 surface_mm(i64 x_mm, i64 z_mm) const noexcept;
  f32 floor_mm(i64 x_mm, i64 z_mm) const noexcept;
  void grid(const Lattice& lattice, i32 i0, i32 j0, u32 nx, u32 nz,
            std::span<f32> heights) const noexcept;
  bool moves() const noexcept { return ops_ != nullptr && ops_->evaluate != nullptr; }
  bool evaluate(f64 time_s, const Lattice& lattice, i32 i0, i32 j0, u32 nx, u32 nz, u32 block_begin,
                u32 block_end, std::span<f32> heights) const noexcept {
    return ops_->evaluate != nullptr &&
           ops_->evaluate(state_, time_s, lattice, i0, j0, nx, nz, block_begin, block_end, heights);
  }
  f64 travel_m(f64 from_s, f64 to_s, i64 filter_mm = 0) const noexcept {
    return ops_->travel_m != nullptr ? ops_->travel_m(state_, from_s, to_s, filter_mm) : 0.0;
  }
  // The wind the surface detail lies across at `time_s` (`GroundOps::wind`); false for a ground
  // that says none.
  bool wind(f64 time_s, f32& x, f32& z) const noexcept {
    return ops_ != nullptr && ops_->wind != nullptr && ops_->wind(state_, time_s, x, z);
  }
  // The ripples' transport at `time_s` (`GroundOps::transport`).
  bool transport(f64 time_s, f64& moved_m2, f32& strength) const noexcept {
    return ops_ != nullptr && ops_->transport != nullptr &&
           ops_->transport(state_, time_s, moved_m2, strength);
  }
  // The masks a terrain's `masks` block was built into (`GroundOps::masks`): true with an invalid
  // answer for none, false with a sentence when they could not be built.
  bool masks(GroundMasks& out, std::string* error) const {
    out = GroundMasks{};
    return ops_ == nullptr || ops_->masks == nullptr || ops_->masks(state_, out, error);
  }
  bool has_rings() const noexcept { return ops_ != nullptr && ops_->make_rings != nullptr; }
  bool make_rings(i64 extent_mm, i64 spacing_mm, GroundRings& out, std::string* error) const;
  bool has_tiles() const noexcept { return ops_ != nullptr && ops_->open_tiles != nullptr; }
  bool open_tiles(const TileRecords& records, i64 tile_mm, GroundTiles& out,
                  std::string* error) const;
  const char* record() const noexcept { return ops_ != nullptr ? ops_->record : nullptr; }
  // The view a placement generator stands on (`Context::ground`), valid while this lives.
  Ground view() const noexcept;
  // **This ground as a tile source** (tile_source.h; scene_gen.md, "The tile source"): the heights
  // of a window of the world's lattice through `evaluate` at the time asked for, or, for a ground
  // that does not move, through `grid` at its own time whatever the time; and `travel_m` when it
  // moves. A native `GroundOps::tile_source` takes precedence, preserving its refusals. The
  // provider's heights to the bit. Valid while this lives and is not moved.
  TileSource tiles() const noexcept;
  // For the capability that made it, which alone knows what the state is (its typed accessor).
  const GroundOps* ops() const noexcept { return ops_; }
  const void* state() const noexcept { return state_; }

 private:
  const GroundOps* ops_ = nullptr;
  void* state_ = nullptr;
};

// **Many points' heights, asked by place** (W150; scene_gen.md, "Many heights at once"):
// `out[k] = ground.height_mm(time_s, x_mm[k], z_mm[k])` for every k, each the provider's own answer
// to the bit, asked in the order of a Morton curve over 16.384 m cells rather than the caller's.
// A provider that reads its ground through a bounded cache (the `tiles` provider's 64 MiB of tiles)
// reads each tile under the points about once, where points in a file's order — grouped by kind,
// spread over the region — evict and read the same tiles again: the forest staging's 470,641
// instances read 126,302 tiles in their file's order and 53,086 by place. One thread; the spans
// are parallel and of one size.
void heights_by_place(const GroundProvider& ground, f64 time_s, std::span<const i64> x_mm,
                      std::span<const i64> z_mm, std::span<f32> out);

// A ground provider (ADR-0046 decision 1): made from a scene's terrain entry. `make` checks the
// entry and says why it cannot be drawn with a sentence (no path: the caller adds where it is).
struct GroundProviderDesc {
  const char* name = nullptr;
  bool (*make)(const scene::Terrain& entry, const Context& context, GroundProvider& out,
               std::string* error) = nullptr;
  // What every ground this provider makes can do, without making one (`k_ground_*`): what a host
  // decides a setting by before it has a scene's sampler (a time-lapse needs a ground that moves).
  u32 flags = 0;
};
inline constexpr u32 k_ground_moves = 1u << 0;  // `evaluate` and `travel_m`
inline constexpr u32 k_ground_rings = 1u << 1;  // `make_rings`
inline constexpr u32 k_ground_tiles = 1u << 2;  // `open_tiles`
// **Its heights are right wherever a cell reaches** (ADR-0053; scene_gen.md, "Far from the
// origin"): `height_mm`, `surface_mm` and `floor_mm`, and grids and re-evaluations that sample
// the ground at the lattice's millimetres (`Lattice::x_mm`) and never at a float32 metre of the
// world. What the renderer asks before it draws a ground from the world's tiles, which go wherever
// the camera does. A provider without it (the renderer's waves) is exact only while a float holds
// the millimetre, 16 km from the origin.
inline constexpr u32 k_ground_millimetres = 1u << 3;

// ---- the registry -------------------------------------------------------------------------------

// The third kind, a sky provider (sky.h; ADR-0048): what a scene's sky is made of and where its
// lights are at a game time. Declared there, registered here like the other two.
struct SkyProviderDesc;

// Every generator this executable carries, by kind and name: the descriptors themselves, which are
// constant-initialized in their capabilities' sources and never copied. Filled before `main` by
// `Registrar`s; read from `main` on.
class GeneratorRegistry {
 public:
  GeneratorRegistry() = default;
  GeneratorRegistry(const GeneratorRegistry&) = delete;
  GeneratorRegistry& operator=(const GeneratorRegistry&) = delete;

  static GeneratorRegistry& global();

  // False, and nothing changes, when another descriptor of the kind has the name — a second
  // generator under one name would make what a scene means depend on link order, which is what a
  // registry exists to rule out — or the descriptor is incomplete. The same descriptor again is
  // true: a library linked into two images of one process registers once per image.
  bool add(const GroundProviderDesc& desc) noexcept;
  bool add(const PlacementGeneratorDesc& desc) noexcept;
  bool add(const SkyProviderDesc& desc) noexcept;
  const GroundProviderDesc* find_ground(std::string_view name) const noexcept;
  const PlacementGeneratorDesc* find_placement(std::string_view name) const noexcept;
  const SkyProviderDesc* find_sky(std::string_view name) const noexcept;
  // The names of a kind, sorted: the same list whatever order the registrars ran in.
  Vector<std::string_view> ground_names() const;
  Vector<std::string_view> placement_names() const;
  Vector<std::string_view> sky_names() const;

  // The sentences a reader refuses a name this executable does not carry with, naming it and the
  // ones it does carry.
  std::string unknown_ground(std::string_view name) const;
  std::string unknown_placement(std::string_view name) const;
  std::string unknown_sky(std::string_view name) const;

 private:
  Vector<const GroundProviderDesc*> grounds_;
  Vector<const PlacementGeneratorDesc*> placements_;
  Vector<const SkyProviderDesc*> skies_;
};

// A capability's registration, at namespace scope in its own source beside the descriptor it adds:
//
//   constexpr scene_gen::PlacementGeneratorDesc k_ruins{.name = "ruins", .open = ..., ...};
//   const scene_gen::Registrar k_ruins_registrar{k_ruins};
//
// The descriptor is constant-initialized; the registrar adds it to `GeneratorRegistry::global()`
// during static initialization, and a descriptor whose name another holds stops the program with a
// message, because that is a build that links two generators under one name. A module holding a
// registrar is `WHOLE_ARCHIVE`, or the linker drops the object nothing references and the
// registration with it.
struct Registrar {
  explicit Registrar(const GroundProviderDesc& desc) noexcept;
  explicit Registrar(const PlacementGeneratorDesc& desc) noexcept;
  explicit Registrar(const SkyProviderDesc& desc) noexcept;
};

}  // namespace engine::scene_gen
