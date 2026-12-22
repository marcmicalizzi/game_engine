// The shell region's build time (docs/subsystems/tissue.md, "A shell region from a patch of
// surface"): a flat square patch of 2 q^2 triangles, checked, extruded, split, tied and sealed (its
// blocks hashed). Content-build work, not the tick's. Each size prints one line, once: its nodes
// and cells against ADR-0029's budget, which a patch of a few thousand triangles is far past — the
// budget is a patch of 128 vertices, or 400 as a hero.
#include <domain/physics/deformable.h>
#include <domain/tissue/shell_region.h>
#include <foundation/bench/bench.h>

#include <cstdio>

using namespace engine;
using namespace engine::tissue;

ENGINE_BENCH_ARGS(shell_region_build, "tissue.shell_region.build", 10, 32, 45) {
  const u32 quads = static_cast<u32>(state.arg());
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<u32> triangles;
  for (u32 j = 0; j <= quads; ++j)
    for (u32 i = 0; i <= quads; ++i) {
      positions.push_back(Vec3{0.01f * static_cast<f32>(i), 0.01f * static_cast<f32>(j), 0.0f});
      normals.push_back(Vec3{0.0f, 0.0f, 1.0f});
    }
  for (u32 j = 0; j < quads; ++j)
    for (u32 i = 0; i < quads; ++i) {
      const u32 a = j * (quads + 1) + i;
      const u32 c = a + quads + 1;
      for (const u32 v : {a, a + 1, c + 1, a, c + 1, c})
        triangles.push_back(v);
    }
  const ShellPatch patch{std::span<const Vec3>(positions.data(), positions.size()),
                         std::span<const u32>(triangles.data(), triangles.size()),
                         std::span<const Vec3>(normals.data(), normals.size())};
  ShellRegionOptions options;
  options.thickness_m = 0.01;
  options.material = Material{"soft", 100.0e3, 350.0, 950.0};
  options.anchor_kind = TargetKind::World;
  TissueFile file;
  while (state.keep_running()) {
    const bool built = build_shell_region(patch, options, file);
    bench::keep(built);
    bench::keep(file.blocks.data());
  }
  state.set_items(triangles.size() / 3);
  static u32 printed = 0;  // the last size printed: the harness runs a body several times
  if (printed != quads) {
    printed = quads;
    const u32 nodes = 2 * positions.size();
    const char* verdicts[] = {"ok", "wide", "refused"};
    std::printf("# %u triangles: %u nodes, %u cells; budget %u (hero %u): %s, as a hero %s\n",
                triangles.size() / 3, nodes, triangles.size(), physics::k_cage_elements_default,
                physics::k_cage_elements_max,
                verdicts[static_cast<u32>(physics::cage_size_verdict(nodes, false))],
                verdicts[static_cast<u32>(physics::cage_size_verdict(nodes, true))]);
  }
}
