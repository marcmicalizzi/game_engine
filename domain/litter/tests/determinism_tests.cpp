#include <domain/litter/litter.h>

#include <doctest/doctest.h>

#include <cstdio>
using namespace engine;
TEST_CASE("litter: complete containers agree across toolchains") {
  // G103 initial pins, litter v1. A replacement records its reason and commit here.
  // Twig and tangle (4, 5) were 5040b12877ff4316 / 9c20f5d4d6a409e3 until G104's deadwood v2
  // (3b4abda4: centred cut UVs, coherent bark contours, k_deadwood_version 2 in the wood kinds'
  // source identity) changed the wood geometry litter reuses; the four deadwood-free kinds did not
  // move. The new values are the same on MSVC debug and release and on Linux Clang debug and GCC
  // release (not a build-configuration difference); with domain/deadwood put back at 31607f4f the
  // old two return.
  // G124: twig/tangle inherit the oak taper and its source key; other kinds are unchanged.
  // G133: dcad92b7.. / e81e9c28.. were an earlier G129 prototype's. With the final taper the 0.35 m
  // oak the twig cuts its log from grows the taper's axial terminal twig and a 0.245 m trunk part
  // (0.225 m at 86d76acd): the twig 2,625 -> 1,351 triangles, the tangle 8,536 -> 8,520.
  // G201: the source tree's skirt (k_flora_version 12 in the wood's source key, and the deadwood it
  // cuts) moves twig and tangle again (they were 8defceb2249dd50b / d1cc9c417dcf3e40); the four
  // deadwood-free kinds do not move. G201 stage 2: `k_deadwood_version` 3 in the wood's source key
  // moves twig and tangle by their identity alone (1,435 and 8,608 triangles, as before; they were
  // 0f49b2825414634a / 7edaf634dfc81f95). R164: `k_flora_version` 13 in the wood's source key
  // moves twig and tangle by their identity alone (1,435 and 8,608 triangles; they were
  // c286220ee8cef6da / 4a67ee0cc6defcf3, which the version 12 gives back). R164-3: the foliage
  // optics folded into every flora key, the wood's source key carries the tree's, move twig and
  // tangle by their identity alone again (they were eaa6f7b1ad2bd074 / 59ffb2f0b99ab8d4). R202's
  // second step: the bakes' convention left the tree's shape key the wood's source key carries;
  // they were 242d5998c023c9fb / d68656611d60b7a4. G353 (2026-12-28, MSVC first):
  // `k_cluster_cache_version` 17 moves all six by the build key alone; they were 341e406800665f85,
  // abfbd865a0676d1d, defb0dd9440f730a, f94b5a4d69cd7d2c, 630127739d3c1886 and 336d444fff14ed8f.
  constexpr u64 expected[] = {0x2b2963bcd70a603full, 0x2571ecea4dddeb54ull, 0x70fd4fb8a702ca4cull,
                              0x3c9267408ffde2f2ull, 0x8c2c3236b0af707eull, 0xdcfa62992b391056ull};
  for (u32 k = 0; k < 6; ++k) {
    litter::Recipe p;
    p.kind = static_cast<litter::Kind>(k);
    p.seed = 17;
    geometry::ClusterFileData out;
    litter::Report report;
    std::string error;
    CAPTURE(k);
    REQUIRE_MESSAGE(litter::build_container(p, {}, {}, 65536, out, report, error), error);
    const u64 actual = geometry::cluster_file_hash(out);
    std::printf("litter %u: hash=0x%016llx triangles=%u clusters=%u vertices=%u\n", k,
                static_cast<unsigned long long>(actual), report.triangles,
                out.mesh.mesh.clusters.size(), out.mesh.mesh.vertices.size());
    CHECK(actual == expected[k]);
    const auto* generator = assets::MeshGeneratorRegistry::global().find("litter");
    REQUIRE(generator != nullptr);
    const auto json = litter::canonical_json(p);
    geometry::ClusterFileData registered;
    REQUIRE(generator->build({reinterpret_cast<const u8*>(json.data()), json.size()}, {}, {}, 65536,
                             registered, error));
    CHECK(geometry::cluster_file_hash(registered) == actual);
  }
}
