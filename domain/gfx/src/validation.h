#pragma once

// What `Device::create` asks of the validation layer, and the count of what the layer says (roadmap
// R536; docs/subsystems/gfx.md, "The validation layer's checks and its count"). Internal to gfx:
// device.cpp asks the loader what there is and hands the answer to `plan_validation`, and its debug
// messenger's callback counts into a `ValidationCounter`. Both are plain C++ with no backend type,
// so `tests/validation_tests.cpp` runs them with no device.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>

#include <atomic>
#include <string_view>

namespace engine::gfx::detail {

inline constexpr const char* k_validation_layer = "VK_LAYER_KHRONOS_validation";
// The instance extension through which the layer takes a list of extra checks at the instance's
// creation. The layer offers it, not the loader, so it is looked for among the layer's own.
inline constexpr const char* k_validation_features_extension = "VK_EXT_validation_features";
// The name the loader gives its own messages (its notes about other layers installed on the
// machine): they come through the same callback and are not the validation layer's.
inline constexpr std::string_view k_loader_message = "Loader Message";

// What the machine has, as device.cpp found it.
struct ValidationOffer {
  bool layer = false;                // the validation layer is installed
  bool validation_features = false;  // and offers k_validation_features_extension
};

// What became of the ask for the synchronization checks.
enum class SyncChecks : u8 {
  not_asked,    // the option is off, or validation itself is
  no_layer,     // asked, and the layer is not installed
  not_offered,  // asked, and the layer has no k_validation_features_extension
  enable,       // asked, and the instance is to be created with them
};

// What the instance is created with beyond what it always is. Both lists are empty when validation
// is off, and `extensions` is empty unless `sync` is `enable`.
struct ValidationPlan {
  Vector<const char*> layers;
  Vector<const char*> extensions;
  SyncChecks sync = SyncChecks::not_asked;
};

inline ValidationPlan plan_validation(bool validation, bool synchronization,
                                      const ValidationOffer& offer) {
  ValidationPlan plan;
  if (!validation) return plan;
  if (offer.layer) plan.layers.push_back(k_validation_layer);
  if (!synchronization) return plan;
  if (!offer.layer) {
    plan.sync = SyncChecks::no_layer;
  } else if (!offer.validation_features) {
    plan.sync = SyncChecks::not_offered;
  } else {
    plan.sync = SyncChecks::enable;
    plan.extensions.push_back(k_validation_features_extension);
  }
  return plan;
}

enum class MessageSeverity : u8 { other, warning, error };

// The messages since the last `take`. The layer calls back on whichever thread made the call it
// complains about, so the two counts are atomics; relaxed, because nothing else is published
// through them and a case reads them after the calls it counts have returned. Counting allocates
// nothing and takes no lock.
class ValidationCounter {
 public:
  void note(MessageSeverity severity, std::string_view id) noexcept {
    if (id == k_loader_message) return;
    if (severity == MessageSeverity::error) {
      errors_.fetch_add(1, std::memory_order_relaxed);
    } else if (severity == MessageSeverity::warning) {
      warnings_.fetch_add(1, std::memory_order_relaxed);
    }
  }
  // `counted` is the device's to say, so both leave it false.
  ValidationMessages read() const noexcept {
    ValidationMessages out;
    out.errors = errors_.load(std::memory_order_relaxed);
    out.warnings = warnings_.load(std::memory_order_relaxed);
    return out;
  }
  // Each count is read and put back to zero in one step, so a message that arrives meanwhile is in
  // this answer or the next and never in neither.
  ValidationMessages take() noexcept {
    ValidationMessages out;
    out.errors = errors_.exchange(0, std::memory_order_relaxed);
    out.warnings = warnings_.exchange(0, std::memory_order_relaxed);
    return out;
  }

 private:
  std::atomic<u64> errors_{0};
  std::atomic<u64> warnings_{0};
};

}  // namespace engine::gfx::detail
