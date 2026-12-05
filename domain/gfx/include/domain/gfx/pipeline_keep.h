#pragma once

// **A run's pipeline cache is written once a process** (roadmap T272; docs/subsystems/gfx.md,
// "The pipeline cache"; docs/ci/a-runs-pipeline-cache.md). In a run's directory
// (`ENGINE_PIPELINE_CACHE` an absolute path, pipeline_cache.h) a device's end does not write its
// file: it merges what the file and this process's other devices gained since it opened, and keeps
// the result in the process; the next device of the process opens from that without reading the
// file; and the file is written once, by `flush_pipeline_cache_keep`, which the keep's destructor
// calls as the process ends. A file another process published after the last merge is not
// overwritten: the process's cache goes to a part file beside it (`<file>.part-<hex>`), which the
// next device to read the file merges and the next process to write the file removes. That is a
// check before the write, not a lock: a publish that lands while this process's own write is under
// way (the fraction of a second a file of tens of megabytes takes) is still replaced, which costs a
// later compile and never a wrong pipeline. Outside a run's directory nothing changes: a device's
// end writes its file as before.
//
// Why: every test case opens a device of its own, and a device that wrote its executable's file
// whole at its end made a first suite rewrite the file once for every case that added a pipeline,
// 1.29 GB written for the renderer's and the water's parts to leave 128 MB on disk.

#include <core/base/types.h>

namespace engine::gfx {

struct PipelineCacheKeepStats {
  u64 kept = 0;           // device ends that kept their cache in the process instead of writing
  u64 written = 0;        // whole files written by a flush
  u64 parts_written = 0;  // part files written by a flush, beside a file that had changed
  u64 parts_folded = 0;   // part files removed after the file they were merged into was written
  u64 written_bytes = 0;  // bytes the flushes wrote, files and parts
  u64 lost = 0;           // writes that failed: a cache's update lost, never a failure
  // Time, for the log and a measurement (T292), never a case's check: what the flushes spent
  // writing, and what the device ends spent merging the file and the process's other kept bytes.
  u64 write_ns = 0;
  u64 end_merge_ns = 0;
};

// This process's counts since it began.
PipelineCacheKeepStats pipeline_cache_keep_stats() noexcept;

// Writes what the process kept and forgets it, so the next device reads the file again; returns
// the files written (whole files and parts). Called by the keep's destructor as the process ends,
// and by a case that wants the file now.
u32 flush_pipeline_cache_keep() noexcept;

}  // namespace engine::gfx
