#pragma once

// The bus side of hearing: a subscriber that keeps the tick's `Sound` events in the order the
// world event bus delivered them, which is a function of the world (docs/subsystems/events.md).
// A host resolves them after `EventsIn` and clears the inbox. A tick with no sound delivers
// nothing, so the inbox is empty and nothing runs (plan 11 §11.10).

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/events/events.h>

#include <schemas/perception.h>
#include <span>

namespace engine::perception {

class SoundInbox {
 public:
  SoundInbox() = default;
  ~SoundInbox() = default;
  ENGINE_NON_COPYABLE(SoundInbox);

  /// Registers `engine.perception.Sound` with the bus and subscribes to it. The inbox must
  /// outlive the bus's deliveries and must not move afterwards: the bus keeps its address.
  void attach(events::EventBus& bus);

  /// The type to raise a `Sound` with; invalid before `attach`.
  events::EventType<Sound> type() const noexcept { return type_; }

  /// Sounds delivered since the last `clear`, in delivery order.
  std::span<const Sound> sounds() const noexcept { return {sounds_.data(), sounds_.size()}; }
  void clear() noexcept { sounds_.clear(); }

 private:
  static void handle(void* context, const events::Event& event, events::Emitter& emit);

  Vector<Sound> sounds_;
  events::EventType<Sound> type_{};
};

}  // namespace engine::perception
