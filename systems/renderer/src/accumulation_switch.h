#pragma once

// What a renderer keeps while a host switches its accumulation in play (roadmap R496;
// accumulation_switch.cpp; docs/subsystems/renderer.md, "The accumulation switched in play").
// Private to the module, and nothing of it exists until a host first asks for a change.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_runner.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <memory>
#include <string>

namespace engine::renderer {

struct SceneRenderer::AccumulationSwitch {
  enum class Stage : u8 {
    none,    // nothing made for the side not drawn
    making,  // the runner has its entries
    made,    // the table holds them, and waits for a frame's start that wants them
  };
  enum class EntryKind : u8 {
    slot,        // a slot `describe_scene_pipelines` describes: the motion pass, the sun pass
    resolve,     // the resolve into the linear image
    encode,      // the encode out of it
    accumulate,  // the accumulation's own
  };
  struct Entry {
    EntryKind kind = EntryKind::slot;
    gfx::PipelineKey key = 0;
    const gfx::Shader* shader = nullptr;  // for the queue's reports, and `accumulate`'s module
    SwapEntry slot;                       // `slot`
    gfx::GraphicsPipelineDesc desc;       // `resolve` and `encode`
  };

  bool asked = false;   // the host's last word; what is drawn is `resolved_.accumulation`
  bool failed = false;  // the last switch asked for could not be made, and not for memory
  Stage stage = Stage::none;
  u32 facts = 0;                // `made_facts_` when the table was asked for
  gfx::PipelineRegionId region = 0;  // the table's in the runner; 0 where nothing had to be made
  u64 regions = 0;              // dealt so far: a region and its keys are never used twice
  u64 switches = 0;
  Vector<Entry> entries;  // the runner's thread reads them until `drain`
  // The other side's settings as the table was described from them: the switch turns to these, so a
  // tunable moved while the pipelines were being made cannot set one without its pipeline.
  ResolvedSettings target;
  // Always for the side not drawn: the slots that differ, and the frame passes' pair where no
  // linear image stood when it was asked for.
  Pipelines table;
  gfx::ComputePipeline accumulate;
  std::string error;  // the runner's thread's, read once the region has failed
  std::unique_ptr<gfx::PipelineRunner> runner;
};

}  // namespace engine::renderer
