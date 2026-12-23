#pragma once

// The cells of many buildings, and who moves them (docs/subsystems/city.md, "Interior cells"; P30).
//
// The owner hands buildings in as **shells** (`Stage::Floors`, made on any thread by
// `generate_buildings`) and calls `update` once a frame with the observers its tiles stream around.
// An update
//
//   1. asks the policy which state every cell should be in, and holds the cells with rooms to the
//      budget, the nearest first: one refused is Planned instead, and counted;
//   2. installs what the last job made, by moving it, where the cell still wants it, and throws the
//      rest away, counted;
//   3. lets go of what is no longer wanted, whose memory the next job frees;
//   4. starts one job on the efficiency pool for the nearest cells that are due.
//
// One job is in flight at a time, and while it is, an update does nothing: a job is
// `floors_per_job` floors, so a cell being made when its observer leaves is finished, found
// unwanted by the next update, and let go without ever being drawn. With no job system the cells
// are made where `update` is called, which is what a test, a tool and a loading screen want.
//
// **An update that moves nothing allocates nothing and frees nothing**: every list it uses is
// reserved when a building is added, and what a cell let go is freed by the next job. One that
// moves floors through the job system allocates nothing either, but for the first job after an
// `add`, which grows the job's lists to match. `add` itself allocates on the thread that calls it,
// which a world's frame may not do: city.md, "Interior cells", says what a default owes for it.
//
// A building is held **once**, whichever tiles it touches, so a floor has one state. This keeps no
// count of those tiles: the caller removes a building when the last of them goes, and gives each
// box to the tile it is anchored in (the same section).

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/world.h>
#include <domain/city/interior.h>

#include <memory>
#include <span>
#include <string>

namespace engine::city {

// Per cell, walked every update. 12 bytes.
struct CellRecord {
  f32 score = 0.0f;  // the policy's, at the last update
  u32 version = 0;   // moves whenever the cell's state does
  FloorState state = FloorState::Proxy;
  FloorState want = FloorState::Proxy;
  u8 failed = 0;  // its making was refused once, and is not asked for again
  u8 reserved = 0;
};

struct InteriorStats {
  // As the last update left them.
  u32 buildings = 0;
  u32 cells = 0;
  u32 planned = 0;  // cells in each state; the rest are Proxy
  u32 built = 0;
  u32 refused = 0;  // cells the policy gave rooms and the budget did not
  u32 pending = 0;  // cells due that no job has yet
  // Since the object was made.
  u64 made = 0;       // cells a job made and an update installed
  u64 dropped = 0;    // cells let go to a lower state
  u64 discarded = 0;  // cells a job made that nobody wanted by then
  u64 failed = 0;
  u64 jobs = 0;
  u64 waited = 0;  // updates that found a job still running
};

class InteriorCells {
 public:
  // `plan` and `jobs` outlive this. A policy with no function is the default, `nearest_floors`.
  InteriorCells(const Plan& plan, const InteriorParams& params, FloorPolicy policy = {},
                jobs::JobSystem* jobs = nullptr);
  ~InteriorCells();  // waits for the job in flight
  ENGINE_NON_COPYABLE(InteriorCells);

  // Takes a building's shell, every cell Proxy; `base_m` is the world height its elevations count
  // from. False with a sentence for a building not at `Stage::Floors`, of another plan, or already
  // held. Allocates: a tile's arrival calls it, not a frame that has none.
  bool add(Building&& shell, f64 base_m, std::string* error);
  // Lets a building go with everything its cells hold, by the lot's id. False when it is not held.
  bool remove(u32 lot_id);

  // Once a frame, on one thread. `positions` and `weights` are the observers' (`sim::ObserverSet`).
  void update(std::span<const WorldPos> positions, std::span<const f32> weights);
  // Updates and waits until nothing is due and nothing is in flight: a restart, a capture, a test.
  // It ends only for a policy that settles: one that gives the same observers another answer each
  // time it is asked keeps cells due for ever.
  void settle(std::span<const WorldPos> positions, std::span<const f32> weights);

  const InteriorStats& stats() const noexcept { return stats_; }
  // What the cells hold, by capacity (`FloorRooms::bytes`). Walks them all; not a frame's to ask.
  u64 held_bytes() const noexcept;

  // By the lot's id. Null, or Proxy, for a building not held or a cell it does not have.
  const Building* shell(u32 lot_id) const noexcept;
  const CellRecord* cell(u32 lot_id, u32 index) const noexcept;
  const FloorRooms* rooms(u32 lot_id, u32 index) const noexcept;
  // The building's proxies as its cells stand. False when it is not held.
  bool append_proxies(u32 lot_id, Vector<Proxy>& out) const;

 private:
  struct Held;
  struct Work;
  struct Rank {
    f32 key = 0.0f;
    u32 lot_id = 0;
    u32 cell = 0;
    u32 building = 0;  // index into held_
  };

  static void run(void* work) noexcept;
  static bool sooner(const Rank& a, const Rank& b) noexcept;
  u32 find(u32 lot_id) const noexcept;  // the index at which the lot is, or would be
  const Held* held(u32 lot_id) const noexcept;
  void reserve_lists();
  void step(std::span<const WorldPos> positions, std::span<const f32> weights);
  void ask(std::span<const WorldPos> positions, std::span<const f32> weights);
  void collect();
  void let_go();
  void start();
  void count() noexcept;

  const Plan& plan_;
  InteriorParams params_;
  FloorPolicy policy_;
  jobs::JobSystem* jobs_ = nullptr;
  Vector<std::unique_ptr<Held>> held_;  // by lot id, so the order of adding decides nothing
  Vector<Rank> ranks_;
  Vector<FloorState> states_;  // the policy's input and answer, one building at a time
  Vector<FloorWant> wants_;
  Vector<FloorRooms> graves_;           // freed by the next job
  Vector<std::unique_ptr<Held>> dead_;  // the same, whole buildings
  std::unique_ptr<Work> work_;          // the job's alone while one is in flight
  jobs::Counter counter_;
  bool started_ = false;  // work_ holds a job no update has collected
  InteriorStats stats_;
};

}  // namespace engine::city
