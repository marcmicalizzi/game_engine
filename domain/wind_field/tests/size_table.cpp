// Size table for domain/wind_field (ADR-0019). `Encoded` is the four bytes a cell and a sector
// keep (docs/experiments/wind-field-proposal.md, "What the field is"): the field's memory is
// counted in it, so it is pinned.
#include <core/base/size_table.h>
#include <domain/wind_field/wind_field.h>

using namespace engine;

ENGINE_EXPECT_SIZE(4, 1, wind_field::Encoded);
ENGINE_EXPECT_SIZE(48, 8, wind_field::Box);
