// The cells of many buildings (docs/subsystems/city.md, "Interior cells"): the policy asked, the
// budget held, one job at a time, and a hand-over that moves memory and makes none.
#include <core/log/log.h>
#include <domain/city/interior_cells.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace engine::city {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_city_interiors, "city.interiors");

}  // namespace

struct InteriorCells::Held {
  Building shell;  // read by a job in flight, so never written once added
  Rect footprint;  // on the plan
  f64 base_m = 0.0;
  Vector<CellRecord> cells;
  Vector<FloorRooms> rooms;  // one per cell
  bool gone = false;         // removed while a job may still be reading the shell
};

struct InteriorCells::Work {
  struct Slot {
    Held* building = nullptr;
    u32 cell = 0;
    FloorState from = FloorState::Proxy;
    FloorState to = FloorState::Proxy;
    bool ok = false;
    FloorRooms made;
  };

  explicit Work(const Plan& plan) : grammar(plan) {}

  Grammar grammar;
  Building scratch;
  std::string error;  // the last refusal's sentence
  Vector<Slot> slots;
  Vector<FloorRooms> graves;
  Vector<std::unique_ptr<Held>> dead;
};

InteriorCells::InteriorCells(const Plan& plan, const InteriorParams& params, FloorPolicy policy,
                             jobs::JobSystem* jobs)
    : plan_(plan), params_(params), policy_(policy), jobs_(jobs) {
  if (policy_.fn == nullptr) policy_ = FloorPolicy{&nearest_floors, nullptr};
  work_ = std::make_unique<Work>(plan);
}

InteriorCells::~InteriorCells() {
  if (jobs_ != nullptr && started_) jobs_->wait(counter_);
}

u32 InteriorCells::find(u32 lot_id) const noexcept {
  const auto* at = std::lower_bound(
      held_.begin(), held_.end(), lot_id,
      [](const std::unique_ptr<Held>& h, u32 id) { return h->shell.lot_id < id; });
  return static_cast<u32>(at - held_.begin());
}

const InteriorCells::Held* InteriorCells::held(u32 lot_id) const noexcept {
  const u32 i = find(lot_id);
  return i < held_.size() && held_[i]->shell.lot_id == lot_id ? held_[i].get() : nullptr;
}

bool InteriorCells::add(Building&& shell, f64 base_m, std::string* error) {
  const char* why = nullptr;
  if (shell.lot >= plan_.lots.size() || plan_.lots[shell.lot].id != shell.lot_id) {
    why = " is not one of this plan's";
  } else if (shell.stage != Stage::Floors || shell.floors.empty()) {
    why = " is not at the floors stage";
  } else if (held(shell.lot_id) != nullptr) {
    why = " is held already";
  }
  if (why != nullptr) {
    if (error != nullptr) *error = "lot " + std::to_string(shell.lot_id) + why;
    return false;
  }
  auto h = std::make_unique<Held>();
  h->footprint = footprint_on_plan(shell);
  h->base_m = base_m;
  const u32 cells = cell_count(shell);
  h->cells.resize_exact(cells);
  h->rooms.resize_exact(cells);
  h->shell = std::move(shell);
  const u32 at = find(h->shell.lot_id);
  held_.insert(at, std::move(h));
  reserve_lists();
  return true;
}

// Every list an update writes, at the most it can hold: a cell is ranked once, and goes to its
// grave at most twice in one update, once from its record and once from a job's slot. The job's own
// lists are matched to these when one starts.
void InteriorCells::reserve_lists() {
  u32 total = 0;
  u32 most = 0;
  for (const std::unique_ptr<Held>& h : held_) {
    total += h->cells.size();
    most = std::max(most, h->cells.size());
  }
  ranks_.reserve(total);
  states_.reserve(most);
  wants_.reserve(most);
  graves_.reserve(total * 2);
  dead_.reserve(held_.size());
}

bool InteriorCells::remove(u32 lot_id) {
  const u32 i = find(lot_id);
  if (i >= held_.size() || held_[i]->shell.lot_id != lot_id) return false;
  held_[i]->gone = true;
  dead_.push_back(std::move(held_[i]));
  held_.erase_at(i);
  return true;
}

void InteriorCells::update(std::span<const WorldPos> positions, std::span<const f32> weights) {
  if (started_ && !counter_.done()) {
    ++stats_.waited;
    return;
  }
  step(positions, weights);
}

void InteriorCells::settle(std::span<const WorldPos> positions, std::span<const f32> weights) {
  for (;;) {
    if (jobs_ != nullptr && started_) jobs_->wait(counter_);
    step(positions, weights);
    if (!started_ && stats_.pending == 0) return;
  }
}

// No job is running here: it was never started, or its counter reads done.
void InteriorCells::step(std::span<const WorldPos> positions, std::span<const f32> weights) {
  ask(positions, weights);
  collect();
  let_go();
  start();
  if (jobs_ == nullptr) collect();
  count();
}

bool InteriorCells::sooner(const Rank& a, const Rank& b) noexcept {
  if (a.key != b.key) return a.key < b.key;
  if (a.lot_id != b.lot_id) return a.lot_id < b.lot_id;
  return a.cell < b.cell;
}

void InteriorCells::ask(std::span<const WorldPos> positions, std::span<const f32> weights) {
  ranks_.clear();
  for (u32 i = 0; i < held_.size(); ++i) {
    Held& h = *held_[i];
    const u32 n = h.cells.size();
    states_.resize(n);
    wants_.resize(n);
    for (u32 c = 0; c < n; ++c) {
      states_[c] = h.cells[c].want;
      wants_[c] = FloorWant{};
    }
    const FloorQuery query{.shell = h.shell,
                           .footprint = h.footprint,
                           .base_m = h.base_m,
                           .positions = positions,
                           .weights = weights,
                           .held = std::span<const FloorState>(states_.data(), n),
                           .params = params_};
    policy_.fn(policy_.context, query, std::span<FloorWant>(wants_.data(), n));
    for (u32 c = 0; c < n; ++c) {
      CellRecord& cell = h.cells[c];
      // A score that is not a number would leave the order below undefined: such a cell is last.
      const f32 score =
          wants_[c].score >= 0.0f ? wants_[c].score : std::numeric_limits<f32>::max();
      cell.want = wants_[c].state;
      cell.score = score;
      if (cell.want != FloorState::Built) continue;
      // A floor that has its place keeps it against one no nearer than the band, so two floors at
      // the budget's edge are not traded back and forth by a step.
      const f32 band = states_[c] == FloorState::Built ? 1.0f + params_.hysteresis : 1.0f;
      ranks_.push_back(Rank{score / band, h.shell.lot_id, c, i});
    }
  }
  stats_.refused = 0;
  if (params_.max_built == 0 || ranks_.size() <= params_.max_built) return;
  std::sort(ranks_.begin(), ranks_.end(), sooner);
  for (u32 k = params_.max_built; k < ranks_.size(); ++k)
    held_[ranks_[k].building]->cells[ranks_[k].cell].want = FloorState::Planned;
  stats_.refused = ranks_.size() - params_.max_built;
}

void InteriorCells::collect() {
  if (!started_) return;
  started_ = false;
  for (Work::Slot& slot : work_->slots) {
    Held& h = *slot.building;
    if (h.gone) {
      ++stats_.discarded;
      continue;
    }
    CellRecord& cell = h.cells[slot.cell];
    if (!slot.ok) {
      cell.failed = 1;
      ++stats_.failed;
      ENGINE_LOG_ERROR(log_city_interiors, "a floor could not be made",
                       log::field("lot", h.shell.lot_id), log::field("cell", slot.cell),
                       log::field("why", work_->error));
      continue;
    }
    // As much of it as is still wanted: a floor now only Planned keeps the outside it was made.
    const FloorState to = std::min(cell.want, slot.to);
    if (to <= cell.state) {
      ++stats_.discarded;
      continue;
    }
    FloorRooms& rooms = h.rooms[slot.cell];
    if (slot.from == FloorState::Proxy) rooms.outside.swap(slot.made.outside);
    if (to == FloorState::Built) {
      rooms.inside.swap(slot.made.inside);
      rooms.rooms.swap(slot.made.rooms);
    }
    cell.state = to;
    ++cell.version;
    ++stats_.made;
  }
  // What was not taken stays in the slots, and the next job frees it (`run`).
}

void InteriorCells::let_go() {
  for (const std::unique_ptr<Held>& h : held_) {
    for (u32 c = 0; c < h->cells.size(); ++c) {
      CellRecord& cell = h->cells[c];
      if (cell.want >= cell.state) continue;
      FloorRooms& rooms = h->rooms[c];
      FloorRooms grave;
      grave.rooms.swap(rooms.rooms);
      grave.inside.swap(rooms.inside);
      if (cell.want == FloorState::Proxy) grave.outside.swap(rooms.outside);
      graves_.push_back(std::move(grave));
      cell.state = cell.want;
      ++cell.version;
      ++stats_.dropped;
    }
  }
}

void InteriorCells::start() {
  ranks_.clear();
  for (u32 i = 0; i < held_.size(); ++i) {
    const Held& h = *held_[i];
    for (u32 c = 0; c < h.cells.size(); ++c) {
      const CellRecord& cell = h.cells[c];
      if (cell.want <= cell.state || cell.failed != 0) continue;
      ranks_.push_back(Rank{cell.score, h.shell.lot_id, c, i});
    }
  }
  const u32 due = ranks_.size();
  const u32 take = params_.floors_per_job == 0 ? due : std::min(due, params_.floors_per_job);
  stats_.pending = due - take;
  bool leftovers = false;  // floors nobody took, still in the last job's slots
  for (const Work::Slot& slot : work_->slots)
    leftovers = leftovers || slot.made.rooms != nullptr || slot.made.outside.capacity() > 0 ||
                slot.made.inside.capacity() > 0;
  if (take == 0 && graves_.empty() && dead_.empty() && !leftovers) return;

  Work& work = *work_;
  // Nothing in here is freed on this thread: the leftovers go with the rest of the dead.
  if (leftovers) {
    for (Work::Slot& slot : work.slots)
      graves_.push_back(std::move(slot.made));
  }
  work.slots.clear();
  // Swapped below, so both of a pair are as large; nothing here grows unless a building was added.
  work.slots.reserve(params_.floors_per_job == 0
                         ? ranks_.capacity()
                         : std::min(ranks_.capacity(), params_.floors_per_job));
  work.graves.reserve(graves_.capacity());
  work.dead.reserve(dead_.capacity());
  work.graves.swap(graves_);
  work.dead.swap(dead_);
  if (take < due) std::sort(ranks_.begin(), ranks_.end(), sooner);
  for (u32 k = 0; k < take; ++k) {
    Held& h = *held_[ranks_[k].building];
    const CellRecord& cell = h.cells[ranks_[k].cell];
    Work::Slot& slot = work.slots.emplace_back();
    slot.building = &h;
    slot.cell = ranks_[k].cell;
    slot.from = cell.state;
    slot.to = cell.want;
  }
  started_ = true;
  ++stats_.jobs;
  if (jobs_ == nullptr) {
    run(&work);
    return;
  }
  counter_.add(1);
  jobs_->schedule(jobs::Pool::Efficiency, jobs::Job{&InteriorCells::run, &work, &counter_});
}

// On a worker, or where `update` was called. It reads shells, which nothing writes, and writes the
// work it was given, which nothing else touches until the counter reads done.
void InteriorCells::run(void* data) noexcept {
  Work& work = *static_cast<Work*>(data);
  work.graves.clear();
  work.dead.clear();
  for (Work::Slot& slot : work.slots)
    slot.ok = make_cell(work.grammar, slot.building->shell, slot.cell, slot.from, slot.to,
                        work.scratch, slot.made, &work.error);
}

void InteriorCells::count() noexcept {
  stats_.buildings = held_.size();
  stats_.cells = stats_.planned = stats_.built = 0;
  for (const std::unique_ptr<Held>& h : held_) {
    stats_.cells += h->cells.size();
    for (const CellRecord& cell : h->cells) {
      stats_.planned += cell.state == FloorState::Planned ? 1u : 0u;
      stats_.built += cell.state == FloorState::Built ? 1u : 0u;
    }
  }
}

u64 InteriorCells::held_bytes() const noexcept {
  u64 n = 0;
  for (const std::unique_ptr<Held>& h : held_) {
    for (const FloorRooms& rooms : h->rooms)
      n += rooms.bytes();
  }
  return n;
}

const Building* InteriorCells::shell(u32 lot_id) const noexcept {
  const Held* h = held(lot_id);
  return h != nullptr ? &h->shell : nullptr;
}

const CellRecord* InteriorCells::cell(u32 lot_id, u32 index) const noexcept {
  const Held* h = held(lot_id);
  return h != nullptr && index < h->cells.size() ? &h->cells[index] : nullptr;
}

const FloorRooms* InteriorCells::rooms(u32 lot_id, u32 index) const noexcept {
  const Held* h = held(lot_id);
  return h != nullptr && index < h->rooms.size() ? &h->rooms[index] : nullptr;
}

bool InteriorCells::append_proxies(u32 lot_id, Vector<Proxy>& out) const {
  const Held* h = held(lot_id);
  if (h == nullptr) return false;
  append_frame_proxies(h->shell, out);
  for (u32 c = 0; c < h->cells.size(); ++c)
    append_cell_proxies(plan_, h->shell, c, h->cells[c].state, h->rooms[c], out);
  return true;
}

}  // namespace engine::city
