// Size table for systems/water_live (ADR-0019): the structs the card mirrors
// (shaders/water_step.slang's WaterStepParams, WaterPartial and WaterLedger).
#include <core/base/size_table.h>
#include <systems/water_live/water_live.h>

using namespace engine;

// W251: the pad word became each edge's kind and the baked edges' ghost buffer's address was
// added, 120 to 128 bytes, the push constants' guaranteed limit.
ENGINE_EXPECT_SIZE(128, 8, water_live::StepParams);
// W228: a record keeps each open edge's sum apart; its three pad floats became three of the four,
// so it stays 32 bytes a workgroup.
ENGINE_EXPECT_SIZE(32, 4, water_live::WaterPartial);
// W228: one TwoSum pair an edge in place of one for all four, 48 to 72 bytes: three pairs more.
ENGINE_EXPECT_SIZE(72, 4, water_live::WaterLedger);
