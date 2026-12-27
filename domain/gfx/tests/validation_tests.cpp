// engine-lint: allow-test-device-profile the options and what the layer says are the subject
// The validation layer's synchronization checks and the count of its messages (roadmap R536;
// docs/subsystems/gfx.md, "The validation layer's checks and its count"). The first four cases need
// no device. The last two open one with the checks asked for, and say so and return where the layer
// is not installed. The second of them makes one hazard on purpose, so an error line under
// `gfx.validation` in this suite's log that names a buffer copy is that case's and expected.

#include "../src/validation.h"

#include <core/base/types.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>

#include <doctest/doctest.h>

#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>

using namespace engine;

namespace {

using gfx::detail::MessageSeverity;
using gfx::detail::plan_validation;
using gfx::detail::SyncChecks;
using gfx::detail::ValidationCounter;
using gfx::detail::ValidationOffer;
using gfx::detail::ValidationPlan;

// The two copies of the device cases: host bytes into a buffer, and the same buffer's bytes back.
// The second reads what the first writes, in one command list, which is a hazard exactly when no
// barrier stands between them.
constexpr u64 k_bytes = 256;
constexpr gfx::BufferCopy k_copy_in{0, 0, k_bytes};
constexpr gfx::BufferCopy k_copy_out{0, 0, k_bytes};

constexpr u8 pattern(u64 i) { return static_cast<u8>((i * 7 + 3) & 0xff); }

// Records the two copies, with the barrier between them or without, submits them and waits. Returns
// the bytes that came back wrong, which only the form with the barrier promises to be none.
u32 copy_through(const gfx::Device& device, bool with_barrier) {
  std::string error;
  gfx::BufferResource up;
  gfx::BufferResource through;
  gfx::BufferResource down;
  REQUIRE_MESSAGE(gfx::create_buffer(device, k_bytes, gfx::BufferUsage::TransferSrc,
                                     /*host_visible=*/true, up, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, k_bytes,
                                     gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc,
                                     /*host_visible=*/false, through, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, k_bytes, gfx::BufferUsage::TransferDst,
                                     /*host_visible=*/true, down, &error),
                  error);
  REQUIRE(up.mapped != nullptr);
  REQUIRE(down.mapped != nullptr);
  for (u64 i = 0; i < k_bytes; ++i) {
    static_cast<u8*>(up.mapped)[i] = pattern(i);
  }
  std::memset(down.mapped, 0, static_cast<usize>(k_bytes));

  const bool submitted = gfx::submit_immediate(
      device,
      [&](gfx::CommandList commands) {
        commands.copy_buffer(up.buffer, through.buffer, k_copy_in);
        if (with_barrier) {
          gfx::transfer_barrier(commands, gfx::PipelineStage::Copy,
                                gfx::MemoryAccess::TransferRead);
        }
        commands.copy_buffer(through.buffer, down.buffer, k_copy_out);
      },
      &error);
  REQUIRE_MESSAGE(submitted, error);

  u32 wrong = 0;
  for (u64 i = 0; i < k_bytes; ++i) {
    if (static_cast<const u8*>(down.mapped)[i] != pattern(i)) ++wrong;
  }
  gfx::destroy_buffer(device, down);
  gfx::destroy_buffer(device, through);
  gfx::destroy_buffer(device, up);
  return wrong;
}

// Opens a device with validation on and, when `synchronization`, its synchronization checks asked
// for. False, with the reason said, where there is no device or no layer. A device that opens
// without the options and not with them is a fault of theirs and never a reason to skip.
bool open_validated(gfx::Device& device, bool synchronization) {
  std::string error;
  gfx::DeviceOptions options;
  options.validation = true;
  options.synchronization_validation = synchronization;
  if (!device.create(options, &error)) {
    CHECK_FALSE(error.empty());
    CHECK_FALSE(device.valid());
    gfx::Device plain;
    const bool opens_without = plain.create(gfx::DeviceOptions{});
    plain.destroy();
    REQUIRE_MESSAGE(!opens_without, "a device opens without validation and not with it: " << error);
    MESSAGE("skipped: device unavailable: " << error);
    return false;
  }
  if (!device.features().validation) {
    CHECK_FALSE(device.features().synchronization_validation);
    CHECK_FALSE(device.validation_messages().counted);
    MESSAGE("skipped: the validation layer is not installed, so nothing is checked or counted");
    return false;
  }
  return true;
}

}  // namespace

TEST_CASE("gfx: synchronization validation is off by default and no device counts nothing") {
  const gfx::DeviceOptions options{};
  CHECK_FALSE(options.validation);
  CHECK_FALSE(options.synchronization_validation);
  const gfx::DeviceFeatures features{};
  CHECK_FALSE(features.synchronization_validation);

  gfx::Device device;
  const gfx::ValidationMessages read = device.validation_messages();
  CHECK_FALSE(read.counted);
  CHECK(read.errors == 0);
  CHECK(read.warnings == 0);
  const gfx::ValidationMessages taken = device.take_validation_messages();
  CHECK_FALSE(taken.counted);
  CHECK(taken.errors == 0);
  CHECK(taken.warnings == 0);
}

TEST_CASE("gfx: what the instance asks of the validation layer follows from what there is") {
  const ValidationOffer nothing{false, false};
  const ValidationOffer layer_alone{true, false};
  const ValidationOffer everything{true, true};

  SUBCASE("validation off enables nothing whatever is installed or asked beside it") {
    for (const ValidationOffer& offer : {nothing, layer_alone, everything}) {
      for (const bool synchronization : {false, true}) {
        const ValidationPlan plan = plan_validation(false, synchronization, offer);
        CHECK(plan.layers.empty());
        CHECK(plan.extensions.empty());
        CHECK(plan.sync == SyncChecks::not_asked);
      }
    }
  }
  SUBCASE("validation alone enables the layer and no extension") {
    for (const ValidationOffer& offer : {layer_alone, everything}) {
      const ValidationPlan plan = plan_validation(true, false, offer);
      REQUIRE(plan.layers.size() == 1);
      CHECK(std::string_view(plan.layers[0]) == "VK_LAYER_KHRONOS_validation");
      CHECK(plan.extensions.empty());
      CHECK(plan.sync == SyncChecks::not_asked);
    }
    const ValidationPlan absent = plan_validation(true, false, nothing);
    CHECK(absent.layers.empty());
    CHECK(absent.extensions.empty());
    CHECK(absent.sync == SyncChecks::not_asked);
  }
  SUBCASE("the checks asked for with no layer enable nothing") {
    const ValidationPlan plan = plan_validation(true, true, nothing);
    CHECK(plan.layers.empty());
    CHECK(plan.extensions.empty());
    CHECK(plan.sync == SyncChecks::no_layer);
  }
  SUBCASE("a layer that does not offer them is enabled without them") {
    const ValidationPlan plan = plan_validation(true, true, layer_alone);
    CHECK(plan.layers.size() == 1);
    CHECK(plan.extensions.empty());
    CHECK(plan.sync == SyncChecks::not_offered);
  }
  SUBCASE("a layer that offers them is enabled with the extension that carries them") {
    const ValidationPlan plan = plan_validation(true, true, everything);
    CHECK(plan.layers.size() == 1);
    REQUIRE(plan.extensions.size() == 1);
    CHECK(std::string_view(plan.extensions[0]) == "VK_EXT_validation_features");
    CHECK(plan.sync == SyncChecks::enable);
  }
}

TEST_CASE("gfx: the validation count keeps errors and warnings apart and a take resets it") {
  ValidationCounter counter;
  counter.note(MessageSeverity::error, "SYNC-HAZARD");
  counter.note(MessageSeverity::error, "");
  counter.note(MessageSeverity::warning, "a warning");
  counter.note(MessageSeverity::other, "a note");
  // The loader's own, at any severity: not the layer's.
  counter.note(MessageSeverity::warning, "Loader Message");
  counter.note(MessageSeverity::error, "Loader Message");
  CHECK(counter.read().errors == 2);
  CHECK(counter.read().warnings == 1);
  CHECK(counter.read().errors == 2);  // a read resets nothing

  const gfx::ValidationMessages taken = counter.take();
  CHECK(taken.errors == 2);
  CHECK(taken.warnings == 1);
  CHECK(counter.read().errors == 0);
  CHECK(counter.read().warnings == 0);

  // The layer calls from any thread: none is lost.
  constexpr u32 k_each = 1000;
  auto speak = [&counter] {
    for (u32 i = 0; i < k_each; ++i) {
      counter.note(MessageSeverity::error, "an error");
      counter.note(MessageSeverity::warning, "a warning");
    }
  };
  std::thread first(speak);
  std::thread second(speak);
  std::thread third(speak);
  first.join();
  second.join();
  third.join();
  CHECK(counter.read().errors == 3 * k_each);
  CHECK(counter.read().warnings == 3 * k_each);
}

// The device case below rests on this: the bytes the second copy reads are bytes the first wrote.
TEST_CASE("gfx: the validation cases' second copy reads what their first one writes") {
  CHECK(k_copy_in.size > 0u);
  CHECK(k_copy_out.size > 0u);
  const u64 written_end = k_copy_in.dst_offset + k_copy_in.size;
  const u64 read_end = k_copy_out.src_offset + k_copy_out.size;
  CHECK(k_copy_in.dst_offset < read_end);
  CHECK(k_copy_out.src_offset < written_end);
  CHECK(written_end <= k_bytes);
  CHECK(read_end <= k_bytes);
  // And a copy that never ran cannot pass for one that did: the readback starts as zeros.
  u32 zeros = 0;
  for (u64 i = 0; i < k_bytes; ++i) {
    zeros += pattern(i) == 0 ? 1u : 0u;
  }
  CHECK(zeros <= 1u);
}

TEST_CASE("gfx: a device says whether the synchronization checks are on") {
  {
    gfx::Device device;
    if (!open_validated(device, true)) return;
    const bool synchronization_checks_on = device.features().synchronization_validation;
    REQUIRE(synchronization_checks_on);
    const bool messages_counted = device.validation_messages().counted;
    REQUIRE(messages_counted);
  }
  // Validation alone, the layer being there: counted, and the checks not claimed.
  gfx::Device device;
  if (!open_validated(device, false)) return;
  CHECK_FALSE(device.features().synchronization_validation);
  CHECK(device.validation_messages().counted);
}

// The missing barrier comes first: a count that has only ever read zero says nothing. The two
// halves record the same copies over buffers of the same kind and differ by the barrier alone, so
// the second half's zero is also what shows that the first half's message was about the barrier.
TEST_CASE("gfx: a missing barrier is counted and the same work with it counts nothing") {
  gfx::Device device;
  if (!open_validated(device, true)) return;
  const bool synchronization_checks_on = device.features().synchronization_validation;
  REQUIRE(synchronization_checks_on);
  const bool messages_counted = device.validation_messages().counted;
  REQUIRE(messages_counted);

  // What the device's own creation said is not this case's.
  (void)device.take_validation_messages();
  (void)copy_through(device, /*with_barrier=*/false);
  const gfx::ValidationMessages missing = device.take_validation_messages();
  MESSAGE("without the barrier: " << missing.errors << " errors, " << missing.warnings
                                  << " warnings");
  // An error and not any message: a warning given once at a first submission would land here too.
  REQUIRE(missing.errors >= 1u);
  const gfx::ValidationMessages after_take = device.validation_messages();
  REQUIRE(after_take.errors == 0);
  REQUIRE(after_take.warnings == 0);

  const u32 wrong = copy_through(device, /*with_barrier=*/true);
  const gfx::ValidationMessages placed = device.take_validation_messages();
  CHECK(placed.errors == 0);
  CHECK(placed.warnings == 0);
  CHECK(wrong == 0);
}
