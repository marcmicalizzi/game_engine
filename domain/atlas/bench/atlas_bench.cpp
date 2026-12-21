// What the conformal solves over the charts' connected pieces cost (G22; docs/subsystems/atlas.md,
// "Where the time goes"). A generated prop's repack spends its charting time between xatlas on the
// proxy, the transfer and these solves; here the solves stand alone, on patches made by hand, so a
// change to them is measured without a prop and without the other two.
//
//   atlas.conformal.even        32 pieces of 1,152 triangles each.
//   atlas.conformal.one_large   one piece of 18,432 triangles and 16 of 1,152: the same number of
//                               triangles, half of them in one solve, which is nearer a boulder's
//                               shape (E10's sandstone has 22 proxy charts).
//
// Items are triangles. An iteration starts from the same UVs: they are put back outside the timing.
// A smoke run's patches are 4 and 16 quads a side.
#include "../tests/conformal_fixture.h"

#include <foundation/bench/bench.h>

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
  ProxyUvMesh charts = pieces.start;
  while (state.keep_running()) {
    state.pause_timing();
    charts.uv = pieces.start.uv;
    state.resume_timing();
    const ConformalReport report = refine_conformal(pieces.mesh, charts);
    bench::keep(report.pieces);
  }
  state.set_items(pieces.mesh.triangle_count());
}

}  // namespace

ENGINE_BENCH(conformal_even, "atlas.conformal.even") { solve(state, make_pieces(0, 32)); }

ENGINE_BENCH(conformal_one_large, "atlas.conformal.one_large") {
  solve(state, make_pieces(1, 16));
}
