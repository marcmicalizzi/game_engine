#include <core/base/assert.h>
#include <domain/contacts/contacts.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace engine::contacts {

namespace {

// Pairs and steps a tick may hold before their storage grows once.
constexpr u32 k_reserved = 256;

// How many ticks a time covers: the first tick at or past its end is free again. A tick's length is
// whole microseconds, so 15 ticks of 60 Hz are 10 us short of a quarter second; a hundredth of a
// tick is given away so that a time an author wrote in ticks covers the ticks they meant.
u64 ticks_of(f64 seconds, i64 step_us) noexcept {
  if (step_us <= 0) return 1;
  const f64 ticks = std::ceil(seconds * 1.0e6 / static_cast<f64>(step_us) - 0.01);
  if (!(ticks > 1.0)) return 1;
  return ticks < 1.0e15 ? static_cast<u64>(ticks) : 1'000'000'000'000'000ull;
}

}  // namespace

bool ContactSystem::install(sim::SimScheduler& scheduler, events::EventBus& bus,
                            const physics::World& world, CompiledTable&& table,
                            const BodySurfaces& surfaces) {
  ENGINE_ASSERT(bus_ == nullptr, "contacts::ContactSystem::install: installed already");
  if (bus_ != nullptr || table.empty()) return false;
  bus_ = &bus;
  world_ = &world;
  surfaces_ = surfaces;
  table_ = std::move(table);
  type_ = bus.register_type<Contact>();
  steps_.reserve(k_reserved);
  recent_.reserve(k_reserved);
  // What the world did before this was installed is not this system's to tell.
  physics_tick_ = world.tick().value;

  sim::SystemDesc desc;
  desc.name = "contacts.raise";
  desc.phase = sim::TickPhase::PostPhysics;
  // The resource systems/bodies steps the world under. A host that steps its world itself does it
  // before this phase.
  desc.reads_resources = sim::resource_mask("bodies.world");
  desc.context = this;
  desc.tick = &ContactSystem::tick;
  scheduler.add_system(desc);
  return true;
}

void ContactSystem::add_step(const Footstep& step) {
  if (bus_ == nullptr || !table_.has(ContactSource::Step)) return;
  QueuedStep queued;
  queued.step = step;
  // A speed that is no number is a standing foot's, never the loudest row's.
  if (!std::isfinite(step.speed_mps) || step.speed_mps < 0.0f) queued.step.speed_mps = 0.0f;
  queued.order = steps_.size();
  steps_.push_back(queued);
}

void ContactSystem::tick(sim::SystemContext& context, sim::Batch batch) {
  auto* self = static_cast<ContactSystem*>(context.context);
  events::Emitter emit = self->bus_->emitter(context, batch);
  const u64 now = context.tick.value;
  self->forget(now, context.step.us);
  self->raise_impacts(emit, now, context.step.us);
  self->raise_steps(emit, now, context.step.us);
}

// The world's own order: by body pair, whichever worker met them (physics.md). A world that did not
// step this tick still holds its last step's contacts, which were told then.
void ContactSystem::raise_impacts(events::Emitter& emit, u64 now, i64 step_us) {
  const u64 stepped = world_->tick().value;
  if (stepped == physics_tick_) return;
  physics_tick_ = stepped;
  if (!table_.has(ContactSource::Impact)) return;
  const u64 ticks = ticks_of(table_.impact_repeat_s(), step_us);
  for (const physics::ContactEvent& event : world_->contact_events()) {
    if (event.phase != physics::ContactPhase::Begin || event.sensor) continue;
    ++stats_.impacts;
    if (event.approach_speed < table_.impact_min_mps()) {
      ++stats_.soft;
      continue;
    }
    Contact contact;
    contact.position = event.position;
    contact.normal = event.normal;  // from b towards a
    contact.strength = event.approach_speed;
    contact.subject = event.user_data_a;
    contact.other = event.user_data_b;
    contact.source = ContactSource::Impact;
    if (surfaces_.of != nullptr) {
      contact.subject_surface = surfaces_.of(surfaces_.context, event.a, event.user_data_a);
      contact.other_surface = surfaces_.of(surfaces_.context, event.b, event.user_data_b);
    }
    RecentKey key;
    key.a = event.a.handle.to_u64();
    key.b = event.b.handle.to_u64();
    key.source = ContactSource::Impact;
    raise(emit, contact, key, now, ticks);
  }
}

void ContactSystem::raise_steps(events::Emitter& emit, u64 now, i64 step_us) {
  if (steps_.empty()) return;
  std::sort(steps_.begin(), steps_.end(), [](const QueuedStep& l, const QueuedStep& r) {
    if (l.step.walker != r.step.walker) return l.step.walker < r.step.walker;
    if (l.step.foot != r.step.foot) return l.step.foot < r.step.foot;
    return l.order < r.order;
  });
  const u64 ticks = ticks_of(table_.step_repeat_s(), step_us);
  for (const QueuedStep& queued : steps_) {
    const Footstep& step = queued.step;
    ++stats_.steps;
    Contact contact;
    contact.position = step.position;
    contact.normal = step.normal;
    contact.strength = step.speed_mps;
    contact.subject = step.walker;
    contact.other = step.foot;
    contact.subject_surface = step.shoe;
    contact.other_surface = step.ground;
    contact.source = ContactSource::Step;
    RecentKey key;
    key.a = step.walker;
    key.b = step.foot;
    key.source = ContactSource::Step;
    raise(emit, contact, key, now, ticks);
  }
  steps_.clear();
}

void ContactSystem::raise(events::Emitter& emit, Contact& contact, const RecentKey& key, u64 now,
                          u64 ticks) {
  u64* last = recent_.find_value(key);
  if (last != nullptr && now - *last < ticks) {
    ++stats_.repeated;
    return;
  }
  const RowAnswer answer = table_.find(contact.source, contact.subject_surface,
                                       contact.other_surface, contact.strength);
  if (answer.match == RowMatch::Below) {
    ++stats_.below;
    return;
  }
  contact.match = answer.match;
  contact.row = answer.row != nullptr ? answer.row->row : k_no_row;
  if (answer.row == nullptr) ++stats_.unmatched;
  if (!emit.raise(type_, contact)) {
    ++stats_.refused;
    return;
  }
  ++stats_.raised;
  if (last != nullptr) {
    *last = now;
  } else {
    recent_.insert_or_assign(key, now);
  }
}

// Drops what is past its repeat time, once in the longer of the two times: what is kept is what
// made an event inside twice that.
void ContactSystem::forget(u64 now, i64 step_us) {
  if (now < forget_at_) return;
  const u64 impact = ticks_of(table_.impact_repeat_s(), step_us);
  const u64 step = ticks_of(table_.step_repeat_s(), step_us);
  forget_at_ = now + std::max(impact, step);
  for (u32 i = recent_.size(); i > 0; --i) {
    const u64 ticks = recent_.key_at(i - 1).source == ContactSource::Impact ? impact : step;
    if (now - recent_.value_at(i - 1) >= ticks) recent_.erase_at(i - 1);
  }
}

bool ContactSounds::bind(events::EventBus& bus, const ContactSystem& system, const SoundPort& port,
                         std::string* missing) {
  if (!system.installed() || port.clip == nullptr || port.play == nullptr) return false;
  system_ = &system;
  port_ = port;
  const CompiledTable& table = system.table();
  clips_.clear();
  clips_.reserve(table.sound_count());
  for (u32 i = 0; i < table.sound_count(); ++i) {
    u32 clip = k_no_sound;
    if (!port_.clip(port_.context, table.sound(i), clip)) {
      clip = k_no_sound;
      if (missing != nullptr) {
        missing->append(table.sound(i));
        missing->push_back('\n');
      }
    }
    clips_.push_back(clip);
  }
  const u16 types[] = {system.event_type().index};
  events::SubscriberDesc desc;
  desc.name = "contacts.sounds";
  desc.context = this;
  desc.types = types;
  desc.handle = &ContactSounds::handle;
  bus.subscribe(desc);
  return true;
}

void ContactSounds::handle(void* context, const events::Event& event, events::Emitter& emit) {
  (void)emit;
  auto* self = static_cast<ContactSounds*>(context);
  const Contact& contact = event.as(self->system_->event_type());
  const CompiledRow* row = self->system_->table().row(contact.row);
  if (row == nullptr || row->sound == k_no_sound) return;
  const u32 clip = self->clips_[row->sound];
  if (clip == k_no_sound) {
    ++self->undeclared_;
    return;
  }
  // Presentation: the decibels become a gain here and never reach an event, so no toolchain's `pow`
  // is in a hash.
  const f32 gain = std::pow(10.0f, row->level_db / 20.0f);
  self->port_.play(self->port_.context, clip, contact.position, gain);
  ++self->played_;
}

}  // namespace engine::contacts
