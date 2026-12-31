// Size table for systems/volumetrics (ADR-0019): the GPU-mirrored blocks shaders/medium.slang reads
// through device addresses, so a field added on one side and not the other fails the build rather
// than the picture.
#include <core/base/size_table.h>
#include <systems/volumetrics/sun_volume.h>
#include <systems/volumetrics/volumetrics.h>

using namespace engine;

ENGINE_EXPECT_SIZE(512, 8, volumetrics::MediumParams);
// One fire of the frame (R85): seven vectors and its ids, as `MediumFire` in the shader.
ENGINE_EXPECT_SIZE(128, 4, volumetrics::MediumFire);
// The water fog's block (R466): five vectors, its counts and the ground map's address.
ENGINE_EXPECT_SIZE(128, 8, volumetrics::MediumFog);
// The sun's visibility in the air under traced shadows (R465), as shaders/sun_volume.slang has it: a
// level's place, a view's rows, and the block of four rows, four addresses, six levels and eight
// views (64 + 32 + 6 x 48 + 8 x 144).
ENGINE_EXPECT_SIZE(48, 4, volumetrics::SunVolumeLevel);
ENGINE_EXPECT_SIZE(144, 8, volumetrics::SunVolumeView);
ENGINE_EXPECT_SIZE(1536, 8, volumetrics::SunVolumeParams);
