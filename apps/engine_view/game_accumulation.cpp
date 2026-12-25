#include "game_accumulation.h"

#include "flags.h"
#include "fly_camera.h"
#include "game_runner.h"

#include <core/log/log.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <cstring>
#include <string>

namespace engine::view {

ENGINE_LOG_CATEGORY_DEFINE(log_view_accumulation, "view.accumulation");

namespace {

template <usize N>
void copy_text(char (&out)[N], std::string_view text) noexcept {
  const usize n = text.size() < N - 1 ? text.size() : N - 1;
  if (n > 0) std::memcpy(out, text.data(), n);
  out[n] = '\0';
}

// A setting the run gave a value, with `--tunable` or in its `--tunables` file: its default counts,
// so a run that says `off` stays off (tunables.h, `named`).
bool run_named(const char* tunable) noexcept {
  const tunables::Tunable* const t = tunables::find(tunable);
  return t != nullptr && t->named();
}

// Why no game may move the accumulation the session resolved, or null.
const char* kept_by(const renderer::ResolvedSettings& resolved) noexcept {
  if (resolved.direct) return "the direct path keeps no history";
  if (resolved.reconstruction_provider[0] != '\0')
    return "a named provider stands in the accumulation's place";
  if (run_named("renderer.reconstruction.accumulation"))
    return "the run named it (renderer.reconstruction.accumulation)";
  // `engine` is the accumulation by its other name, and turns it on (settings.cpp).
  if (run_named("renderer.reconstruction.provider"))
    return "the run named it (renderer.reconstruction.provider)";
  return nullptr;
}

const char* accumulation_name(renderer::Accumulation accumulation) noexcept {
  switch (accumulation) {
    case renderer::Accumulation::Off: return "off";
    case renderer::Accumulation::On: return "on";
    case renderer::Accumulation::Mean: return "mean";
  }
  return "off";
}

}  // namespace

AccumulationRun accumulation_run(const Options& options, bool session,
                                 const SessionHeader* replayed) {
  AccumulationRun run;
  if (replayed != nullptr) {
    run.replay = true;
    run.native = "a replay draws native";
    run.recorded = replayed->game_accumulation;
  } else if (!options.benchmark.empty() || (!session && !options.camera_path.empty())) {
    // (A session somebody plays only starts at the path's first camera.)
    run.native = "a benchmark draws native";
  } else if (!options.capture.empty() || !options.marker_captures.empty()) {
    run.native = "a capture draws native";
  } else if (session && !options.offscreen) {
    run.native = nullptr;
  }
  return run;
}

void say_movable(const renderer::ResolvedSettings& resolved,
                 hotload::GraphicsState& state) noexcept {
  GameRunner::say_white(resolved, state);
  const char* const kept = kept_by(resolved);
  copy_text(state.accumulation, accumulation_name(resolved.accumulation));
  copy_text(state.accumulation_reason, kept != nullptr ? kept : "");
  state.accumulation_movable = kept == nullptr ? 1u : 0u;
}

void GameAccumulation::begin(const AccumulationRun& run) { run_ = run; }

void GameAccumulation::said(hotload::GraphicsState& state) noexcept {
  copy_text(start_, state.accumulation);
  copy_text(refusal_, state.accumulation_reason);
  movable_ = state.accumulation_movable != 0;
  if (run_.native != nullptr && movable_) {
    movable_ = false;
    copy_text(refusal_, run_.native);
  }
  // A replay tells its game what the recorded session told it, whatever this run resolved.
  if (run_.recorded.is_object()) {
    const JsonValue* const set = run_.recorded.find("set");
    const JsonValue* const movable = run_.recorded.find("movable");
    const JsonValue* const reason = run_.recorded.find("reason");
    if (set != nullptr && set->is_string()) copy_text(start_, set->as_string());
    movable_ = movable != nullptr && movable->is_bool() && movable->as_bool();
    copy_text(refusal_, reason != nullptr && reason->is_string() ? reason->as_string()
                                                                 : std::string_view());
  }
  start_on_ = on_ = std::string_view(start_) == "on";
  edges_ = handed_ = 0;
  put(state);
}

void GameAccumulation::restart(hotload::GraphicsState& state) noexcept {
  if (on_ != start_on_) {
    on_ = start_on_;
    ++edges_;
  }
  put(state);
}

const char* GameAccumulation::refuses(std::string_view name, bool have_graphics) const noexcept {
  if (name.empty()) return nullptr;
  if (name != "off" && name != "on") return "an accumulation engine-view does not have";
  if (!have_graphics) return "the accumulation before the session has a device";
  return movable_ ? nullptr : refusal_;
}

void GameAccumulation::set(std::string_view name, hotload::GraphicsState& state) noexcept {
  ++requests_;
  const bool on = name == "on";
  if (on == on_) return;
  on_ = on;
  ++edges_;
  // The last answer was to the last word: the next frame's says what became of this one.
  if (!run_.replay) reason_ = 0;
  put(state);
}

// The state's three fields: the name as set, and the device's reason only while it is set on.
void GameAccumulation::put(hotload::GraphicsState& state) const noexcept {
  using renderer::AccumulationOffReason;
  const auto reason = static_cast<AccumulationOffReason>(reason_);
  const bool device = on_ && (reason == AccumulationOffReason::NoMemory ||
                              reason == AccumulationOffReason::Failed);
  // Not moved, the name is the session's own word, which may be `mean`.
  copy_text(state.accumulation, on_ == start_on_ ? std::string_view(start_)
                                                 : std::string_view(on_ ? "on" : "off"));
  copy_text(state.accumulation_reason,
            device ? std::string_view(renderer::accumulation_off_reason_name(reason))
                   : std::string_view(refusal_));
  state.accumulation_movable = movable_ ? 1u : 0u;
}

void GameAccumulation::hand(renderer::SceneRenderer& renderer, hotload::GraphicsState& state) {
  if (edges_ != handed_) {
    if (run_.native != nullptr) {
      if (held_ == 0) {
        ENGINE_LOG_INFO(log_view_accumulation, "the game's accumulation is not drawn",
                        log::field("reason", run_.native));
      }
      held_ += edges_ - handed_;
    } else if (std::string why; !renderer.request_accumulation(on_, &why)) {
      ENGINE_LOG_WARN(log_view_accumulation, "the renderer refused the game's accumulation",
                      log::field("on", on_), log::field("error", why));
    }
    handed_ = edges_;
  }
  const renderer::AccumulationOffReason reason = renderer.accumulation_off_reason();
  drawn_ = reason == renderer::AccumulationOffReason::NotOff;
  switches_ = renderer.accumulation_switches();
  // A replay's game hears nothing of this machine's card: the recorded one heard its own.
  if (run_.replay || static_cast<u8>(reason) == reason_) return;
  reason_ = static_cast<u8>(reason);
  put(state);
}

JsonValue GameAccumulation::recording() const {
  JsonValue out = JsonValue::object();
  out.set("set", std::string_view(start_));
  out.set("movable", movable_);
  out.set("reason", std::string_view(refusal_));
  return out;
}

void GameAccumulation::summary(JsonValue& graphics, const hotload::GraphicsState& state) const {
  graphics.set("accumulation", std::string_view(state.accumulation));
  graphics.set("accumulation_movable", movable_);
  graphics.set("accumulation_reason", std::string_view(state.accumulation_reason));
  graphics.set("accumulation_requests", requests_);
  graphics.set("accumulation_held", held_);
  graphics.set("accumulation_switches", switches_);
  graphics.set("accumulation_drawn", drawn_);
}

}  // namespace engine::view
