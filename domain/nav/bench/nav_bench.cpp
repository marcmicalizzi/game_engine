// E11's first data point (plan 10 §10.5): what a Recast tile rebuild costs on modern hardware at
// the tile size we would actually choose, and what the rebuild queue sustains on eight workers.
//
// The scene is the one the experiment asks for: a heightfield on a 1 m grid with scattered boxes
// on it, which is the shape of a destructible town — a floor whose triangle count grows with the
// tile's area, plus obstacles that make the region builder work rather than producing one
// rectangle. Rebuild cost is quadratic in the tile's side at a fixed cell size, so the three tile
// sizes are the measurement that decides the nav rebuild budget.

#include "../src/tile_format.h"

#include <core/base/assert.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <domain/nav/jump_links.h>
#include <domain/nav/nav_mesh.h>
#include <domain/nav/rebuild_queue.h>
#include <domain/nav/region_graph.h>
#include <domain/nav/tile.h>
#include <foundation/bench/bench.h>

using namespace engine;
using namespace engine::nav;

namespace {

struct Soup {
  Vector<Vec3> vertices;
  Vector<u32> indices;
};

void add_quad(Soup& soup, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
  const u32 base = soup.vertices.size();
  soup.vertices.push_back(a);
  soup.vertices.push_back(b);
  soup.vertices.push_back(c);
  soup.vertices.push_back(d);
  const u32 order[6] = {0, 1, 2, 0, 2, 3};
  for (const u32 i : order)
    soup.indices.push_back(base + i);
}

void add_box(Soup& soup, Vec3 lo, Vec3 hi) {
  const u32 base = soup.vertices.size();
  soup.vertices.push_back(Vec3(lo.x, lo.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, lo.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, lo.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, lo.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, hi.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, hi.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, hi.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, hi.y, hi.z));
  const u32 faces[36] = {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                         1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
  for (const u32 i : faces)
    soup.indices.push_back(base + i);
}

// A deterministic, cheap hash to place the boxes: the same scene every run, with no dependence on
// a random engine's implementation.
// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
u32 mix(u32 x) noexcept {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// A 1 m-cell heightfield covering [0, side] x [0, side], gently undulating so the rasterizer has
// real spans to merge, with a box on roughly one cell in twenty.
Soup make_scene(f32 side) {
  Soup soup;
  const u32 cells = static_cast<u32>(side);
  auto height = [](u32 x, u32 z) { return 0.05f * static_cast<f32>((x * 7u + z * 13u) % 5u); };
  for (u32 x = 0; x < cells; ++x) {
    for (u32 z = 0; z < cells; ++z) {
      const f32 x0 = static_cast<f32>(x);
      const f32 z0 = static_cast<f32>(z);
      add_quad(soup, Vec3(x0, height(x, z), z0), Vec3(x0, height(x, z + 1), z0 + 1.0f),
               Vec3(x0 + 1.0f, height(x + 1, z + 1), z0 + 1.0f),
               Vec3(x0 + 1.0f, height(x + 1, z), z0));
      if (mix(x * 73856093u ^ z * 19349663u) % 20u == 0u) {
        const f32 w = 0.6f + static_cast<f32>(mix(x + z * 31u) % 4u) * 0.4f;
        add_box(soup, Vec3(x0 + 0.2f, 0.0f, z0 + 0.2f), Vec3(x0 + 0.2f + w, 2.5f, z0 + 0.2f + w));
      }
    }
  }
  return soup;
}

NavBuildParams bench_params(f32 tile_size) {
  NavBuildParams params;
  params.cell_size = 0.25f;  // divides 32, 64 and 128 exactly, which validate() requires
  params.cell_height = 0.2f;
  params.tile_size = tile_size;
  params.origin = Vec3(0.0f, 0.0f, 0.0f);
  params.agent_radius = 0.5f;
  params.agent_height = 2.0f;
  params.agent_max_climb = 0.4f;
  params.height_min = -8.0f;
  params.height_max = 32.0f;
  return params;
}

TileGeometry view_of(const Soup& soup) {
  TileGeometry geometry;
  geometry.vertices = std::span<const Vec3>(soup.vertices.data(), soup.vertices.size());
  geometry.indices = std::span<const u32>(soup.indices.data(), soup.indices.size());
  return geometry;
}

// The same ground with something to drop off and jump across on it: in every 16 m square either a
// terrace 1.6 m high, whose four faces are drops, or two platforms 3 m high with a metre of air
// between them, which is a jump. A box's top is wound to face down, so each gets a floor laid on
// it.
Soup make_ledge_scene(f32 side) {
  Soup soup = make_scene(side);
  auto add_block = [&soup](Vec3 lo, Vec3 hi) {
    add_box(soup, lo, hi);
    add_quad(soup, Vec3(lo.x, hi.y, lo.z), Vec3(lo.x, hi.y, hi.z), Vec3(hi.x, hi.y, hi.z),
             Vec3(hi.x, hi.y, lo.z));
  };
  const u32 squares = static_cast<u32>(side) / 16u;
  for (u32 i = 0; i < squares; ++i) {
    for (u32 j = 0; j < squares; ++j) {
      const f32 x0 = static_cast<f32>(i) * 16.0f;
      const f32 z0 = static_cast<f32>(j) * 16.0f;
      if (((i + j) & 1u) == 0u) {
        add_block(Vec3(x0 + 4.0f, 0.0f, z0 + 4.0f), Vec3(x0 + 12.0f, 1.6f, z0 + 12.0f));
      } else {
        add_block(Vec3(x0 + 2.0f, 0.0f, z0 + 3.0f), Vec3(x0 + 7.5f, 3.0f, z0 + 13.0f));
        add_block(Vec3(x0 + 8.5f, 0.0f, z0 + 3.0f), Vec3(x0 + 14.0f, 3.0f, z0 + 13.0f));
      }
    }
  }
  return soup;
}

}  // namespace

// One tile, single-threaded, at three tile sizes. The geometry handed over is exactly the tile's
// own square, so the number is the pipeline's and not the caller's triangle rejection.
ENGINE_BENCH_ARGS(nav_build_tile, "nav.build.tile", 32, 64, 128) {
  const f32 side = static_cast<f32>(state.arg());
  const NavBuildParams params = bench_params(side);
  const Soup soup = make_scene(side);
  const TileGeometry geometry = view_of(soup);

  NavTileData tile;
  TileBuildStats stats;
  build_tile(params, TileCoord{0, 0}, geometry, tile, &stats);
  bench::keep(stats.poly_count);

  while (state.keep_running()) {
    NavTileData built;
    const Status status = build_tile(params, TileCoord{0, 0}, geometry, built, nullptr);
    bench::keep(status);
    bench::keep(built.poly_count());
  }
  state.set_items(1);
  state.set_bytes(tile.bytes().size());
}

// The same tiles at the settings a game would drop to when the rebuild budget is tight: half the
// voxel resolution, monotone partitioning instead of watershed, and no detail mesh. The point of
// the pair is that E11's "nav rebuild budget" is not one number — it is a knob with a factor of
// several on it — and this is the cheap end of it.
ENGINE_BENCH_ARGS(nav_build_tile_coarse, "nav.build.tile_coarse", 32, 64, 128) {
  const f32 side = static_cast<f32>(state.arg());
  NavBuildParams params = bench_params(side);
  params.cell_size = 0.5f;  // still divides 32, 64 and 128 exactly
  params.cell_height = 0.3f;
  params.monotone_regions = true;
  params.detail_sample_dist = 0.0f;  // below 0.9 turns the detail mesh's sampling off
  const Soup soup = make_scene(side);
  const TileGeometry geometry = view_of(soup);

  while (state.keep_running()) {
    NavTileData built;
    const Status status = build_tile(params, TileCoord{0, 0}, geometry, built, nullptr);
    bench::keep(status);
    bench::keep(built.poly_count());
  }
  state.set_items(1);
}

// What asking for a tile's heights adds to its build: the same tiles as `nav.build.tile`, with the
// solid spans copied out before the pipeline frees them. A build that does not ask is
// `nav.build.tile` itself, unchanged.
ENGINE_BENCH_ARGS(nav_build_tile_heights, "nav.build.tile_heights", 32, 64, 128) {
  const f32 side = static_cast<f32>(state.arg());
  const NavBuildParams params = bench_params(side);
  const Soup soup = make_scene(side);
  const TileGeometry geometry = view_of(soup);

  TileHeights kept;
  while (state.keep_running()) {
    NavTileData built;
    const Status status = build_tile(params, TileCoord{0, 0}, geometry, built, nullptr, &kept);
    bench::keep(status);
    bench::keep(kept.span_count());
  }
  state.set_items(1);
  state.set_bytes(kept.spans.size() * sizeof(u16) + kept.column_first.size() * sizeof(u32));
}

// Finding one tile's jump links, the tile and its heights already built: the ledge scene at two
// tile sizes. Items are the samples taken along open edges, which is the unit the cost follows;
// the links found are a few hundredths of that (docs/subsystems/nav.md has the counts).
ENGINE_BENCH_ARGS(nav_jump_links_find, "nav.jump_links.find", 32, 64) {
  const f32 side = static_cast<f32>(state.arg());
  const NavBuildParams params = bench_params(side);
  const Soup soup = make_ledge_scene(side);
  const TileGeometry geometry = view_of(soup);

  NavTileData tile;
  TileHeights heights;
  build_tile(params, TileCoord{0, 0}, geometry, tile, nullptr, &heights);
  const JumpLinkTile input{&tile, &heights};
  const JumpLinkParams link_params;

  Vector<JumpLink> links;
  JumpLinkStats stats;
  while (state.keep_running()) {
    const Status status = find_jump_links(link_params, TileCoord{0, 0},
                                          std::span<const JumpLinkTile>(&input, 1), links, &stats);
    bench::keep(status);
    bench::keep(links.size());
  }
  state.set_items(stats.samples);
  bench::keep(stats.landings_tested);
}

// What the queue sustains: sixteen 64 m tiles of the same scene, dispatched together, at one,
// four, and eight efficiency workers. The rate column is tiles per second.
ENGINE_BENCH_ARGS(nav_queue_tiles, "nav.queue.tiles", 1, 4, 8) {
  const u32 workers = static_cast<u32>(state.arg());
  constexpr u32 k_side = 4;  // a 4 x 4 block of tiles
  constexpr u32 k_tiles = k_side * k_side;
  constexpr f32 k_tile_size = 64.0f;

  jobs::JobSystemConfig config;
  config.performance_workers = 1;
  config.efficiency_workers = workers;
  jobs::JobSystem job_system(config);

  const NavBuildParams params = bench_params(k_tile_size);
  const Soup soup = make_scene(k_tile_size * static_cast<f32>(k_side));
  const TileGeometry geometry = view_of(soup);

  RebuildQueueOptions options;
  options.build = params;
  options.job_system = &job_system;
  options.max_in_flight = workers;
  options.max_pending = 64;
  RebuildQueue queue;
  queue.init(options);

  NavMesh mesh;
  NavMeshOptions mesh_options;
  mesh_options.origin = params.origin;
  mesh_options.tile_size = k_tile_size;
  mesh_options.max_tiles = 64;
  mesh.init(mesh_options);
  RegionGraph graph;

  while (state.keep_running()) {
    for (u32 i = 0; i < k_tiles; ++i) {
      RebuildRequest request;
      request.coord = TileCoord{static_cast<i32>(i % k_side), static_cast<i32>(i / k_side)};
      request.vertices = geometry.vertices;
      request.indices = geometry.indices;
      queue.request(request);
    }
    queue.wait_idle();
    const u32 applied = queue.apply_ready(mesh, &graph);
    bench::keep(applied);
  }
  state.set_items(k_tiles);
  bench::keep(mesh.tile_count());
  bench::keep(graph.node_count());
}

namespace {

// Hands `graph` one tile written by hand: the caller's regions and portals under a header.
void set_hand_tile(RegionGraph& graph, TileCoord coord, f32 tile_size, detail::TileMesh& mesh) {
  mesh.header.tile_x = coord.x;
  mesh.header.tile_y = coord.y;
  mesh.header.grid_tile_size = tile_size;
  mesh.header.walkable_climb = 0.4f;
  mesh.header.nvp = 6;
  mesh.header.region_count = mesh.regions.size();
  mesh.header.portal_count = mesh.portals.size();
  Vector<u8> bytes;
  detail::encode_tile(mesh, bytes);
  graph.set_tile_bytes(std::span<const u8>(bytes.data(), bytes.size()));
}

// A coarse world of `side` x `side` tiles of 64 m, two regions a tile: a region is joined to its
// neighbours on both sides across x, to the next tile's region across z and to its own tile's other
// region by a link, so four neighbours each away from the world's edge, which is a town's streets
// rather than one open field. The tiles are written by hand, because what is measured is the walk
// over the graph and a voxelized world this size takes minutes to build. Doorways on a `lattice`
// make routes tie; off it, almost none do to the bit.
void make_graph(RegionGraph& graph, u32 side, bool lattice) {
  constexpr f32 k_tile = 64.0f;
  // A doorway's place along the border between two tiles, the same whichever tile asks.
  const auto along = [lattice](u32 x, u32 y, u32 which) {
    const f32 middle = which == 0 ? 16.0f : 48.0f;
    if (lattice) return middle;
    const u32 h = mix(x * 73856093u ^ y * 19349663u ^ which * 83492791u);
    return middle + static_cast<f32>(h % 4096u) * (24.0f / 4096.0f) - 12.0f;
  };
  for (u32 x = 0; x < side; ++x) {
    for (u32 y = 0; y < side; ++y) {
      const Vec3 corner(static_cast<f32>(x) * k_tile, 0.0f, static_cast<f32>(y) * k_tile);
      detail::TileMesh mesh;
      for (u32 r = 0; r < 2; ++r) {
        TileRegionInfo info;
        info.bounds.expand(corner + Vec3(0.0f, -1.0f, 32.0f * static_cast<f32>(r)));
        info.bounds.expand(corner + Vec3(k_tile, 1.0f, 32.0f * static_cast<f32>(r + 1)));
        info.centroid = corner + Vec3(32.0f, 0.0f, 16.0f + 32.0f * static_cast<f32>(r));
        info.area = 2048.0f;
        mesh.regions.push_back(info);
      }
      const auto door = [&mesh](u8 door_side, u32 region, f32 centre, f32 axis) {
        TilePortal portal;
        portal.lo = centre - 2.0f;
        portal.hi = centre + 2.0f;
        portal.axis = axis;
        portal.region = static_cast<u16>(region);
        portal.side = door_side;
        mesh.portals.push_back(portal);
      };
      for (u32 r = 0; r < 2; ++r) {
        door(0, r, corner.z + along(x, y, r), corner.x);
        door(2, r, corner.z + along(x + 1, y, r), corner.x + k_tile);
      }
      door(1, 1, corner.x + along(y + 1, x, 0), corner.z + k_tile);
      door(3, 0, corner.x + along(y, x, 0), corner.z);
      set_hand_tile(graph, TileCoord{static_cast<i32>(x), static_cast<i32>(y)}, k_tile, mesh);
    }
  }
  // A tile's two regions share no border portal, so a link joins them. After every tile, because
  // each tile handed over walks the list of links.
  for (u32 x = 0; x < side; ++x) {
    for (u32 y = 0; y < side; ++y) {
      const Vec3 corner(static_cast<f32>(x) * k_tile, 0.0f, static_cast<f32>(y) * k_tile);
      graph.add_link(static_cast<u64>(x) * side + y + 1, corner + Vec3(32.0f, 0.0f, 16.0f),
                     corner + Vec3(32.0f, 0.0f, 48.0f));
    }
  }
}

// Sixty-four trips between region centres scattered over the world, one estimate an item.
void run_estimates(bench::State& state, bool lattice) {
  constexpr u32 k_trips = 64;
  const u32 side = static_cast<u32>(state.arg());
  RegionGraph graph;
  make_graph(graph, side, lattice);
  Vector<Vec3> ends;
  for (u32 i = 0; i < k_trips * 2; ++i)
    ends.push_back(graph.nodes()[mix(i + 1) % graph.node_count()].centroid);
  // A trip with no way floods what it can reach and returns false: another cost, not an estimate's.
  for (u32 i = 0; i < k_trips; ++i)
    ENGINE_VERIFY(graph.connected(ends[i * 2], ends[i * 2 + 1]), "nav bench: a trip has no way");

  while (state.keep_running()) {
    f32 total = 0.0f;
    for (u32 i = 0; i < k_trips; ++i) {
      f32 estimate = 0.0f;
      graph.estimate_distance(ends[i * 2], ends[i * 2 + 1], estimate);
      total += estimate;
    }
    bench::keep(total);
  }
  state.set_items(k_trips);
}

// One estimate where the whole queue ties: a row of tiles, the first linked to every other, asked
// from it to the last. Each link's crossing lies on the straight line between the two, so every
// region costs the same to the bit, and the goal, the last by place, is taken after all of them.
// No world is like this; it is here to show settling ties at its dearest.
void run_all_tied(bench::State& state) {
  constexpr f32 k_tile = 64.0f;
  const u32 tiles = static_cast<u32>(state.arg());
  const auto centre = [](u32 x) {
    return Vec3((static_cast<f32>(x) + 0.5f) * k_tile, 0.0f, k_tile * 0.5f);
  };
  RegionGraph graph;
  for (u32 x = 0; x < tiles; ++x) {
    detail::TileMesh mesh;
    TileRegionInfo info;
    info.bounds.expand(centre(x) - Vec3(k_tile * 0.5f, 1.0f, k_tile * 0.5f));
    info.bounds.expand(centre(x) + Vec3(k_tile * 0.5f, 1.0f, k_tile * 0.5f));
    info.centroid = centre(x);
    info.area = k_tile * k_tile;
    mesh.regions.push_back(info);
    set_hand_tile(graph, TileCoord{static_cast<i32>(x), 0}, k_tile, mesh);
  }
  for (u32 x = 1; x < tiles; ++x)
    graph.add_link(x, centre(0), centre(x));
  ENGINE_VERIFY(graph.connected(centre(0), centre(tiles - 1)), "nav bench: a trip has no way");

  while (state.keep_running()) {
    f32 estimate = 0.0f;
    graph.estimate_distance(centre(0), centre(tiles - 1), estimate);
    bench::keep(estimate);
  }
  state.set_items(1);
}

}  // namespace

// What one coarse estimate costs, by the world's side in tiles: the ordinary world, where next to
// nothing ties, and the lattice, where one region in 30 leaves the queue sharing its cost with
// another at 16 tiles a side and one in 145 at 64.
ENGINE_BENCH_ARGS(nav_graph_estimate, "nav.graph.estimate", 16, 64) { run_estimates(state, false); }
ENGINE_BENCH_ARGS(nav_graph_estimate_tied, "nav.graph.estimate_tied", 16, 64) {
  run_estimates(state, true);
}
// The same where everything ties, by the number of regions in the row.
ENGINE_BENCH_ARGS(nav_graph_estimate_all_tied, "nav.graph.estimate_all_tied", 64, 1024) {
  run_all_tied(state);
}
