// A record beside the hold log (hold_log.h; docs/subsystems/gpu_lock.md, "A record beside the hold
// log"). The append is the hold log's own (lock_file.h, `append_line`).
#include "lock_file.h"

#include <core/json/json.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/hold_log.h>

#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>

namespace engine::gpu_lock {

std::string hold_log_path() { return detail::environment(k_env_log); }

std::string log_beside(std::string_view hold_log, std::string_view what) {
  if (hold_log.empty()) return {};
  const usize slash = hold_log.find_last_of("/\\");
  const usize name = slash == std::string_view::npos ? 0 : slash + 1;
  // The extension is the file name's: a dot in a directory's name is not one, nor is a leading dot.
  usize dot = hold_log.find_last_of('.');
  if (dot == std::string_view::npos || dot <= name) dot = hold_log.size();
  std::string out(hold_log.substr(0, dot));
  out += '-';
  out += what;
  out += hold_log.substr(dot);
  return out;
}

JsonValue log_event(std::string_view event) {
  const std::string path = detail::executable_path();
  const usize slash = path.find_last_of('/');
  JsonValue line = JsonValue::object();
  line.set("event", event);
  line.set("pid", detail::current_pid());
  line.set("exe", slash == std::string::npos ? path : path.substr(slash + 1));
  return line;
}

bool append_log_event(const std::string& path, const JsonValue& event) {
  if (path.empty()) return false;
  const std::string line = write_json(event, JsonWriteOptions{.pretty = false});
  // Two writers at one instant: Windows refuses the second's open, so it tries again, two seconds
  // at the most. A file whose directory is not there is not waited for.
  if (detail::append_line(path, line)) return true;
  const std::filesystem::path directory = std::filesystem::path(path).parent_path();
  std::error_code ec;
  if (!directory.empty() && !std::filesystem::is_directory(directory, ec)) return false;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (detail::append_line(path, line)) return true;
  }
  return false;
}

}  // namespace engine::gpu_lock
