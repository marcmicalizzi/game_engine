// Interior cells, the pure half (docs/subsystems/city.md, "Interior cells"): one cell made alone,
// what stands in for it, and the default policy.
#include "building_proxies.h"

#include <core/base/assert.h>
#include <domain/city/interior.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace engine::city {

namespace {

// Choices, none of them sourced (city.md, "Interior cells"): `built_m` is three or four storeys
// either way, `planned_m` is where the ring makes a building's rooms today (one and a half 64 m
// tiles), and the two counts bound a frame's hand-over and a street of towers.
tunables::Float interiors_built{
    "city.interiors.built_m", 12.0, 0.0, 4096.0,
    "Metres from an observer within which a floor's rooms are made"};
tunables::Float interiors_planned{
    "city.interiors.planned_m", 96.0, 0.0, 65536.0,
    "Metres from an observer within which a floor is drawn with its own windows"};
tunables::Float interiors_hysteresis{
    "city.interiors.hysteresis", 0.15, 0.0, 4.0,
    "The fraction past a state's distance at which a floor leaves it"};
tunables::Int interiors_max_built{
    "city.interiors.max_built", 64, 0, 1 << 20,
    "Floors with rooms, over every building; those refused are counted (0: no limit)"};
tunables::Int interiors_per_job{"city.interiors.floors_per_job", 8, 0, 1 << 20,
                                "Floors one job makes (0: every one that is due)"};

template <class T>
void copy_exact(Vector<T>& to, const Vector<T>& from) {
  to.clear();
  to.reserve(from.size());
  to.append(std::span<const T>(from.data(), from.size()));
}

// The description a cell keeps, its arrays no larger than what is in them: the scratch it is copied
// from keeps the room it grew to.
std::unique_ptr<Building> keep(const Building& b) {
  auto out = std::make_unique<Building>();
  out->lot = b.lot;
  out->lot_id = b.lot_id;
  out->seed = b.seed;
  out->archetype = b.archetype;
  out->civic = b.civic;
  out->stage = b.stage;
  out->front = b.front;
  out->origin_x = b.origin_x;
  out->origin_z = b.origin_z;
  out->footprint = b.footprint;
  out->lot_rect = b.lot_rect;
  out->bay_x_cm = b.bay_x_cm;
  out->bay_z_cm = b.bay_z_cm;
  out->corridor_cm = b.corridor_cm;
  for (u32 k = 0; k < 4; ++k)
    out->exposed[k] = b.exposed[k];
  copy_exact(out->floors, b.floors);
  copy_exact(out->cores, b.cores);
  copy_exact(out->spaces, b.spaces);
  copy_exact(out->units, b.units);
  copy_exact(out->walls, b.walls);
  copy_exact(out->openings, b.openings);
  copy_exact(out->zones, b.zones);
  copy_exact(out->links, b.links);
  out->occupancy = b.occupancy;
  return out;
}

template <class T>
u64 bytes_of(const Vector<T>& v) noexcept {
  return u64{v.capacity()} * sizeof(T);
}

// How far `x` is outside [lo, hi].
f64 outside_by(f64 x, f64 lo, f64 hi) noexcept { return std::max({lo - x, x - hi, 0.0}); }

}  // namespace

const char* floor_state_name(FloorState state) noexcept {
  switch (state) {
    case FloorState::Proxy: return "proxy";
    case FloorState::Planned: return "planned";
    case FloorState::Built: return "built";
  }
  return "unknown";
}

u64 FloorRooms::bytes() const noexcept {
  u64 n = bytes_of(outside) + bytes_of(inside);
  if (rooms != nullptr) {
    const Building& b = *rooms;
    n += sizeof(Building) + bytes_of(b.floors) + bytes_of(b.cores) + bytes_of(b.spaces) +
         bytes_of(b.units) + bytes_of(b.walls) + bytes_of(b.openings) + bytes_of(b.zones) +
         bytes_of(b.links);
  }
  return n;
}

void interior_tunables(InteriorParams& params) noexcept {
  params.built_m = static_cast<f32>(interiors_built.get());
  params.planned_m = static_cast<f32>(interiors_planned.get());
  params.hysteresis = static_cast<f32>(interiors_hysteresis.get());
  params.max_built = static_cast<u32>(interiors_max_built.get());
  params.floors_per_job = static_cast<u32>(interiors_per_job.get());
}

u32 cell_count(const Building& shell) noexcept {
  return splits_by_floor(shell.archetype) ? static_cast<u32>(shell.floors.size()) : 1u;
}

bool make_cell(Grammar& grammar, const Building& shell, u32 cell, FloorState from, FloorState to,
               Building& scratch, FloorRooms& out, std::string* error) {
  out.rooms.reset();
  out.outside.clear();
  out.inside.clear();
  if (to <= from) return true;
  if (cell >= cell_count(shell)) {
    if (error != nullptr)
      *error = "lot " + std::to_string(shell.lot_id) + " has no cell " + std::to_string(cell);
    return false;
  }
  const bool made = splits_by_floor(shell.archetype)
                        ? grammar.generate_floor(shell, cell, scratch, error)
                        : grammar.generate(shell.lot, Stage::Rooms, scratch, error);
  if (!made) return false;
  const bool outside = from == FloorState::Proxy;
  const bool inside = to == FloorState::Built;
  // Counted first, so what a cell keeps is as large as what it holds.
  u32 exterior = 0;
  u32 windows = 0;
  for (const Wall& w : scratch.walls)
    exterior += w.kind == WallKind::Exterior ? 1u : 0u;
  for (const Opening& o : scratch.openings)
    windows += o.kind == OpeningKind::Window ? 1u : 0u;
  if (outside) out.outside.reserve(exterior + windows);
  if (inside) out.inside.reserve(static_cast<u32>(scratch.walls.size()) - exterior);
  for (const Wall& w : scratch.walls) {
    if (w.kind == WallKind::Exterior) {
      if (outside) out.outside.push_back(wall_proxy(scratch, w));
    } else if (inside) {
      out.inside.push_back(wall_proxy(scratch, w));
    }
  }
  if (outside) {
    for (const Opening& o : scratch.openings) {
      if (o.kind == OpeningKind::Window) out.outside.push_back(window_proxy(scratch, o));
    }
  }
  if (inside) out.rooms = keep(scratch);
  return true;
}

void append_frame_proxies(const Building& shell, Vector<Proxy>& out) {
  for (u32 f = 0; f < shell.floors.size(); ++f)
    out.push_back(floor_slab_proxy(shell, f));
  append_roof_and_cores(shell, out);
}

void append_cell_proxies(const Plan& plan, const Building& shell, u32 cell, FloorState state,
                         const FloorRooms& held, Vector<Proxy>& out) {
  if (state == FloorState::Proxy) {
    const bool split = splits_by_floor(shell.archetype);
    const u32 first = split ? cell : 0u;
    const u32 last = split ? cell + 1 : static_cast<u32>(shell.floors.size());
    for (u32 f = first; f < last; ++f)
      append_facade_bands(plan.params.rules, shell, f, out);
    return;
  }
  out.append(std::span<const Proxy>(held.outside.data(), held.outside.size()));
  if (state == FloorState::Built)
    out.append(std::span<const Proxy>(held.inside.data(), held.inside.size()));
}

void nearest_floors(void* context, const FloorQuery& q, std::span<FloorWant> out) noexcept {
  (void)context;
  ENGINE_ASSERT(q.held.size() == out.size(), "a policy answers every cell it is asked about");
  const Building& b = q.shell;
  const bool split = splits_by_floor(b.archetype);
  const f64 x0 = static_cast<f64>(q.footprint.x0) / 100.0;
  const f64 x1 = static_cast<f64>(q.footprint.x1) / 100.0;
  const f64 z0 = static_cast<f64>(q.footprint.z0) / 100.0;
  const f64 z1 = static_cast<f64>(q.footprint.z1) / 100.0;
  const usize observers = std::min(q.positions.size(), q.weights.size());
  for (usize c = 0; c < out.size(); ++c) {
    f64 y0 = q.base_m;
    f64 y1 = q.base_m + static_cast<f64>(b.height_cm()) / 100.0;
    if (split) {
      const Floor& fl = b.floors[static_cast<u32>(c)];
      y0 = q.base_m + static_cast<f64>(fl.elevation_cm) / 100.0;
      y1 = y0 + static_cast<f64>(fl.height_cm) / 100.0;
    }
    f64 best = std::numeric_limits<f64>::infinity();
    for (usize o = 0; o < observers; ++o) {
      const f64 weight = static_cast<f64>(q.weights[o]);
      if (!(weight > 0.0)) continue;
      const WorldPos& p = q.positions[o];
      if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
      const f64 dx = outside_by(p.x, x0, x1);
      const f64 dy = outside_by(p.y, y0, y1);
      const f64 dz = outside_by(p.z, z0, z1);
      best = std::min(best, std::sqrt(dx * dx + dy * dy + dz * dz) / weight);
    }
    // A cell leaves a state farther out than it came in, so standing on the line moves nothing.
    const f64 held_past = 1.0 + static_cast<f64>(q.params.hysteresis);
    const f64 built = static_cast<f64>(q.params.built_m) *
                      (q.held[c] == FloorState::Built ? held_past : 1.0);
    const f64 planned = static_cast<f64>(q.params.planned_m) *
                        (q.held[c] != FloorState::Proxy ? held_past : 1.0);
    out[c].state = best <= built     ? FloorState::Built
                   : best <= planned ? FloorState::Planned
                                     : FloorState::Proxy;
    out[c].score = static_cast<f32>(
        std::min(best, static_cast<f64>(std::numeric_limits<f32>::max())));
  }
}

}  // namespace engine::city
