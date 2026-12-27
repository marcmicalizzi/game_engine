// Size table for systems/water_live (ADR-0019): the structs the card mirrors
// (shaders/water_step.slang's WaterStepParams, WaterPartial, WaterLedger and CarriedParams).
#include <core/base/size_table.h>
#include <systems/water_live/device_fall.h>
#include <systems/water_live/device_tiles.h>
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
// W193: what the carried quantities do, behind the ledger for a grid that carries any: a head of
// sixteen bytes and sixteen a quantity, four of them.
ENGINE_EXPECT_SIZE(16, 4, water_live::CarriedQuantity);
ENGINE_EXPECT_SIZE(80, 4, water_live::CarriedParams);
// W255: a fall's ring on the card, shaders/water_fall.slang's FallRecord at the buffer's head (a
// multiple of eight, so the entries behind it, a float2 each, stand aligned) and WaterFallParams.
ENGINE_EXPECT_SIZE(80, 4, water_live::FallRecord);
ENGINE_EXPECT_SIZE(104, 8, water_live::FallParams);
// W377: the toe's pass, shaders/water_fall_toe.slang's WaterFallToeParams: five addresses, three
// counts and a pad, eight floats.
ENGINE_EXPECT_SIZE(88, 8, water_live::FallToeParams);
// W253: the tiles on the card, shaders/water_tiles.slang's TileEntry (one a tile of the area),
// TileChange (one a tile that wakes or retires at a tick), TileReading (one a tile a check reads)
// and WaterTilesParams: four addresses, three counts and a pad, four floats.
ENGINE_EXPECT_SIZE(32, 8, water_live::TileEntry);
ENGINE_EXPECT_SIZE(32, 8, water_live::TileChange);
ENGINE_EXPECT_SIZE(32, 4, water_live::TileReading);
ENGINE_EXPECT_SIZE(64, 8, water_live::TilesParams);
