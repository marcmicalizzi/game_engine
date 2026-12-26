#pragma once

// contacts capability (ADR-0027; docs/subsystems/contacts.md; roadmap S176): the system that turns
// the physics world's contacts and the walkers' footfalls into `Contact` events, and the one path
// from an event to a sound.
//
//   [x] schema types      schemas/contacts.schema: the kinds, the table, the marks, the event
//   [x] scheduler entry   "contacts.raise" in PostPhysics, only once a table with rows is installed
//   [ ] render passes     none: the mark's column waits for R467, the burst's for R474
//   [ ] derived data      none
//   [ ] protocol methods  none yet
//   [ ] tunables          none: every number is the document's
//   [x] LOD policy        the table's threshold and repeat times are the budget; no tier is read
//   [x] determinism       k_determinism below
//   [x] zero cost unused  no table: nothing registered, nothing allocated
//   [x] docs, tests, size table
//   [ ] bench             none: a tick with no new contact reads one list

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/flat_map.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/contacts/table.h>
#include <domain/events/events.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>

#include <compare>
#include <schemas/contacts.h>
#include <string>
#include <string_view>

namespace engine::contacts {

/// Determinism stance (ADR-0010): **hashed**. The events are a function of the physics world's
/// contacts, the steps handed in and the document's table, and the bus's delivery hash covers them.
/// The sound started from one is presentation, and nothing reads it back.
inline constexpr const char* k_determinism = "hashed";

/// What a body is made of, asked once for each body of a contact that made an event. `of` null:
/// every body is `Unknown`, which the rows against any surface answer.
struct BodySurfaces {
  const void* context = nullptr;
  SurfaceKind (*of)(const void* context, physics::BodyId body, u64 user_data) noexcept = nullptr;
};

/// One foot coming down, as whoever moves the walker reports it: `marks_passed` says when,
/// `GroundSurfaces::at` or a part's role what on.
struct Footstep {
  WorldPos position;
  Vec3 normal{0.0f, 1.0f, 0.0f};
  f32 speed_mps = 0.0f;  // the walker's, over the ground
  u64 walker = 0;
  u32 foot = 0;  // the joint the clip's mark names
  SurfaceKind shoe = SurfaceKind::Unknown;
  SurfaceKind ground = SurfaceKind::Unknown;
};

/// Counts since `install`.
struct ContactStats {
  u64 impacts = 0;    // new contacts between two bodies, sensors left out
  u64 steps = 0;      // footsteps handed in
  u64 soft = 0;       // impacts under `impact_min_mps`
  u64 repeated = 0;   // a pair, or a foot, inside its repeat time
  u64 below = 0;      // under its pair's first edge: silent by the table's word
  u64 unmatched = 0;  // raised with no row: the table has nothing for the pair, not even "any"
  u64 raised = 0;
  u64 refused = 0;  // the bus had no room
};

class ContactSystem {
 public:
  ContactSystem() = default;
  ENGINE_NON_COPYABLE(ContactSystem);

  /// Registers the event's type and the system, before the scheduler's first step. The bus, the
  /// world and `surfaces.context` outlive the scheduler's last one. **False for a table with no
  /// rows, and nothing is registered**: the scheduler's table, the bus and the heap are as they
  /// were. Once.
  bool install(sim::SimScheduler& scheduler, events::EventBus& bus, const physics::World& world,
               CompiledTable&& table, const BodySurfaces& surfaces = {});
  bool installed() const noexcept { return bus_ != nullptr; }

  /// A footstep for this tick, from the scheduler's own thread, before `PostPhysics`. The order of
  /// the calls does not matter: a tick's steps are raised by walker, then foot. Ignored when
  /// nothing is installed or the table has no `Step` row.
  void add_step(const Footstep& step);

  const CompiledTable& table() const noexcept { return table_; }
  events::EventType<Contact> event_type() const noexcept { return type_; }
  const ContactStats& stats() const noexcept { return stats_; }

 private:
  // A pair of bodies, or a walker and a foot, that made an event lately.
  struct RecentKey {
    u64 a = 0;
    u64 b = 0;
    ContactSource source = ContactSource::Impact;
    constexpr auto operator<=>(const RecentKey&) const noexcept = default;
  };
  struct QueuedStep {
    Footstep step;
    u32 order = 0;
  };

  static void tick(sim::SystemContext& context, sim::Batch batch);
  void raise_impacts(events::Emitter& emit, u64 now, i64 step_us);
  void raise_steps(events::Emitter& emit, u64 now, i64 step_us);
  void raise(events::Emitter& emit, Contact& contact, const RecentKey& key, u64 now, u64 ticks);
  void forget(u64 now, i64 step_us);

  events::EventBus* bus_ = nullptr;
  const physics::World* world_ = nullptr;
  BodySurfaces surfaces_;
  CompiledTable table_;
  events::EventType<Contact> type_;
  Vector<QueuedStep> steps_;
  FlatMap<RecentKey, u64> recent_;  // to the tick of its last event
  u64 forget_at_ = 0;
  u64 physics_tick_ = 0;  // the world's step whose contacts were read last
  ContactStats stats_;
};

/// Where a sound is started: the host binds its stage's two calls (`world_sound::SoundStage::clip`
/// and `play`), or a game module's.
struct SoundPort {
  void* context = nullptr;
  /// A declared clip by name. False: the scene declares none.
  bool (*clip)(void* context, std::string_view name, u32& out) = nullptr;
  /// `gain` is linear, under the clip's own.
  void (*play)(void* context, u32 clip, const WorldPos& position, f32 gain) = nullptr;
};

/// The sound of an event: a subscriber of the bus like any other. A game that wants its own answer
/// subscribes to the same type; one that wants only its own does not bind this.
class ContactSounds {
 public:
  ContactSounds() = default;
  ENGINE_NON_COPYABLE(ContactSounds);

  /// Subscribes, before the first delivery; `system` and `port.context` outlive the bus's last.
  /// False when `system` is not installed. `missing`, when given, takes the table's sound names the
  /// scene does not declare, a line each: their events are counted and not heard.
  bool bind(events::EventBus& bus, const ContactSystem& system, const SoundPort& port,
            std::string* missing = nullptr);

  u64 played() const noexcept { return played_; }
  u64 undeclared() const noexcept { return undeclared_; }

 private:
  static void handle(void* context, const events::Event& event, events::Emitter& emit);

  const ContactSystem* system_ = nullptr;
  SoundPort port_;
  Vector<u32> clips_;  // by the table's sound; `k_no_sound` for one the scene does not declare
  u64 played_ = 0;
  u64 undeclared_ = 0;
};

}  // namespace engine::contacts
