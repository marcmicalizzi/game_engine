#pragma once

// **A shader reload never frees a module a pipeline runner is compiling from** (R402b, R527;
// renderer.md, "A shader reload waits for the runners"). `gfx::ShaderLibrary::poll_changes`
// replaces a changed shader where it stands: the old module is destroyed and the entry's module,
// words and hash are written over. The renderer's two runners, the fact sets' queue (R402) and the
// settings swap's (R405), read those same entries on threads of their own, so a poll that lands
// while either has work leaves the library alone. A changed source is still changed at the next
// poll, and the caller is never blocked: the poll asks each runner for a count and returns.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline_runner.h>
#include <domain/gfx/shader_library.h>

#include <string>

namespace engine::renderer {

// Whether a job of either runner may read a module of the library, now or before anything more is
// asked of the runner. `pending()` counts a job in flight until its maker has returned, also
// when its region was released meanwhile. Only the thread that asks the runners can turn a
// false into a true, so on that thread a false holds until it next asks. Null: no such runner yet.
inline bool modules_in_use(const gfx::PipelineRunner* queue, const gfx::PipelineRunner* swap) {
  return (queue != nullptr && queue->pending() != 0) || (swap != nullptr && swap->pending() != 0);
}

// `poll_changes` once neither runner may read a module; until then 0, with `changed` and `error`
// left as a poll that found nothing leaves them. Called on the thread that asks the runners.
inline u32 poll_shader_changes(gfx::ShaderLibrary& library, const gfx::PipelineRunner* queue,
                               const gfx::PipelineRunner* swap, Vector<std::string>& changed,
                               std::string* error) {
  if (modules_in_use(queue, swap)) {
    changed.clear();
    if (error != nullptr) error->clear();
    return 0;
  }
  return library.poll_changes(changed, error);
}

}  // namespace engine::renderer
