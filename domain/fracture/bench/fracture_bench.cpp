// What a break costs a content build, on one thread (docs/subsystems/fracture.md, "Performance
// notes"). An item is a chunk.
//
//   fracture.blocks.<n>   a one-metre cube in n top blocks a side, none halved: n^3 random sites,
//                         where the arithmetic filter settles nearly every side.
//   fracture.units.<n>    a wall n bricks long and n courses high: a lattice, where corners lie on
//                         planes by the hundred and the integers do the work.
#include <core/math/math.h>
#include <domain/fracture/fracture.h>
#include <foundation/bench/bench.h>

using namespace engine;
using namespace engine::fracture;

namespace {

constexpr u32 k_box_indices[36] = {1, 3, 7, 1, 7, 5, 0, 4, 6, 0, 6, 2, 2, 6, 7, 2, 7, 3,
                                   0, 1, 5, 0, 5, 4, 4, 5, 7, 4, 7, 6, 0, 2, 3, 0, 3, 1};

void run(bench::State& state, const Vec3& size, const FractureLaw& law) {
  Vec3 corners[8];
  for (u32 i = 0; i < 8; ++i)
    corners[i] = Vec3{(i & 1u) != 0 ? size.x : 0.0f, (i & 2u) != 0 ? size.y : 0.0f,
                      (i & 4u) != 0 ? size.z : 0.0f};
  SolidSource source;
  source.positions = corners;
  source.indices = k_box_indices;
  FractureOptions options;
  options.max_chunks = k_max_chunks;
  Fracture out;
  u64 chunks = 0;
  while (state.keep_running()) {
    const Refusal refusal = fracture_solid(source, law, options, out);
    bench::keep(refusal);
    chunks = out.chunks.size();
  }
  state.set_items(chunks);
}

}  // namespace

ENGINE_BENCH_ARGS(fracture_blocks, "fracture.blocks", 4, 8, 12) {
  FractureLaw law = law_of(FractureMaterial::stone);
  law.top_size_m = 1.0f / static_cast<f32>(state.arg());
  run(state, Vec3{1.0f, 1.0f, 1.0f}, law);
}

ENGINE_BENCH_ARGS(fracture_units, "fracture.units", 8, 24) {
  const FractureLaw law = law_of(FractureMaterial::brickwork);
  const f32 n = static_cast<f32>(state.arg());
  run(state, Vec3{law.unit_m.x * n, law.unit_m.y * n, law.unit_m.z}, law);
}
