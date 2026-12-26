#pragma once

// engine-host's operation methods (docs/plan/06-agent-tooling.md §6.9, docs/subsystems/protocol.md,
// "The day-one operations"): the rest of the plan's day-one list beside `render.*`.
//
//   content.build          ContentBuildParams  -> ContentBuildResult    build_content
//   session.events         SessionEventsParams -> SessionEventsResult   events
//   engine.budgets         BudgetsParams       -> BudgetsResult         get_budgets
//   session.run_headless   RunHeadlessParams   -> RunHeadlessResult     run_headless
//   engine.run_tests       RunTestsParams      -> RunTestsResult        run_tests
//   session.materialize    MaterializeParams   -> MaterializeResult     (the materialization
//   report)
//   session.state_hash     StateHashParams     -> StateHashResult       (05 §5.10's hash)
//   session.save_game      SaveGameParams      -> SaveGameResult        (03 §3.5's save game)
//   session.load_game      LoadGameParams      -> LoadGameResult        (and its load)
//   store.query            StoreQueryParams    -> StoreQueryResult      (06 §6.6's query(sql))
//   animation.library, .attach, .play   Animation*Params -> ...         (the world's clips, S36)
//
// `session.state_hash`, `.save_game` and `.load_game` are the world capability's
// (docs/subsystems/world.md, "Save and load") and answer 1006 in a build without it.
//
// They live in the app rather than in `domain/protocol` for the reason `render.*` does: each is
// over something above the protocol's layer — the content build (`domain/content_build`), the
// renderer's scenes, a runtime world of `domain/ecs` and the capabilities that tick in it, the
// store, the tissue validators — and a method over a module cannot be registered from below it.
// Their state reaches them through `protocol::Context::app`, which points at a `HostState`
// (host_state.h).
//
// Every capability they touch is optional (ADR-0027) and each is linked only when this
// configuration has it (CMakeLists.txt): a method that needs one that is missing answers 1006
// `Unavailable` naming it, and a method that merely reports less without one says so in its result.

#include <core/base/macros.h>
#include <core/containers/vector.h>
#include <domain/protocol/rpc.h>

#include <memory>
#include <string>
#include <string_view>

namespace engine::protocol {
class SessionManager;
}
namespace engine::animation {
class AnimationSystem;
class Library;
}  // namespace engine::animation
namespace engine::store {
class EventLog;
}

namespace engine::host {

// One session's runtime world: a materialization of the session's document, made by the first
// `session.run_headless` or `session.materialize` on that session and kept while the host runs, so
// a second call continues from the tick the first stopped at. Defined in ops_methods.cpp, because
// what it holds depends on the capabilities this build has: always the engine's `sim::SimScheduler`
// (the tick, the hooks, the write-back) and the materialization driver; with the ECS capability, a
// flecs world whose systems the scheduler runs, the entity store's hook, and the kinematics,
// animation, audio emitter and rigid body capabilities where they are built.
class RuntimeWorld;

class OpsHost {
 public:
  OpsHost() noexcept;
  ~OpsHost();
  ENGINE_NON_COPYABLE(OpsHost);

  // The session's world, made when `create` is set and it has none. Worlds of sessions that have
  // been closed are dropped first: session ids are never reused within a process, so such a world
  // is unreachable, and holding a flecs world for it would be a leak with a name.
  RuntimeWorld* world(std::string_view session, const protocol::SessionManager& sessions,
                      bool create);
  // A world for the session made at a clock — a loaded save's tick and game time — replacing any
  // world the session had (docs/subsystems/world.md, "Save and load").
  RuntimeWorld* world_at(std::string_view session, const protocol::SessionManager& sessions,
                         u64 tick, i64 game_time_us);
  // The session's world if it has one, looked up and nothing else: no closed session's world is
  // dropped, so a caller inside a session's own call may ask.
  RuntimeWorld* held(std::string_view session) noexcept;
  u32 count() const noexcept { return worlds_.size(); }
  RuntimeWorld* at(u32 index) noexcept { return worlds_[index].get(); }

 private:
  Vector<std::unique_ptr<RuntimeWorld>> worlds_;
};

// What `animation.*` (animation_methods.cpp) reaches of a runtime world: the library its clips are
// loaded into and the system that plays them, both null in a build without the animation
// capability, and what has been loaded, so a file is not loaded twice. The pointers are into the
// world and live as long as it does.
struct WorldAnimation {
  struct Source {
    std::string prefix;
    u64 hash = 0;  // of the file's bytes
  };
  animation::Library* library = nullptr;
  animation::AnimationSystem* system = nullptr;
  Vector<Source> sources;
};
WorldAnimation& world_animation(RuntimeWorld& world) noexcept;

// Where a runtime world's events go and when it is: the event log of its document's `world.db`,
// opened for writing on the first ask (null when the document keeps none, or without the store
// capability), and the last tick it ran with the game time after it.
struct WorldLog {
  store::EventLog* log = nullptr;
  u64 tick = 0;
  i64 game_time_us = 0;
};
WorldLog world_log(RuntimeWorld& world);

// Registers content.build, session.events, engine.budgets, session.run_headless,
// engine.run_tests, session.materialize, session.state_hash, session.save_game and
// session.load_game, and store.query. `Context::app` must point at the host's `HostState`.
void add_ops_methods(protocol::Dispatcher& dispatcher);

// store.query (store_query.cpp): one SELECT a client wrote over the session's document's store,
// under store::run_sql_query's rules (docs/subsystems/store.md, "SQL a client wrote"); 1006 in a
// build without the store capability. add_ops_methods registers it.
void add_store_query_method(protocol::Dispatcher& dispatcher);

// animation.library, animation.attach and animation.play (animation_methods.cpp; roadmap S36):
// 1006 in a build without the animation capability. add_ops_methods registers them.
void add_animation_methods(protocol::Dispatcher& dispatcher);

// Has the host told of clients' edits and, with the tunable `host.log_agent_edits` on (it is off
// by default), logs each one made while its session's world runs as an agent's entry of that
// world's event log (agent_events.cpp; roadmap D35). Nothing in a build without the world
// capability. add_ops_methods calls it.
void add_agent_events(protocol::Dispatcher& dispatcher);

}  // namespace engine::host
