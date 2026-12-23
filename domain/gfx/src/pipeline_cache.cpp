// The pipeline cache's file and header (pipeline_cache.h); the device's half is in device.cpp.
#include <domain/gfx/pipeline_cache.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace engine::gfx {

namespace {

u32 read_u32(std::span<const u8> bytes, u32 at) noexcept {
  u32 value = 0;
  std::memcpy(&value, bytes.data() + at, sizeof(value));
  return value;
}

}  // namespace

bool pipeline_cache_header_matches(std::span<const u8> bytes,
                                   const PipelineCacheIdentity& identity) noexcept {
  if (bytes.size() < k_pipeline_cache_header_bytes) return false;
  // VkPipelineCacheHeaderVersionOne: headerSize, headerVersion (1), vendorID, deviceID, then the
  // sixteen bytes of pipelineCacheUUID — little-endian u32s, as every Vulkan platform lays them
  // out.
  if (read_u32(bytes, 0) != k_pipeline_cache_header_bytes) return false;
  if (read_u32(bytes, 4) != 1u) return false;
  if (read_u32(bytes, 8) != identity.vendor_id) return false;
  if (read_u32(bytes, 12) != identity.device_id) return false;
  return std::memcmp(bytes.data() + 16, identity.uuid, sizeof(identity.uuid)) == 0;
}

std::string pipeline_cache_file(std::string_view dir, const PipelineCacheIdentity& identity) {
  char name[48];
  std::snprintf(name, sizeof(name), "%04x-%04x-%08x.bin", identity.vendor_id, identity.device_id,
                identity.driver_version);
  return io::join_path(dir, name);
}

std::string pipeline_list_cache_file(std::string_view dir, const PipelineCacheIdentity& identity,
                                     u64 list) {
  char name[80];
  std::snprintf(name, sizeof(name), "lists/%04x-%04x-%08x/%016llx.bin", identity.vendor_id,
                identity.device_id, identity.driver_version, static_cast<unsigned long long>(list));
  return io::join_path(dir, name);
}

std::string pipeline_cache_dir(std::string_view ddc_root) {
  return ddc_root.empty() ? std::string() : io::join_path(ddc_root, "pipeline-cache");
}

std::string effective_pipeline_cache_dir(std::string_view options_dir,
                                         std::string_view switch_value) {
  if (switch_value == "0") return {};
  if (io::is_absolute_path(switch_value)) return std::string(switch_value);
  return std::string(options_dir);
}

bool write_pipeline_cache_file(std::string_view path, std::string_view bytes) noexcept {
  // A publish (F53): the caches' one rule for a held file (io.md, "Writing a file").
  return io::make_directories(io::parent_path(path)) == io::Status::Ok &&
         io::publish_file(path, bytes) == io::Status::Ok;
}

namespace {

// The 27 lower-case hexadecimal digits a part's name ends with (device.cpp, `part_file_name`:
// "%016llx%011llx"), and nothing else.
bool is_part_digits(std::string_view digits) noexcept {
  if (digits.size() != k_pipeline_cache_part_digits) return false;
  for (const char c : digits) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

// `<anything>.bin.<digits>.<digits>.tmp`: the name `io::publish_file` gives a cache file's
// temporary copy (its pid and a counter); and `<anything>.bin.part-<27 hex>.<digits>.<digits>.tmp`,
// a part file's (T292), which a killed process leaves as readily.
bool is_cache_temp(std::string_view name) noexcept {
  constexpr std::string_view k_tail = ".tmp";
  if (!name.ends_with(k_tail)) return false;
  name.remove_suffix(k_tail.size());
  for (u32 part = 0; part < 2; ++part) {
    const usize dot = name.rfind('.');
    if (dot == std::string_view::npos || dot + 1 == name.size()) return false;
    for (const char c : name.substr(dot + 1)) {
      if (c < '0' || c > '9') return false;
    }
    name = name.substr(0, dot);
  }
  if (name.ends_with(".bin")) return true;
  const usize infix = name.rfind(k_pipeline_cache_part_infix);
  return infix != std::string_view::npos && name.substr(0, infix).ends_with(".bin") &&
         is_part_digits(name.substr(infix + k_pipeline_cache_part_infix.size()));
}

}  // namespace

bool is_pipeline_cache_part(std::string_view file_name, std::string_view name) noexcept {
  return !file_name.empty() && name.size() > file_name.size() && name.starts_with(file_name) &&
         name.substr(file_name.size()).starts_with(k_pipeline_cache_part_infix) &&
         is_part_digits(name.substr(file_name.size() + k_pipeline_cache_part_infix.size()));
}

Vector<std::string> pipeline_cache_parts(std::string_view path) {
  Vector<std::string> out;
  const std::string_view dir = io::parent_path(path);
  const std::string_view file = io::file_name(path);
  Vector<io::DirEntry> entries;
  if (dir.empty() || io::list_directory(dir, entries) != io::Status::Ok) return out;
  for (const io::DirEntry& e : entries) {
    if (!e.is_directory && is_pipeline_cache_part(file, e.name))
      out.push_back(io::join_path(dir, e.name));
  }
  std::sort(out.begin(), out.end());
  return out;
}

u32 sweep_pipeline_cache_temps(std::string_view dir, i64 now_unix_ms) noexcept {
  Vector<io::DirEntry> entries;
  if (dir.empty() || io::list_directory(dir, entries) != io::Status::Ok) return 0;
  u32 removed = 0;
  for (const io::DirEntry& entry : entries) {
    if (entry.is_directory || !is_cache_temp(entry.name)) continue;
    const std::string path = io::join_path(dir, entry.name);
    io::FileInfo info;
    if (io::stat_file(path, info) != io::Status::Ok) continue;
    if (now_unix_ms - info.modified_unix_ms <= k_pipeline_cache_temp_age_ms) continue;
    if (io::remove_file(path) == io::Status::Ok) ++removed;
  }
  return removed;
}

// ---- PipelineCacheWriter ------------------------------------------------------------------------

struct PipelineCacheWriter::State {
  WriteFn write = nullptr;
  void* context = nullptr;
  std::thread thread;
  std::atomic<bool> running{false};
  std::string path;
  std::string bytes;
  u64 size = 0;
  bool ok = false;      // the write's answer, read only after the thread is joined
  bool unread = false;  // a joined write whose answer has not been taken
  std::atomic<u64> started{0};
  std::atomic<u64> written{0};
  std::atomic<u64> failed{0};

  void join() noexcept {
    if (!thread.joinable()) return;
    thread.join();
    unread = true;
  }
  static void run(State* s) noexcept {
    s->ok = s->write(s->context, s->path, s->bytes);
    (s->ok ? s->written : s->failed).fetch_add(1, std::memory_order_relaxed);
    std::string().swap(s->bytes);  // the copy of the driver's cache goes with the write
    s->running.store(false, std::memory_order_release);
  }
};

namespace {
bool write_file_fn(void*, std::string_view path, std::string_view bytes) noexcept {
  return write_pipeline_cache_file(path, bytes);
}
}  // namespace

PipelineCacheWriter::PipelineCacheWriter() noexcept
    : PipelineCacheWriter(&write_file_fn, nullptr) {}

PipelineCacheWriter::PipelineCacheWriter(WriteFn write, void* context) noexcept
    : state_(std::make_unique<State>()) {
  state_->write = write;
  state_->context = context;
}

PipelineCacheWriter::~PipelineCacheWriter() { finish(); }

bool PipelineCacheWriter::start(std::string path, std::string bytes) noexcept {
  State& s = *state_;
  if (s.running.load(std::memory_order_acquire)) return false;
  s.join();  // the last write's thread, ended: its answer stays for `take_finished`
  s.path = std::move(path);
  s.size = bytes.size();
  s.bytes = std::move(bytes);
  s.running.store(true, std::memory_order_relaxed);
  s.started.fetch_add(1, std::memory_order_relaxed);
  s.thread = std::thread(&State::run, &s);
  return true;
}

bool PipelineCacheWriter::busy() const noexcept {
  return state_->running.load(std::memory_order_acquire);
}

void PipelineCacheWriter::finish() noexcept { state_->join(); }

bool PipelineCacheWriter::take_finished(Finished& out) noexcept {
  State& s = *state_;
  if (!s.running.load(std::memory_order_acquire)) s.join();
  if (!s.unread) return false;
  s.unread = false;
  out.bytes = s.size;
  out.ok = s.ok;
  return true;
}

u64 PipelineCacheWriter::started() const noexcept {
  return state_->started.load(std::memory_order_relaxed);
}
u64 PipelineCacheWriter::written() const noexcept {
  return state_->written.load(std::memory_order_relaxed);
}
u64 PipelineCacheWriter::failed() const noexcept {
  return state_->failed.load(std::memory_order_relaxed);
}

}  // namespace engine::gfx
