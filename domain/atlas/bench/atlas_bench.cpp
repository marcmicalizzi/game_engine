// What the conformal solves over the charts' connected pieces cost (G22; docs/subsystems/atlas.md,
// "Where the time goes"). A generated prop's repack spends its charting time between xatlas on the
// proxy, the transfer and these solves; here the solves stand alone, on patches made by hand, so a
// change to them is measured without a prop and without the other two.
//
//   atlas.conformal.even/<workers>        32 pieces of 1,152 triangles each.
//   atlas.conformal.one_large/<workers>   one piece of 18,432 triangles and 16 of 1,152: the same
//                                         number of triangles, half of them in one solve, which is
//                                         nearer a boulder's shape (E10's sandstone has 22 proxy
//                                         charts). What the jobs cannot split shows here.
//
// 0 workers is no pool: the solves one after the other on the calling thread. A pool's caller works
// too, so 1 is two threads. Items are triangles. An iteration starts from the same UVs: they are
// put back outside the timing. A smoke run's patches are 4 and 16 quads a side.
#include "../tests/conformal_fixture.h"

#include <core/jobs/job_system.h>
#include <foundation/bench/bench.h>

#include <memory>

using namespace engine;
using namespace engine::atlas;

namespace {

struct Pieces {
  PointMesh mesh;
  ProxyUvMesh start;
};

// `large` pieces of four times the side, then `count` ordinary ones.
Pieces make_pieces(u32 large, u32 count) {
  const u32 quads = bench::smoke_mode() ? 4u : 24u;
  Pieces out;
  for (u32 i = 0; i < large; ++i)
    fixture::add_patch(out.mesh, out.start, quads * 4u, 0.21f * static_cast<f32>(i));
  for (u32 i = 0; i < count; ++i)
    fixture::add_patch(out.mesh, out.start, quads, 0.37f * static_cast<f32>(i));
  return out;
}

void solve(bench::State& state, const Pieces& pieces) {
  std::unique_ptr<jobs::JobSystem> pool;
  if (state.arg() > 0) {
    jobs::JobSystemConfig config;
    config.performance_workers = static_cast<u32>(state.arg());
    config.efficiency_workers = 1;
    pool = std::make_unique<jobs::JobSystem>(config);
  }
  ProxyUvMesh charts = pieces.start;
  while (state.keep_running()) {
    state.pause_timing();
    charts.uv = pieces.start.uv;
    state.resume_timing();
    const ConformalReport report = refine_conformal(pieces.mesh, pool.get(), charts);
    bench::keep(report.pieces);
  }
  state.set_items(pieces.mesh.triangle_count());
}

}  // namespace

ENGINE_BENCH_ARGS(conformal_even, "atlas.conformal.even", 0, 1, 8) {
  solve(state, make_pieces(0, 32));
}

ENGINE_BENCH_ARGS(conformal_one_large, "atlas.conformal.one_large", 0, 1, 8) {
  solve(state, make_pieces(1, 16));
}
