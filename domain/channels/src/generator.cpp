// The placement generator "channels" (docs/subsystems/channels.md, "In a scene"): the network over
// the entry's region decided once, when the entry is opened, its pieces kept as recipes, and each
// tile handed the pieces whose origin it holds with their recipes (W97b: a tile's bed is built when
// the tile activates, never at scene read) — so a tile's placements and meshes are the same
// whenever and in whatever order it comes in.
#include "detail.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/geometry/cluster_file.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>

namespace engine::channels {

// ---- the plan and its file (channels.md, "One plan") -------------------------------------------

namespace {
using namespace detail;

constexpr u32 k_plan_magic = 0x4C504843u;  // "CHPL"
// 2 (W97): a link's sediment; 3 (W116): its seat; 4 (W121): an outlet's body's level; 5 (W122):
// the hollows, and how much wider a breach's top is; 6 (W122, to the gate): an infilled hollow's
// floor, a grid of heights.
constexpr u32 k_plan_format = 6;
static_assert(sizeof(ChannelPoint) == 40, "a point is written as its bytes: no padding");
static_assert(sizeof(ChannelSediment) == 32, "a sediment is written as its bytes: no padding");

struct Writer {
  std::string bytes;
  template <class T>
  void put(const T& v) {
    bytes.append(reinterpret_cast<const char*>(&v), sizeof(T));
  }
  template <class T>
  void list(const Vector<T>& v) {
    put(static_cast<u32>(v.size()));
    if (!v.empty()) bytes.append(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T));
  }
};
struct Reader {
  const char* at;
  const char* end;
  bool ok = true;
  template <class T>
  T get() {
    T v{};
    if (!ok || static_cast<usize>(end - at) < sizeof(T)) {
      ok = false;
      return v;
    }
    std::memcpy(&v, at, sizeof(T));
    at += sizeof(T);
    return v;
  }
  template <class T>
  void list(Vector<T>& v) {
    const u32 count = get<u32>();
    if (!ok || static_cast<usize>(end - at) / sizeof(T) < count) {
      ok = false;
      return;
    }
    v.resize(count);
    if (count > 0) std::memcpy(v.data(), at, static_cast<usize>(count) * sizeof(T));
    at += static_cast<usize>(count) * sizeof(T);
  }
};
// Every field of a link, in the header's order; one function both ways would hide which is which.
void write_link(Writer& w, const ChannelLink& l) {
  w.list(l.cells);
  w.list(l.line);
  w.put(l.length_m);
  w.put(l.slope);
  w.put(l.meander);
  w.put(static_cast<u8>(l.head));
  w.put(l.seed);
  w.put(l.area_end);
  w.list(l.reach);
  w.list(l.step_depth);
  w.list(l.bed);
  w.list(l.seat);
  w.list(l.step_at);
  w.list(l.step_height);
  w.list(l.cluster_at);
  w.list(l.cluster_size);
  w.list(l.knick);
  w.put(l.knickpoints);
  w.put(l.lip_convexity);
  w.put(l.steep_left);
  w.put(l.trough_pulled);
  w.put(l.bank_moved);
  w.list(l.asym);
  w.list(l.swell);
  w.list(l.flood_left);
  w.list(l.flood_right);
  w.list(l.entrenchment);
  w.list(l.sediment);
  w.put(l.keep);
  w.put(l.trunk);
  w.put(static_cast<u8>(l.mouth));
  w.put(static_cast<u8>(l.outlet));
  w.put(l.mouth_level);
  w.put(l.outlet_level);
  w.list(l.widen);
}
// A hollow, field by field (a name is its length and its bytes).
void write_hollow(Writer& w, const Hollow& h) {
  w.put(static_cast<u8>(h.kind));
  for (const f64 v :
       {h.level_m, h.spill_m, h.floor_m, h.floor_x, h.floor_z, h.spill_x, h.spill_z, h.area_m2,
        h.volume_m3, h.catchment_m2, h.extent_m, h.inflow_m3s, h.loss_m3s, h.water_m2, h.water_m3})
    w.put(v);
  w.put(static_cast<u32>(h.name.size()));
  w.bytes.append(h.name);
  // An infilled hollow's floor (format 6): the grid's corner, its sides and its heights.
  w.put(h.fill_x_mm);
  w.put(h.fill_z_mm);
  w.put(h.fill_nx);
  w.put(h.fill_nz);
  w.list(h.fill_mm);
}
bool read_hollow(Reader& r, Hollow& h) {
  const u8 kind = r.get<u8>();
  if (kind > static_cast<u8>(HollowKind::Infilled)) return false;
  h.kind = static_cast<HollowKind>(kind);
  for (f64* v : {&h.level_m, &h.spill_m, &h.floor_m, &h.floor_x, &h.floor_z, &h.spill_x, &h.spill_z,
                 &h.area_m2, &h.volume_m3, &h.catchment_m2, &h.extent_m, &h.inflow_m3s, &h.loss_m3s,
                 &h.water_m2, &h.water_m3})
    *v = r.get<f64>();
  const u32 size = r.get<u32>();
  if (!r.ok || static_cast<usize>(r.end - r.at) < size) return false;
  h.name.assign(r.at, size);
  r.at += size;
  h.fill_x_mm = r.get<i64>();
  h.fill_z_mm = r.get<i64>();
  h.fill_nx = r.get<u32>();
  h.fill_nz = r.get<u32>();
  r.list(h.fill_mm);
  // A floor is a whole grid on an infilled hollow, and nothing on any other.
  const u64 points = u64{h.fill_nx} * h.fill_nz;
  if (!r.ok || h.fill_mm.size() != points) return false;
  return h.kind == HollowKind::Infilled ? h.fill_nx >= 2 && h.fill_nz >= 2 : points == 0;
}
bool read_link(Reader& r, ChannelLink& l) {
  r.list(l.cells);
  r.list(l.line);
  l.length_m = r.get<f64>();
  l.slope = r.get<f64>();
  l.meander = r.get<f64>();
  l.head = r.get<u8>() != 0;
  l.seed = r.get<u64>();
  l.area_end = r.get<u32>();
  r.list(l.reach);
  r.list(l.step_depth);
  r.list(l.bed);
  r.list(l.seat);
  r.list(l.step_at);
  r.list(l.step_height);
  r.list(l.cluster_at);
  r.list(l.cluster_size);
  r.list(l.knick);
  l.knickpoints = r.get<u32>();
  l.lip_convexity = r.get<f64>();
  l.steep_left = r.get<u32>();
  l.trough_pulled = r.get<u32>();
  l.bank_moved = r.get<u32>();
  r.list(l.asym);
  r.list(l.swell);
  r.list(l.flood_left);
  r.list(l.flood_right);
  r.list(l.entrenchment);
  r.list(l.sediment);
  l.keep = r.get<u32>();
  l.trunk = r.get<u32>();
  l.mouth = r.get<u8>() != 0;
  l.outlet = r.get<u8>() != 0;
  l.mouth_level = r.get<f64>();
  l.outlet_level = r.get<f64>();
  r.list(l.widen);
  if (!r.ok) return false;
  // What every reader of a link indexes by a point of its line is one a point, or absent.
  const u32 m = l.line.size();
  const auto per_point = [m](u32 size) { return size == 0 || size == m; };
  if (!per_point(l.reach.size()) || !per_point(l.step_depth.size()) || !per_point(l.bed.size()) ||
      !per_point(l.seat.size()) || !per_point(l.knick.size()) || !per_point(l.asym.size()) ||
      !per_point(l.swell.size()) || !per_point(l.flood_left.size()) ||
      !per_point(l.flood_right.size()) || !per_point(l.entrenchment.size()) ||
      !per_point(l.sediment.size()) || !per_point(l.widen.size()) ||
      l.flood_left.size() != l.flood_right.size())
    return false;
  if (l.step_at.size() != l.step_height.size() || l.cluster_at.size() != l.cluster_size.size() ||
      l.keep > m)
    return false;
  for (const u32 i : l.step_at)
    if (i >= m) return false;
  for (const u32 i : l.cluster_at)
    if (i >= m) return false;
  return true;
}
u64 parse_key(std::string_view text, bool& ok) {
  u64 key = 0;
  ok = text.size() == 16;
  for (const char c : text) {
    const u32 digit = c >= '0' && c <= '9'   ? static_cast<u32>(c - '0')
                      : c >= 'a' && c <= 'f' ? static_cast<u32>(c - 'a') + 10
                                             : 16u;
    if (digit > 15) ok = false;
    key = key << 4 | (digit & 15u);
  }
  return key;
}
}  // namespace

u64 plan_layer_hash(const ChannelLayer& layer) {
  ChannelLayer copy = layer;
  copy.plan.clear();
  JsonWriteOptions compact;
  compact.pretty = false;
  // **The water is not what a plan is made from** (W120): `flow` is left out of the hashed text
  // altogether, so a layer hashes as it did before the field existed and naming a spring keeps
  // every plan already made.
  const JsonValue whole = schema::to_json(copy);
  JsonValue hashed = JsonValue::object();
  // Nor is the wind the plan's bodies are written with (W122; `plan_bodies_json` reads it when
  // the bodies are written, and no line, bed or hollow depends on it).
  for (const auto& member : whole.as_object())
    if (member.first != "flow" && member.first != "basin_wind_m_s")
      hashed.set(member.first, member.second);
  // **Unless a hollow's kind depends on it** (W122; channels.md, "Hollows"): where the layer
  // names a loss — evaporation, seepage or a basin's leak — whether a hollow fills is the runoff
  // and the sources against it, so those two are part of what the plan was made from. With no
  // loss every hollow fills whatever the water, and the key is what it was.
  bool losses = copy.basin_evaporation_mm_y > 0 || copy.basin_seepage_mm_y > 0;
  for (const ChannelBasin& b : copy.basins)
    losses = losses || b.leak_m3s > 0;
  if (losses) {
    JsonValue balance = JsonValue::object();
    balance.set("runoff_l_s_km2", JsonValue(static_cast<f64>(copy.flow.runoff_l_s_km2)));
    JsonValue sources = JsonValue::array();
    for (const ChannelSource& s : copy.flow.sources) {
      JsonValue one = JsonValue::array();
      for (const f64 v : {s.at.x, s.at.z, static_cast<f64>(s.flow_m3s), static_cast<f64>(s.season),
                          static_cast<f64>(static_cast<u8>(s.kind))})
        one.push_back(JsonValue(v));
      sources.push_back(std::move(one));
    }
    balance.set("sources", std::move(sources));
    hashed.set("flow_balance", std::move(balance));
  }
  const std::string text = write_json(hashed, compact);
  return hash_combine(hash_bytes(text.data(), text.size()), k_channels_version);
}
std::string plan_key_text(u64 key) {
  char name[24];
  std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(key));
  return name;
}
std::string plan_path(std::string_view dir, u64 key) {
  return io::join_path(dir, "plan-" + plan_key_text(key) + ".channel-plan");
}
namespace {
// The root a scene's derived data takes when no host names one: the repository's `ddc/` above the
// scene, else `ddc/` beside it.
std::string scene_root(std::string_view scene_dir) {
  std::string root;
  std::error_code ec;
  const auto from = std::filesystem::absolute(
      scene_dir.empty() ? std::filesystem::path(".") : std::filesystem::path(scene_dir), ec);
  if (!ec) root = geometry::find_ddc_root(from.generic_string());
  if (root.empty()) root = io::join_path(scene_dir, "ddc");
  return root;
}
std::string channels_dir(std::string_view root) {
  std::error_code ec;
  const std::string dir =
      std::filesystem::absolute(io::join_path(root, "channels"), ec).generic_string();
  return ec ? std::string() : dir;
}

// The open water's level: it alone stands over ground this far down and this far from the region.
f64 far_below(const void*, i64, i64) noexcept { return -1e6; }

// **Whether the mask dries ground the plan could otherwise find water on** (W383; channels.md,
// "One plan"): a dry node over the lattice `n` whose ground on `ground` is below the open body's
// level. The lattice's own points miss a hollow narrower than their spacing, and the line asks the
// water between them, so the plan's key takes this beside them. The ground is asked and not the
// mask alone, since the mask a scene's placements are handed is of the ground its edits left: a
// node the edits lowered is not a difference on the ground the plan is made from.
bool reach_dries(const ChannelNetwork& n, const scene_gen::Ground& ground,
                 const scene_gen::Exclusion& water) {
  const scene_gen::OpenReach& reach = water.open_reach();
  if (reach.empty()) return false;
  scene_gen::Ground deep;
  deep.surface_fn = &far_below;
  constexpr i64 k_far_mm = 4'000'000'000;
  f64 sea = 0;
  if (!water.water_level_mm(deep, n.x_mm - k_far_mm, n.z_mm - k_far_mm, sea)) return false;
  // A point takes its nearest node's answer, and a node of the mask's rim, on land, is dry for a
  // neighbour below the level: so that neighbour may stand up to two steps outside the lattice.
  const i64 step = reach.spacing_mm(), past = 2 * step;
  const i64 x0 = n.x_mm - past, x1 = n.x_mm + i64{n.width - 1} * n.spacing_mm + past;
  const i64 z0 = n.z_mm - past, z1 = n.z_mm + i64{n.depth - 1} * n.spacing_mm + past;
  constexpr u32 k_side = scene_gen::k_open_reach_block;
  const std::span<const u32> table = reach.table();
  const std::span<const u32> bits = reach.bits();
  for (u32 b = 0; b < reach.blocks_x() * reach.blocks_z(); ++b) {
    if (table[b] == scene_gen::k_open_reach_no_block) continue;
    const u32 first = table[b] * scene_gen::k_open_reach_block_words;
    const i64 corner_x = reach.corner_x_mm() + i64{b % reach.blocks_x() * k_side} * step;
    const i64 corner_z = reach.corner_z_mm() + i64{b / reach.blocks_x() * k_side} * step;
    for (u32 at = 0; at < k_side * k_side; ++at) {
      if (((bits[first + at / 32u] >> (at % 32u)) & 1u) == 0u) continue;
      const i64 x = corner_x + i64{at % k_side} * step;
      const i64 z = corner_z + i64{at / k_side} * step;
      if (x < x0 || x > x1 || z < z0 || z > z1) continue;
      if (ground.surface_mm(x, z) < sea) return true;
    }
  }
  return false;
}
}  // namespace

bool derived_dir(std::string_view ddc, std::string_view scene_dir, std::string& out,
                 std::string& error) {
  const std::string root = ddc.empty() ? scene_root(scene_dir) : std::string(ddc);
  std::error_code ec;
  out = std::filesystem::absolute(io::join_path(root, "channels"), ec).generic_string();
  if (ec || io::make_directories(out) != io::Status::Ok) {
    error = "channels: cannot make the derived-data directory " + out;
    return false;
  }
  return true;
}

std::string plan_bytes(const ChannelPlan& plan) {
  Writer w;
  const ChannelNetwork& n = plan.network;
  w.put(k_plan_magic);
  w.put(k_plan_format);
  w.put(k_channels_version);
  w.put(static_cast<u32>(n.links.size()));
  w.put(plan.key);
  w.put(plan.layer_hash);
  w.put(plan.seed);
  w.put(n.width);
  w.put(n.depth);
  w.put(n.x_mm);
  w.put(n.z_mm);
  w.put(n.spacing_mm);
  w.put(n.length_m);
  w.put(n.water.mouths);
  w.put(n.water.dropped);
  w.put(n.water.outlets);
  w.put(n.water.confluences);
  w.put(n.water.points_removed);
  w.list(n.heads);
  for (const ChannelLink& l : n.links)
    write_link(w, l);
  w.put(static_cast<u32>(n.basins.hollows.size()));
  for (const Hollow& h : n.basins.hollows)
    write_hollow(w, h);
  w.put(n.basins.breached);
  w.put(n.basins.breached_max_m);
  w.put(n.basins.breached_area_m2);
  w.put(n.basins.passes);
  w.put(hash_bytes(w.bytes.data(), w.bytes.size()));
  return std::move(w.bytes);
}
bool read_plan(std::string_view bytes, ChannelPlan& out, std::string& error) {
  out = {};
  const auto refuse = [&](const char* why) {
    out = {};
    error = std::string("channels: the plan file ") + why;
    return false;
  };
  if (bytes.size() < 4 * sizeof(u32) + sizeof(u64)) return refuse("is too short to be one");
  Reader r{bytes.data(), bytes.data() + bytes.size() - sizeof(u64)};
  if (r.get<u32>() != k_plan_magic) return refuse("is not a channel plan");
  if (r.get<u32>() != k_plan_format || r.get<u32>() != k_channels_version)
    return refuse("was written by another version of the channels capability");
  u64 closing = 0;
  std::memcpy(&closing, r.end, sizeof(u64));
  if (closing != hash_bytes(bytes.data(), bytes.size() - sizeof(u64)))
    return refuse("does not hash to what it closes with");
  const u32 links = r.get<u32>();
  ChannelNetwork& n = out.network;
  out.key = r.get<u64>();
  out.layer_hash = r.get<u64>();
  out.seed = r.get<u64>();
  n.width = r.get<u32>();
  n.depth = r.get<u32>();
  n.x_mm = r.get<i64>();
  n.z_mm = r.get<i64>();
  n.spacing_mm = r.get<i64>();
  n.length_m = r.get<f64>();
  n.water.mouths = r.get<u32>();
  n.water.dropped = r.get<u32>();
  n.water.outlets = r.get<u32>();
  n.water.confluences = r.get<u32>();
  n.water.points_removed = r.get<u64>();
  r.list(n.heads);
  // A link is at least its scalars: a count the bytes cannot hold is refused before it is sized.
  if (!r.ok || static_cast<usize>(r.end - r.at) / 64 < links)
    return refuse("names more links than it holds");
  n.links.resize(links);
  for (ChannelLink& l : n.links)
    if (!read_link(r, l)) return refuse("holds a link whose arrays disagree");
  for (const ChannelLink& l : n.links)
    if (l.trunk != ~0u && l.trunk >= links) return refuse("holds a link whose trunk is no link");
  const u32 hollows = r.get<u32>();
  // A hollow is at least its kind, its fifteen numbers, its name's length and its floor's
  // corner, sides and count.
  if (!r.ok || static_cast<usize>(r.end - r.at) / 153 < hollows)
    return refuse("names more hollows than it holds");
  n.basins.hollows.resize(hollows);
  for (Hollow& h : n.basins.hollows)
    if (!read_hollow(r, h)) return refuse("holds a hollow that is not one");
  n.basins.breached = r.get<u32>();
  n.basins.breached_max_m = r.get<f64>();
  n.basins.breached_area_m2 = r.get<f64>();
  n.basins.passes = r.get<u32>();
  if (!r.ok || r.at != r.end) return refuse("is not the length its contents say");
  return true;
}

namespace {
f64 one_height(const void* context, i64, i64) noexcept { return *static_cast<const f64*>(context); }

// **The link of a plan that ends in the open sea where the sea's water cannot get to** (W383;
// channels.md, "One plan"), or ~0u: a mouth at the open body's level whose wet side the mask holds
// dry and no other body covers. The planner asks the same mask of the same side (`apply_water`), so
// a plan made with the mask has no such mouth there. Asked in plan and of levels alone, since the
// ground a named plan is read on may be the one its cuts lowered.
u32 mouth_out_of_reach(const ChannelLayer& layer, const ChannelNetwork& network,
                       const scene_gen::Exclusion& water) {
  // The open body's level: it alone holds ground this far below everything and outside the region.
  scene_gen::Ground flat;
  flat.surface_fn = &one_height;
  const f64 deep = -1e6;
  flat.context = &deep;
  constexpr i64 k_far_mm = 4'000'000'000;
  f64 sea = 0;
  if (!water.water_level_mm(flat, scene_gen::nearest_mm(layer.region_min[0]) - k_far_mm,
                            scene_gen::nearest_mm(layer.region_min[1]) - k_far_mm, sea))
    return ~0u;
  const auto at_sea = [&](f64 level) { return std::abs(level - sea) < 1e-3; };
  // A lake of the plan's own that stands at the sea's level, to the millimetre, is told from it by
  // nothing the plan keeps: nothing is refused then.
  for (const Hollow& hollow : network.basins.hollows)
    if (hollow.body() && at_sea(hollow.level_m)) return ~0u;
  const f64 under = sea - 1.0;
  flat.context = &under;
  for (u32 k = 0; k < network.links.size(); ++k) {
    const ChannelLink& link = network.links[k];
    if (!link.mouth || link.line.size() < 2 || !at_sea(link.mouth_level)) continue;
    // The line ends on the dry side of the shoreline, at a whole millimetre: two past it, along the
    // last stretch, is the water's side.
    const WorldPos& end = link.line.back().at;
    for (u32 i = link.line.size() - 1; i-- > 0;) {
      const f64 dx = end.x - link.line[i].at.x, dz = end.z - link.line[i].at.z;
      const f64 run = std::sqrt(dx * dx + dz * dz);
      if (!(run > 1e-3)) continue;
      const i64 x_mm = scene_gen::nearest_mm(end.x + .002 * dx / run);
      const i64 z_mm = scene_gen::nearest_mm(end.z + .002 * dz / run);
      f64 other = 0;
      if (water.open_reach().dry_mm(x_mm, z_mm) && !water.water_level_mm(flat, x_mm, z_mm, other))
        return k;
      break;
    }
  }
  return ~0u;
}
}  // namespace

bool ensure_plan(const ChannelLayer& layer, const scene_gen::Context& context, std::string_view dir,
                 ChannelPlan& out, std::string& error) {
  out = {};
  if (!layer_in_range(layer, error)) return false;
  const u64 layer_hash = plan_layer_hash(layer);
  const auto read = [&](u64 key, bool& found) {
    std::string bytes;
    found = io::read_file(plan_path(dir, key), bytes) == io::Status::Ok;
    return found && read_plan(bytes, out, error);
  };
  const std::string remake =
      "; run `engine-content channels <scene> <out> --cut` and paste its cuts, its water_channels "
      "and the entry's plan again";
  if (!layer.plan.empty()) {
    // A named plan: the entry stands on ground its plan's cuts lowered, and plans nothing.
    bool ok = false;
    const u64 key = parse_key(layer.plan, ok);
    if (!ok) return fail(error, "plan (16 hexadecimal digits, as engine-content channels prints)");
    bool found = false;
    if (!read(key, found)) {
      if (found) return false;
      error = "channels: the plan " + layer.plan + " the entry names is not in " +
              std::string(dir) + remake;
      return false;
    }
    if (out.key != key || out.layer_hash != layer_hash || out.seed != context.world_seed) {
      out = {};
      // **Where a loss is named the water is part of the plan** (W129; channels.md, "Discharge"):
      // a hollow's lake stands where its inflow meets its losses, so another runoff or another
      // source moves a lake, its shoreline and the lines that end at it, and the plan is made
      // again. Today's water over the same plan is `stage`, which no plan is keyed by.
      const bool losses = layer.basin_evaporation_mm_y > 0 || layer.basin_seepage_mm_y > 0 ||
                          std::any_of(layer.basins.begin(), layer.basins.end(),
                                      [](const ChannelBasin& b) { return b.leak_m3s > 0; });
      error = "channels: the plan " + layer.plan +
              " was made from another layer or another world seed than this entry's";
      if (losses)
        error +=
            ", or from another flow.runoff_l_s_km2 or flow.sources: the entry names a loss "
            "(basin_evaporation_mm_y, basin_seepage_mm_y or a basin's leak_m3s), so its lakes "
            "stand where those meet it and a change to them re-plans. More water over this plan "
            "is flow.stage, which re-plans nothing";
      error += remake;
      return false;
    }
    // **Made over a sea that is not there** (W383): the scene holds its open body to where its
    // water can get to and the plan was made before it did, so its cuts run into a dry basin and
    // stop at a shoreline nothing stands at. Asked on the ground before any edit alone, which is
    // the ground the mask of the plan's own cook was made on: where the host hands an uncut ground
    // beside this one, the mask is of the ground the edits left, and a cut may have shut an inlet.
    if (context.exclusion != nullptr && !context.exclusion->open_reach().empty() &&
        context.uncut_ground.fn == nullptr) {
      const u32 k = mouth_out_of_reach(layer, out.network, *context.exclusion);
      if (k != ~0u) {
        const WorldPos end = out.network.links[k].line.back().at;
        char where[96];
        std::snprintf(where, sizeof(where), "link %u at (%.1f, %.1f)", k, end.x, end.z);
        error = "channels: the plan " + layer.plan + " ends " + where +
                " in the open water, at a place that water cannot get to: it was made without "
                "water.open_reach" +
                remake + ", with `--tunable water.open_reach=true` on its line";
        out = {};
        return false;
      }
    }
    return true;
  }
  // No plan named: the ground is the ground before any cut, and the key is what the plan reads.
  ChannelNetwork n;
  jobs::JobSystem* jobs = context.jobs();
  if (!sample_lattice(layer, context.ground, jobs, n, error)) return false;
  u64 ground_hash = hash_bytes(n.ground_um.data(), n.ground_um.size() * sizeof(i64));
  if (context.exclusion != nullptr) {
    // The water bodies end a link at a shoreline: whether one covers each lattice point.
    Vector<u8> covered(n.ground_um.size(), 0);
    for (u32 i = 0; i < covered.size(); ++i)
      covered[i] =
          context.exclusion->excluded_mm(
              context.ground, n.x_mm + static_cast<i64>(i % n.width) * n.spacing_mm,
              n.z_mm + static_cast<i64>(i / n.width) * n.spacing_mm, scene_gen::k_exclude_water)
              ? 1
              : 0;
    ground_hash = hash_combine(ground_hash, hash_bytes(covered.data(), covered.size()));
    // And whether water is kept from any of it between them (W383). With no mask, or none of it
    // here, the key is what it was.
    if (reach_dries(n, context.ground, *context.exclusion))
      ground_hash = hash_combine(ground_hash, 0x5245414348ull);  // "REACH"
  }
  const u64 key = hash_combine(
      hash_combine(hash_combine(layer_hash, context.world_seed), ground_hash), 0x4348504C414Eull);
  bool found = false;
  if (read(key, found) && out.key == key && out.layer_hash == layer_hash &&
      out.seed == context.world_seed)
    return true;
  // A miss, or a file that is not this plan (a torn write, another version): made again.
  out = {};
  error.clear();
  if (!plan_from_lattice(layer, context.ground, context.world_seed, n, error, context.exclusion))
    return false;
  out.key = key;
  out.layer_hash = layer_hash;
  out.seed = context.world_seed;
  out.network = std::move(n);
  out.planned = true;
  // Best effort: a directory that cannot be written costs the next load its planning, not this one.
  (void)io::write_file_atomic(plan_path(dir, key), plan_bytes(out));
  return true;
}

namespace {

// **What `open` keeps** (W97b; channels.md, "A tile's bed, laid when it activates"): the plan's
// decisions and nothing built — each piece's recipe text, its placement and its tile. No mesh is
// listed as resident and no file is written: a tile hands its own piece's recipe when it activates,
// and the host builds it off the frame's thread through the derived-data cache (scene_gen.md, "A
// tile's meshes").
struct Entry {
  ChannelLayer layer;
  Vector<scene_gen::PlacementMesh> meshes;  // one a piece, its recipe in memory
  Vector<scene_gen::Placement> placements;  // one a piece; `mesh` its index in `meshes`
  Vector<scene_gen::TileCoord> tiles;       // per placement
  // The plan's network, kept for `plan_ground` by an entry that names no plan (whose cuts it
  // plans); empty for one that names its plan (whose cuts the scene carries).
  ChannelNetwork network;
};

bool refused(std::string* error, std::string message) {
  if (error) *error = std::move(message);
  return false;
}
constexpr const char* k_moving =
    "channels require static ground; a moving ground has no drainage to dress";

bool open(const JsonValue& params, const scene_gen::Context& context, void** state,
          std::string* error) {
  *state = nullptr;
  auto e = std::make_unique<Entry>();
  schema::ReadContext reader;
  if (!schema::from_json(e->layer, params, reader) || !reader.ok()) {
    std::string message = "engine.channels.ChannelLayer";
    for (const auto& d : reader.diagnostics)
      message += "; " + d.path + ": " + d.message;
    return refused(error, message);
  }
  if (context.stand.present()) return refused(error, k_moving);
  std::string why;
  std::string root;
  if (!derived_dir(context.ddc, context.dir, root, why)) return refused(error, why);
  // **The plan, never made again over cut ground** (channels.md, "One plan"): read from its file
  // when the entry names it or its key is cached, and made here only for an entry that names none,
  // whose ground is then the ground before any cut. The scene's water bodies reach it through the
  // exclusion the host built (W90; null: no mouths). **An entry that names no plan plans its own
  // cuts** (W97c, R144's hook; channels.md, "In a scene"), so it stands its plan on the ground
  // before any edit, `Context::uncut()`: the planning pass and the second open, on the ground
  // those cuts lowered, make one plan under one key.
  scene_gen::Context planning = context;
  if (e->layer.plan.empty()) planning.ground = context.uncut();
  ChannelPlan plan;
  if (!ensure_plan(e->layer, planning, root, plan, why)) {
    // **The host's root wins, the plan's too** (T112; channels.md, "In a scene"): a host that
    // names a derived-data root reads the plan there and nowhere else, as it reads the ground's
    // set there over the scene's own `tiles.ddc` (T90). A plan left under the scene's own root is
    // not read from it; the refusal says where it is, so the two can be given one root.
    bool ok = false;
    const u64 key = parse_key(e->layer.plan, ok);
    const std::string own = channels_dir(scene_root(context.dir));
    if (ok && !context.ddc.empty() && !own.empty() && own != root &&
        io::exists(plan_path(own, key)))
      why += "; it is in " + own +
             ", under the scene's own root: the host's derived-data root wins over the scene's, so "
             "give the host and `engine-content channels` the same --ddc";
    return refused(error, why);
  }
  Vector<PlacedPiece> pieces;
  if (!place_pieces(e->layer, plan.network, context.ground, context.tile_size, pieces, why))
    return refused(error, why);
  for (const PlacedPiece& piece : pieces) {
    std::string text = piece_json(piece.recipe);
    char name[64];
    std::snprintf(name, sizeof(name), "channel-%016llx.channel.json",
                  static_cast<unsigned long long>(piece_source_hash(piece.recipe)));
    // The recipe is handed, not written: `path` is where its file would be, which names it.
    scene_gen::PlacementMesh mesh(io::join_path(root, name), std::string("channels/") + name, 0,
                                  std::move(text), piece_reach_m(piece.recipe));
    scene_gen::Placement at;
    at.position = piece.origin;
    at.mesh = e->meshes.size();
    at.id = piece.id;
    e->placements.push_back(at);
    e->tiles.push_back(piece.tile);
    e->meshes.push_back(std::move(mesh));
  }
  if (e->layer.plan.empty()) e->network = std::move(plan.network);
  *state = e.release();
  return true;
}
void close(void* state) noexcept { delete static_cast<Entry*>(state); }

// **The cuts, planned and not pasted** (W97c; R144; channels.md, "In a scene"): an entry that names
// no plan hands its network's cuts — `terrain_cuts_json`, the blocks `engine-content channels
// --cut` writes — as the ground's edits, so the scene carries none and the ground is the one the
// pasted cuts made, under the same key. An entry that names its plan stands on cuts the scene
// carries, and plans none: the two forms are one entry's two spellings, never both.
bool plan_ground(void* state, const scene_gen::Context&, scene_gen::GroundPlan& out,
                 std::string* error) {
  const auto& e = *static_cast<Entry*>(state);
  if (!e.layer.plan.empty()) return true;
  const JsonValue cuts = terrain_cuts_json(e.layer, e.network);
  for (const JsonValue& cut : cuts.as_array()) {
    scene::TerrainEdit edit;
    schema::ReadContext reader;
    if (!schema::from_json(edit, cut, reader) || !reader.ok())
      return refused(error, "channels: a planned cut is not an engine.scene.TerrainEdit");
    out.edits.push_back(std::move(edit));
  }
  return true;
}
bool expand(void* state, const scene_gen::Context& c, scene_gen::Placements& out,
            std::string* error) {
  if (c.stand.present()) return refused(error, k_moving);
  const auto& e = *static_cast<Entry*>(state);
  const u32 offset = out.meshes.size();
  for (const auto& m : e.meshes)
    out.meshes.push_back(m);
  for (const auto& p : e.placements) {
    auto at = p;
    at.mesh += offset;
    out.instances.push_back(at);
    ++out.things;
  }
  return true;
}
// A tile's piece arrives with the tile (`Placements::meshes`): nothing is resident before it, so
// the entry lists no `meshes` at all, and its placement indexes the list it is handed with.
bool tile(void* state, scene_gen::TileCoord tile, const scene_gen::Context& c,
          scene_gen::Placements& out, std::string* error) {
  if (c.stand.present()) return refused(error, k_moving);
  const auto& e = *static_cast<Entry*>(state);
  for (u32 i = 0; i < e.placements.size(); ++i)
    if (e.tiles[i] == tile) {
      auto at = e.placements[i];
      at.mesh = out.meshes.size();
      out.meshes.push_back(e.meshes[e.placements[i].mesh]);
      out.instances.push_back(at);
      ++out.things;
    }
  return true;
}
bool occupies(const void* state, scene_gen::TileCoord tile) noexcept {
  for (const auto& t : static_cast<const Entry*>(state)->tiles)
    if (t == tile) return true;
  return false;
}
u8 representation(const void*, const scene_gen::Context&) noexcept { return 0; }
constexpr scene_gen::PlacementGeneratorDesc k_channels{.name = "channels",
                                                       .open = &open,
                                                       .close = &close,
                                                       .expand = &expand,
                                                       .tile = &tile,
                                                       .occupies = &occupies,
                                                       .representation = &representation,
                                                       .tile_meshes = true,
                                                       .plan_ground = &plan_ground,
                                                       // hands the pieces open kept, writes none
                                                       .tile_reentrant = true};
const scene_gen::Registrar k_registrar{k_channels};
}  // namespace
}  // namespace engine::channels
