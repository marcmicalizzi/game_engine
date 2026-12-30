// Size table for domain/placement_check (ADR-0019). A box is what a caller makes one of a placement
// (a forest's staging holds some 470,000), and a finding is compared as bytes, so its spare bytes
// are members.
#include "../src/neighbours.h"

#include <core/base/size_table.h>
#include <domain/placement_check/placement_check.h>

using namespace engine;

// Id (16), box (24), position (24, at offset 40), rotation (16), scale (12), flags (4): no padding.
ENGINE_EXPECT_SIZE(96, 8, placement_check::PlacedBox);
// Two ids (32), position (24), distance (8), rule, detail and one flag (3), five bytes named and
// zero.
ENGINE_EXPECT_SIZE(72, 8, placement_check::Finding);
// Six f64 (48), whose they are (4), four bytes of padding: what the search moves about.
ENGINE_EXPECT_SIZE(56, 8, placement_check::UprightBounds);
