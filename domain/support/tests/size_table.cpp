// Size table for domain/support (ADR-0019). A graph is three flat arrays of these and a state
// two, so an element costs 24 bytes of graph and 16 of state, and a path 16 of graph (the edge
// and its place in the dependents' list) and 4 of state, before the query's scratch.
#include <core/base/size_table.h>
#include <domain/support/support.h>

using namespace engine;

ENGINE_EXPECT_SIZE(24, 4, support::Node);
ENGINE_EXPECT_SIZE(12, 4, support::Edge);
ENGINE_EXPECT_SIZE(16, 8, support::ElementState);
ENGINE_EXPECT_SIZE(8, 4, support::BrokenPath);
ENGINE_EXPECT_SIZE(12, 4, support::Strength);
