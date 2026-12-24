// Size table for domain/economy (ADR-0019, docs/plan/11-performance-principles.md §11.2).
//
// The step walks the variables away from rest, and a push finds its target by id. `Variable` is an
// id, eleven 8-byte fields and two 4-byte ones: 112 bytes, no padding. The two event payloads are
// pinned because the bus hashes their bytes: they must have no padding either.

#include <core/base/size_table.h>
#include <domain/economy/economy.h>

namespace engine::economy {

struct SizeProbe {
  using Variable = Economy::Variable;
  using Account = Economy::Account;
  using Price = Economy::Price;
  using Name = Economy::Name;
};

}  // namespace engine::economy

using namespace engine;
using namespace engine::economy;

ENGINE_EXPECT_SIZE(112, 8, SizeProbe::Variable);
ENGINE_EXPECT_SIZE(32, 8, SizeProbe::Account);
ENGINE_EXPECT_SIZE(40, 8, SizeProbe::Price);
ENGINE_EXPECT_SIZE(24, 8, SizeProbe::Name);
ENGINE_EXPECT_SIZE(56, 8, GoodTotals);
ENGINE_EXPECT_SIZE(24, 8, Push);
ENGINE_EXPECT_SIZE(48, 8, Changed);
