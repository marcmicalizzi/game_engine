#pragma once

// A record kept beside the hold log (docs/subsystems/gpu_lock.md, "A record beside the hold log";
// roadmap T417).
//
// `ENGINE_GPU_LOCK_LOG` (device_hold.h, `k_env_log`) names the file a run's holds are written to,
// and every process of the run inherits it. What a hold was spent on is known to whoever holds the
// card and not to this module: such an owner writes a file of its own beside that log, so whoever
// keeps a run's holds keeps it too and no second setting exists. This is the little that takes:
// the name, the line's first fields as the hold log writes them (so the two join on `pid` and
// `exe`), and the one write a line that keeps lines of several processes whole.
//
// Nothing here is for a frame: a caller reads the path once, where it opens its device, and
// appends a line for something that took a second.

#include <core/base/types.h>
#include <core/json/json_value.h>

#include <string>
#include <string_view>

namespace engine::gpu_lock {

// The file ENGINE_GPU_LOCK_LOG names in this process's environment now; empty when it is unset.
std::string hold_log_path();

// The record called `what` beside the hold log at `hold_log`: `-<what>` before the file name's
// extension, so `<dir>/night-holds.jsonl` and "pipelines" give `<dir>/night-holds-pipelines.jsonl`.
// Empty for an empty `hold_log`: no log, no record.
std::string log_beside(std::string_view hold_log, std::string_view what);

// An object that begins as the hold log's lines do: `event`, `pid`, and `exe`, this executable's
// file name.
JsonValue log_event(std::string_view event);

// Appends `event` to `path` as one compact line in one write, the hold log's own way, waiting out
// another writer's instant (two seconds at the most). Best effort: a record that cannot be written
// never stops its process. False when the file could not be opened in that time, and for an empty
// path, so that a caller with many lines can stop asking for a file that will not open.
bool append_log_event(const std::string& path, const JsonValue& event);

}  // namespace engine::gpu_lock
