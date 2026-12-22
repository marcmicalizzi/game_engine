// A client's edits to a document whose world is running, logged as that world's input (roadmap D35;
// docs/plan/03-data-model.md §3.10; docs/subsystems/store.md, "Edits made to a live session").
//
// The journal already keeps every edit; what it does not keep is when the world had it. An edit
// made between tick 40 and tick 41 changes what the world does from 41 on, and the world did not
// compute it, so it belongs in the event log beside a player's input: one entry of the recorded
// door (`sim::Door`, "Between") with an agent's origin, the tick it reached the world at and the
// commands it applied. The door's own store form is used for it (`world::append_door_events`), so
// what reads a door back from a log reads these.
//
// Off by default: a row in the log moves the persistent-state hash, and a session nobody replays
// should not grow a log. An edit made before the session has a world is not logged: it is part of
// the document the world starts from.

#include "host_state.h"
#include "ops_methods.h"

#include <domain/protocol/rpc.h>
#include <domain/protocol/session.h>

#if defined(ENGINE_HOST_WORLD)
#include <core/json/json.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <core/schema/materialize.h>
#include <domain/doc/document.h>
#include <domain/sim/door.h>
#include <foundation/store/event_log.h>
#include <foundation/tunables/tunables.h>
#include <systems/world/door_events.h>

#include <span>
#include <string>
#include <string_view>
#endif

namespace engine::host {

#if defined(ENGINE_HOST_WORLD)

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_edits, "host.agent_events");

tunables::Bool log_agent_edits{
    "host.log_agent_edits", false,
    "Log each edit a client commits, undoes or redoes while its session's world is running as an "
    "agent's entry of the world's event log (the document's world.db). Moves "
    "session.state_hash, which covers the log."};

// `protocol::CommitObserver`: after the patch at `index` was saved.
void log_edit(void* context, const protocol::Session& session, std::string_view action,
              u32 index) {
  if (!log_agent_edits.get()) return;
  RuntimeWorld* world = static_cast<OpsHost*>(context)->held(session.id());
  if (world == nullptr) return;
  const WorldLog to = world_log(*world);
  if (to.log == nullptr) return;

  const doc::Patch& patch = session.document().journal()[index];
  doc::AgentEdit edit;
  edit.action = std::string(action);
  edit.patch = index;
  edit.layer = patch.layer;
  edit.actor = patch.attribution.actor;
  edit.role = patch.attribution.role;
  edit.task = patch.attribution.task;
  edit.rationale = patch.attribution.rationale;
  if (action == "undo") {
    // As Document::undo applies them, so a reader applies every row's commands front to back.
    for (u32 i = patch.inverse.size(); i > 0; --i)
      edit.commands.push_back(patch.inverse[i - 1]);
  } else {
    edit.commands = patch.forward;
  }
  const std::string payload = write_json(schema::to_json(edit), JsonWriteOptions{.pretty = false});

  sim::DoorEntry entry;
  entry.tick = to.tick + 1;  // the next to run: the first that sees the edit
  entry.game_time_us = to.game_time_us;
  entry.kind = schema::stable_type_id(schema::type_of<doc::AgentEdit>().qualified_name);
  entry.origin = sim::DoorOrigin::Agent;
  entry.delivery = sim::DoorDelivery::Between;
  // A door of this one entry, for its form in the store: the session's world keeps no door yet.
  sim::Door door;
  u32 cursor = 0;
  store::Status status = store::Status::Ok;
  const bool held = door.add_recorded(
      entry, std::span<const u8>(reinterpret_cast<const u8*>(payload.data()), payload.size()));
  if (held) status = world::append_door_events(*to.log, door, cursor);
  if (!held || status != store::Status::Ok) {
    // The edit stands: it is committed and saved. What is lost is its place in the world's log.
    ENGINE_LOG_WARN(log_edits, "a client's edit was not logged as the world's input",
                    log::field("session", session.id()), log::field("patch", index),
                    log::field("status", held ? store::status_name(status) : "too large"));
  }
}

}  // namespace

void add_agent_events(protocol::Dispatcher& d) {
  auto* state = static_cast<HostState*>(d.context().app);
  if (state == nullptr || d.context().sessions == nullptr) return;
  d.context().sessions->set_commit_observer(protocol::CommitObserver{&state->ops, &log_edit});
}

#else

void add_agent_events(protocol::Dispatcher&) {}

#endif

}  // namespace engine::host
