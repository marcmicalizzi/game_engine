#pragma once

// Interior cells (docs/subsystems/city.md, "Interior cells"; plan 13 §13.2 and §13.4; P30): a
// building's rooms made **a floor at a time**, near an observer, instead of all at once.
//
// A cell is one floor of a building whose units each stand on one floor (`splits_by_floor`), and
// the whole building for the rest (a house, whose one unit spans its floors, and a warehouse). A
// cell's content is a function of the building's **shell** — the building at `Stage::Floors`, whose
// every draw is made — and the cell's index, and of nothing else: not of which other cells are
// made, nor of the order they were made in. So a floor let go and made again is the same floor.
//
// This header is the pure half: the states, what a cell holds in each, what stands in for it, and
// the policy that says which state a cell should be in. interior_cells.h keeps the cells of many
// buildings and moves them. **Nothing in the engine calls either yet**: a city's tiles are made
// whole, as they were (`tile_proxies`), until a world is told otherwise.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <domain/city/building.h>
#include <domain/city/fragment.h>
#include <domain/city/plan.h>

#include <memory>
#include <span>
#include <string>

namespace engine::city {

// What a cell holds, coarsest first.
enum class FloorState : u8 {
  // Nothing of its own. Outside: the facade the floors stage draws, four walls and a band of glass
  // a floor, made from the shell when it is asked for.
  Proxy = 0,
  // Its outside only: the exterior walls and the windows where its rooms put them.
  Planned = 1,
  // Its rooms: the description, the walls between them, and **the same outside**, box for box, so
  // nothing seen from the street changes when rooms are made or let go.
  Built = 2,
};
const char* floor_state_name(FloorState state) noexcept;

struct FloorRooms {
  std::unique_ptr<Building> rooms;  // the cell's description (`Grammar::generate_floor`); Built
  Vector<Proxy> outside;            // exterior walls, windows; Planned and Built
  Vector<Proxy> inside;             // every other wall; Built

  // The bytes of the arrays and of the description, by capacity.
  u64 bytes() const noexcept;
};

// The policy's distances and the budgets, read once from the tunables by `interior_tunables` and
// handed in; none is a claim about real buildings, and E16 (P37) is what measures them.
struct InteriorParams {
  f32 built_m = 12.0f;     // a cell this near an observer has rooms
  f32 planned_m = 96.0f;   // a cell this near has its own windows; past it, the facade's bands
  f32 hysteresis = 0.15f;  // a cell keeps a state until this fraction past the state's distance
  u32 max_built = 64;      // cells with rooms, over every building; 0: no limit
  u32 floors_per_job = 8;  // cells one job makes; 0: every one that is due
};
// Fills `params` from `city.interiors.*` (docs/subsystems/city.md, "Interior cells").
void interior_tunables(InteriorParams& params) noexcept;

// How many cells a building has: its floors, or one.
u32 cell_count(const Building& shell) noexcept;

// Makes what a cell gains by going from `from` to `to`, a state above it: the outside when `from`
// is Proxy, the rooms and the inside when `to` is Built. `scratch` is reused between calls. A pure
// function of the grammar's plan, the shell and the cell; any thread may call it with a grammar and
// a scratch of its own.
bool make_cell(Grammar& grammar, const Building& shell, u32 cell, FloorState from, FloorState to,
               Building& scratch, FloorRooms& out, std::string* error);

// The proxies that do not depend on any cell's state: every floor's slab, the roof and the cores.
void append_frame_proxies(const Building& shell, Vector<Proxy>& out);
// One cell's proxies in `state`, from what it holds. With the frame's, every cell Proxy is the
// building's proxies at the floors stage and every cell Built its proxies at the rooms stage.
void append_cell_proxies(const Plan& plan, const Building& shell, u32 cell, FloorState state,
                         const FloorRooms& held, Vector<Proxy>& out);

// ---- the policy ---------------------------------------------------------------------------------

struct FloorQuery {
  const Building& shell;
  Rect footprint;                       // on the plan, centimetres (`footprint_on_plan`)
  f64 base_m = 0.0;                     // the world height the building's elevations count from
  std::span<const WorldPos> positions;  // the observers the world's tiles stream around
  std::span<const f32> weights;         // one each; a score is a distance over a weight
  std::span<const FloorState> held;     // per cell, the state it was last given
  const InteriorParams& params;
};

struct FloorWant {
  FloorState state = FloorState::Proxy;
  // Smaller is wanted more: the order of building, and who a budget keeps. Never below zero (a
  // score that is, or is not a number, comes last).
  f32 score = 0.0f;
};

// Which state each cell of one building should be in: a function and its context, so a game can
// hand its own (a door opened, a lift called, a window looked through) without this module knowing.
// It sees one building; the budget over all of them is `InteriorCells`' and holds for any policy.
struct FloorPolicy {
  void (*fn)(void* context, const FloorQuery& query, std::span<FloorWant> out) noexcept = nullptr;
  void* context = nullptr;
};

// The default: the distance from the nearest observer to the cell's box, in three dimensions, over
// the observer's weight — 0 on the floor itself, so a floor is told from the ones above and below
// it, which a tile's ground distance cannot do. An observer whose weight is not above zero or whose
// place is not finite is passed over.
void nearest_floors(void* context, const FloorQuery& query, std::span<FloorWant> out) noexcept;

}  // namespace engine::city
