#pragma once

// **The frame accumulation as a game's own graphics setting** (hotload ABI 15, roadmap R496;
// docs/subsystems/apps.md, "The accumulation, switched by a game"): the bookkeeping between a
// module's `request_graphics` and `SceneRenderer::request_accumulation`. The runner holds one.
//
// **Two things are kept apart.** What the setting is *set* to moves on the tick the module asks, so
// a module reads its own word back on the same tick in every run of the same input. What is *drawn*
// follows when the renderer has it, which is the machine's business: only a live window is ever
// handed it, and the reason a card gave is all of it a module can read.
//
// **A recorded game takes one course.** A live session writes what its game was told of the setting
// at its start into the recording's header, and a replay tells its game the same: the same requests
// are accepted on the same ticks, and none of them is handed to the renderer, which draws native.

#include <core/base/types.h>
#include <core/json/json_value.h>
#include <foundation/hotload/module_abi.h>

#include <string_view>

namespace engine::renderer {
class SceneRenderer;
struct ResolvedSettings;
}  // namespace engine::renderer

namespace engine::view {

struct Options;
struct SessionHeader;

// Who runs, as the accumulation asks it. The default is a host with no live window.
struct AccumulationRun {
  // Why every picture of this run stays as it was loaded, or null for a live session.
  const char* native = "a run with no live window draws native";
  bool replay = false;
  JsonValue recorded;  // a replay's header's `game.accumulation`; null where it has none
};

// Live is a window somebody plays: an interactive session on a window that is not a replay and
// measures or captures nothing. `replayed` is a replay's header, or null.
AccumulationRun accumulation_run(const Options& options, bool session,
                                 const SessionHeader* replayed);

// What the session resolved, in the state's own fields: the scene's white (R400,
// `GameRunner::say_white`) and the accumulation, whose request is refused on the direct path,
// beside a named provider and where the run named the setting itself.
void say_movable(const renderer::ResolvedSettings& resolved,
                 hotload::GraphicsState& state) noexcept;

class GameAccumulation {
 public:
  void begin(const AccumulationRun& run);
  // The state the session resolved (`GameRunner::set_graphics`), narrowed by who runs: its three
  // fields are this object's from here on.
  void said(hotload::GraphicsState& state) noexcept;
  // A new run: the setting where the session started, as the scene's white is (R400).
  void restart(hotload::GraphicsState& state) noexcept;
  // Why a request naming `name` is refused, or null: an empty name asks nothing.
  const char* refuses(std::string_view name, bool have_graphics) const noexcept;
  // An accepted one, "off" or "on". No allocation: a module may say it every tick.
  void set(std::string_view name, hotload::GraphicsState& state) noexcept;
  // Before a frame is submitted: a change since the last to the renderer, and what the device said
  // of it to the state. Nothing is handed over by a run that is not live.
  void hand(renderer::SceneRenderer& renderer, hotload::GraphicsState& state);

  // The header's block, `{set, movable, reason}`: what the game was told at the session's start.
  JsonValue recording() const;
  // The summary's fields, beside the state's own.
  void summary(JsonValue& graphics, const hotload::GraphicsState& state) const;

 private:
  void put(hotload::GraphicsState& state) const noexcept;

  AccumulationRun run_;
  char start_[24] = {};    // as the session was told it, and where a new run starts
  char refusal_[96] = {};  // why no request may move it; empty where one may
  bool movable_ = false;
  bool on_ = false;        // the setting as set
  bool start_on_ = false;
  u8 reason_ = 0;          // `renderer::AccumulationOffReason` as last handed to the state
  u32 edges_ = 0;          // changes of the setting, and how many the renderer has heard
  u32 handed_ = 0;
  u32 requests_ = 0;
  u32 held_ = 0;           // changes a replay kept from the renderer
  bool drawn_ = false;
  u64 switches_ = 0;
};

}  // namespace engine::view
