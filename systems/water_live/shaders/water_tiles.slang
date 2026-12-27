// The tiles on the card (roadmap W253; docs/experiments/water-tiles.md, "The card's table"): what
// wakes and retires a tile there, and what a check reads of it. src/device_tiles.cpp records both.
//
//   tiles_apply   a tick's changes at the tick's own boundary, before its step: a waking tile's
//                 state laid from its baked answer, and its entry of the table written; a retiring
//                 tile's entry cleared, its page kept. A group a change; no two changes of one
//                 dispatch name one tile (TileTable::decide).
//   tiles_reduce  every awake tile read into one record (ADR-0083 decision 3): whether a wet cell
//                 stands outside the bound, which sides' neighbours it needs, its fastest wave.
//                 A group a tile.
//
// Each thread takes one row of 64 cells. `read_tile` (src/tile_table.cpp) is tiles_reduce operand
// for operand on the CPU, and a case holds the two records to the bit: every operation is an add,
// a subtract, a multiply, a comparison or the step's fixed forms, and a record is made of largest
// values, flags and a count, none of which depends on the order the rows are folded in.
//
// Nothing here knows where a tile is: a cell is named by its place in its tile.
//
// Compiled with `-fp-mode precise` as water_step.slang is.

static const uint k_row = 64u;       // k_tile_cells
static const uint k_plane = 4096u;   // a plane's floats

// A page's planes, in floats from its address (tile_table.h, k_page_*).
static const uint k_page_baked = 45184u;  // behind two copies, the bed, n, the source, the records
static const uint k_copy_floats = 16384u;  // four planes a copy

// TileChange::kind.
static const uint k_change_wake = 1u;

// TileReading::flags.
static const uint k_reading_outside = 16u;  // behind the four sides' needs, 1 << side
static const uint k_reading_read = 32u;
static const uint k_reading_asleep = 64u;

struct TileEntry {
  uint64_t page;
  uint nx;
  uint ny;
  uint awake;
  uint copy;  // which of the page's two copies holds the state
  uint tick_lo;
  uint tick_hi;
};

struct TileChange {
  uint64_t page;
  uint tile;
  uint kind;
  uint nx;
  uint ny;
  uint tick_lo;
  uint tick_hi;
};

struct TileReading {
  uint tile;
  uint tick_lo;
  uint tick_hi;
  uint flags;
  float speed_x;
  float speed_y;
  float most_over_m;
  uint wet_cells;
};

struct WaterTilesParams {
  uint64_t table;     // TileEntry a tile of the area
  uint64_t changes;   // tiles_apply: this tick's TileChange
  uint64_t list;      // tiles_reduce: the tiles this check reads, a uint each
  uint64_t readings;  // tiles_reduce: where this check's records go, in the list's order
  uint margin;        // cells from a side a need is looked for within
  uint tick_lo;
  uint tick_hi;
  uint pad;
  float gravity;
  float dry_depth_m;
  float settle_fraction;
  float settle_floor_m;
};
[[vk::push_constant]] ConstantBuffer<WaterTilesParams> g_tiles;

// ---- water_step.slang's own arithmetic, repeated: rcp_fixed and rsqrt_fixed --------------------

float rcp_fixed(float x) {
  const uint bits = asuint(x);
  if (bits >= 0x7e800000u) return 0.0;
  if (bits < 0x00800000u) return asfloat(0x7f7fffffu);
  precise float r = asfloat(0x7ef311c3u - bits);
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    precise float t = x * r;
    precise float e = 2.0 - t;
    r = r * e;
  }
  return r;
}

float rsqrt_fixed(float x) {
  precise float y = asfloat(0x5f375a86u - (asuint(x) >> 1));
  precise float half_x = 0.5 * x;
  [ForceUnroll]
  for (int i = 0; i < 3; ++i) {
    precise float yy = y * y;
    precise float t = half_x * yy;
    precise float e = 1.5 - t;
    y = y * e;
  }
  return y;
}

// ---- the apply ----------------------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void tiles_apply(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const TileChange change = ((TileChange*)g_tiles.changes)[group.x];
  const uint row = thread.x;
  const bool wakes = change.kind == k_change_wake;
  if (wakes) {
    float* page = (float*)change.page;
    for (uint x = 0u; x < k_row; ++x) {
      const uint i = row * k_row + x;
      page[i] = page[k_page_baked + i];
      page[k_plane + i] = page[k_page_baked + k_plane + i];
      page[2u * k_plane + i] = page[k_page_baked + 2u * k_plane + i];
      page[3u * k_plane + i] = 0.0;  // the step's remainder
    }
  }
  if (row != 0u) return;
  TileEntry entry;
  entry.page = change.page;
  entry.nx = change.nx;
  entry.ny = change.ny;
  entry.awake = wakes ? 1u : 0u;
  entry.copy = 0u;
  entry.tick_lo = change.tick_lo;
  entry.tick_hi = change.tick_hi;
  ((TileEntry*)g_tiles.table)[change.tile] = entry;
}

// ---- the reduction ------------------------------------------------------------------------------

groupshared float gs_speed_x[64];
groupshared float gs_speed_y[64];
groupshared float gs_over[64];
groupshared uint gs_flags[64];
groupshared uint gs_wet[64];

// The fastest speeds a cell adds to the sub-step's rule (tiles.cpp's fold_speed): |u| + sqrt(g h)
// along x and |v| + sqrt(g h) along y, the velocity zero below the dry depth.
void fold_speed(float h, float hu, float hv, inout float a, inout float b) {
  precise float u = 0.0;
  precise float v = 0.0;
  if (h >= g_tiles.dry_depth_m) {
    const float r = rcp_fixed(h);
    u = hu * r;
    v = hv * r;
  }
  precise float gh = g_tiles.gravity * h;
  precise float s = 0.0;
  // Under the smallest normal the root is taken as zero, whether or not the device keeps denormals.
  if (gh >= asfloat(0x00800000u)) s = gh * rsqrt_fixed(gh);
  precise float au = abs(u) + s;
  precise float av = abs(v) + s;
  a = au > a ? au : a;
  b = av > b ? av : b;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void tiles_reduce(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint tile = ((uint*)g_tiles.list)[group.x];
  const TileEntry entry = ((TileEntry*)g_tiles.table)[tile];
  const bool awake = entry.awake != 0u;
  const uint y = thread.x;
  float a = 0.0;
  float b = 0.0;
  float most = 0.0;
  uint flags = 0u;
  uint wet_cells = 0u;
  if (awake && y < entry.ny) {
    float* page = (float*)entry.page;
    const uint live_at = entry.copy * k_copy_floats;
    for (uint x = 0u; x < entry.nx; ++x) {
      const uint i = y * k_row + x;
      const float live = page[live_at + i];
      const float baked = page[k_page_baked + i];
      fold_speed(live, page[live_at + k_plane + i], page[live_at + 2u * k_plane + i], a, b);
      fold_speed(baked, page[k_page_baked + k_plane + i], page[k_page_baked + 2u * k_plane + i], a,
                 b);
      const bool live_wet = live >= g_tiles.dry_depth_m;
      const bool wet = live_wet || baked >= g_tiles.dry_depth_m;
      if (!wet) continue;
      ++wet_cells;
      precise float over = live - baked;  // the same bed: the levels' difference
      precise float off = abs(over);
      precise float part = g_tiles.settle_fraction * baked;
      const float bound = part > g_tiles.settle_floor_m ? part : g_tiles.settle_floor_m;
      most = off > most ? off : most;
      if (off > bound) flags |= k_reading_outside;
      if (!live_wet || !(over > bound)) continue;
      // Need, by side in EdgeSide's order: west, east, south, north.
      if (x < g_tiles.margin) flags |= 1u;
      if (entry.nx - 1u - x < g_tiles.margin) flags |= 2u;
      if (y < g_tiles.margin) flags |= 4u;
      if (entry.ny - 1u - y < g_tiles.margin) flags |= 8u;
    }
  }
  gs_speed_x[y] = a;
  gs_speed_y[y] = b;
  gs_over[y] = most;
  gs_flags[y] = flags;
  gs_wet[y] = wet_cells;
  GroupMemoryBarrierWithGroupSync();
  if (y != 0u) return;
  for (uint k = 1u; k < k_row; ++k) {
    a = gs_speed_x[k] > a ? gs_speed_x[k] : a;
    b = gs_speed_y[k] > b ? gs_speed_y[k] : b;
    most = gs_over[k] > most ? gs_over[k] : most;
    flags |= gs_flags[k];
    wet_cells += gs_wet[k];
  }
  TileReading reading;
  reading.tile = tile;
  reading.tick_lo = g_tiles.tick_lo;
  reading.tick_hi = g_tiles.tick_hi;
  reading.flags = flags | k_reading_read | (awake ? 0u : k_reading_asleep);
  reading.speed_x = a;
  reading.speed_y = b;
  reading.most_over_m = most;
  reading.wet_cells = wet_cells;
  ((TileReading*)g_tiles.readings)[group.x] = reading;
}
