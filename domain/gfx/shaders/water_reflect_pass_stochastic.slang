// water_reflect_pass.slang with stochastic mesh materials (R380, R131): a hit on such a material
// samples it as the resolve's stochastic module samples a hit, so the pass draws with this one
// exactly where the resolve draws with that.
#define MATERIAL_STOCHASTIC 1
#include "water_reflect_pass.slang"
