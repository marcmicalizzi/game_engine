// Size table for domain/sim (ADR-0019, docs/plan/11-performance-principles.md §11.2).
//
// The hot type here is `TimingWheel::Slot`: the simulation is expected to hold 10^5-10^6 live
// timers ([05 §5.6](../../../docs/plan/05-simulation.md#56-what-npc-scale-is-realistic)), so a
// byte on it is a megabyte at scale. 56 bytes is due time, interval, insertion sequence, the
// 16-byte payload, the two intrusive list links, the generation, the system id, the level and
// the flags — nothing spare. Growing it means saying in the commit what the extra bytes buy.
//
// `TierChange` is the other one: tier assignment emits one per entity that crossed a band, and
// a crowd crossing together makes that a real array.

#include <core/base/size_table.h>
#include <domain/sim/door.h>
#include <domain/sim/hash_log.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>
#include <domain/sim/tiers.h>
#include <domain/sim/timing_wheel.h>

using namespace engine;
using namespace engine::sim;

// The timing wheel.
ENGINE_EXPECT_SIZE(56, 8, TimingWheel::Slot);
ENGINE_EXPECT_SIZE(8, 4, TimerHandle);
ENGINE_EXPECT_SIZE(16, 8, TimerPayload);
ENGINE_EXPECT_SIZE(56, 8, TimerEvent);
ENGINE_EXPECT_SIZE(16, 8, EventSink);
ENGINE_EXPECT_SIZE(40, 8, SummarizeInterval);
ENGINE_EXPECT_SIZE(32, 8, Summarizer);
ENGINE_EXPECT_SIZE(24, 8, TimingWheelConfig);
ENGINE_EXPECT_SIZE(56, 8, FastForwardResult);

// Tier assignment.
ENGINE_EXPECT_SIZE(8, 4, TierChange);
ENGINE_EXPECT_SIZE(20, 4, TierStats);
ENGINE_EXPECT_SIZE(52, 4, TierParams);
ENGINE_EXPECT_SIZE(48, 8, TierInput);

// The scheduler's registration tables.
ENGINE_EXPECT_SIZE(1, 1, TickPhase);
ENGINE_EXPECT_SIZE(32, 8, ComponentMask);
// 16 and not 8: the name a claim could not get a bit for, carried to where its system is refused
// (roadmap T412). A process holds two per system.
ENGINE_EXPECT_SIZE(16, 8, ResourceMask);
ENGINE_EXPECT_SIZE(8, 4, Batch);
ENGINE_EXPECT_SIZE(40, 8, SystemContext);
// 152 and not 120: the two `ResourceMask`s that let a system declare data outside the ECS, each
// with the name it was refused. A descriptor is one row per system. The tick walks the rows for
// their phase, hooks and tiers and never reads a mask, so the names cost it a stride of 152 where
// it was 136 (roadmap T412), over engine-host's three rows; what they buy is a claim that cannot
// go missing.
ENGINE_EXPECT_SIZE(152, 8, SystemDesc);
ENGINE_EXPECT_SIZE(4, 2, ScheduleEntry);
ENGINE_EXPECT_SIZE(8, 8, EntityHandle);
// 48 and not 40: the record's entity is the `Id128` that survived the store (ADR-0028 seam 3), not
// a `u64` whose meaning the reader had to guess. A tile's records are loaded in bulk, so this is
// eight bytes per projection row on the reconciliation path; the price of a name that is the same
// name in the save, the protocol and the log is worth paying once there. 56 and not 48: `source`,
// the pointer to the mapping row and property values a document record carries (materialize.h).
// One is built on the stack per record the driver hands the hooks and none is stored. 72 and not
// 56: `position` is a `WorldPos`, three f64 (ADR-0053, 2026-10-06) — twelve bytes for a position
// that is where the record is 10,000 km out, and four of padding after `tier`, which no order of
// the members avoids (65 bytes of fields at 8-byte alignment).
ENGINE_EXPECT_SIZE(72, 8, EntityRecord);
ENGINE_EXPECT_SIZE(56, 8, MaterializationHooks);
ENGINE_EXPECT_SIZE(16, 8, TileState);
ENGINE_EXPECT_SIZE(24, 8, TileStore);
// The executor seam (ADR-0038): a context and three function pointers, one per world.
ENGINE_EXPECT_SIZE(32, 8, TickExecutor);

// The materialization driver (materialize.h). `RecordSource` is built per record handed to the
// hooks; `WriteBackChange` is one per changed writable field per flush.
ENGINE_EXPECT_SIZE(48, 8, RecordSource);
ENGINE_EXPECT_SIZE(12, 4, MaterializeScope);
ENGINE_EXPECT_SIZE(40, 8, MaterializeTarget);
ENGINE_EXPECT_SIZE(56, 8, WriteBackChange);

// The state hash a tick's log (hash_log.h; roadmap T53): one row per (tick, phase) hashed, so
// 10^4 ticks at eight phases is 80,000 of them, and its file form is the same three fields.
ENGINE_EXPECT_SIZE(16, 8, HashLogRow);

// The door (door.h; roadmap S18): one entry per input a run took, laid over bytes in its file and
// in the store's payload, so a session of player input is tens of thousands of them.
ENGINE_EXPECT_SIZE(32, 8, DoorEntry);
