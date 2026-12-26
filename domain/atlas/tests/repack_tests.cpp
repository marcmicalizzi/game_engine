// The atlas step over a whole mesh (repack.h, docs/subsystems/atlas.md): the shredded-atlas torus
// (domain/geometry's stress fixture) re-charted into a handful of charts with its texture carried
// across, the same bytes at any thread count, the materials it leaves alone, and the per-vertex
// streams that have to follow a vertex into every copy of it.

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/assets/gltf.h>
#include <domain/atlas/repack.h>
#include <domain/geometry/stress_mesh.h>
#include <foundation/image/png.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::atlas;

namespace {

// Large enough that a quad of the fixture is several texels in either atlas: at 256 a quad is
// about four texels and the error is the two bilinear footprints at island borders, not the rebake.
constexpr u32 k_texture = 512;

// The shredded torus as an imported mesh: one primitive, one material whose base colour is the
// probe texture, embedded as a PNG the way a GLB carries it.
assets::MeshData shredded_mesh(u32& islands, u32& seam_vertices) {
  geometry::ShreddedAtlasOptions options;
  options.segments = 64;
  options.rings = 32;
  options.island_side = 4;
  geometry::ShreddedAtlasMesh torus;
  geometry::build_shredded_atlas_torus(options, torus);
  islands = torus.island_count;
  seam_vertices = torus.seam_vertices;

  assets::MeshData mesh;
  mesh.positions = torus.positions;
  mesh.normals = torus.normals;
  mesh.uvs = torus.uvs;
  mesh.indices = torus.indices;
  mesh.primitives.push_back(assets::Primitive{0, torus.indices.size(), 0, -1});
  assets::Material material;
  material.name = "probe";
  material.base_color_image = 0;
  mesh.materials.push_back(material);
  Vector<u8> rgba;
  geometry::build_atlas_probe_texture(k_texture, torus.atlas_cells, rgba);
  assets::ImageRef image;
  image.name = "probe";
  image.mime_type = "image/png";
  REQUIRE(image::encode_png(k_texture, k_texture, 4, std::span<const u8>(rgba.data(), rgba.size()),
                            image.bytes));
  mesh.images.push_back(std::move(image));
  return mesh;
}

// Vertices that share a position with another vertex that disagrees about the UV: what the LOD
// builder's seam rule protects, counted the way `engine-content stats` counts it.
u32 count_seam_vertices(const assets::MeshData& mesh) {
  struct Key {
    Vec3 p;
    Vec2 uv;
  };
  Vector<Key> keys;
  Vector<u8> referenced(mesh.positions.size(), u8{0});
  for (const u32 i : mesh.indices)
    referenced[i] = 1u;
  for (u32 v = 0; v < mesh.positions.size(); ++v) {
    if (referenced[v] != 0) keys.push_back(Key{mesh.positions[v], mesh.uvs[v]});
  }
  std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
    if (a.p.x != b.p.x) return a.p.x < b.p.x;
    if (a.p.y != b.p.y) return a.p.y < b.p.y;
    if (a.p.z != b.p.z) return a.p.z < b.p.z;
    if (a.uv.x != b.uv.x) return a.uv.x < b.uv.x;
    return a.uv.y < b.uv.y;
  });
  u32 seams = 0;
  for (u32 i = 0; i < keys.size();) {
    u32 j = i;
    bool differs = false;
    while (j < keys.size() && keys[j].p.x == keys[i].p.x && keys[j].p.y == keys[i].p.y &&
           keys[j].p.z == keys[i].p.z) {
      differs = differs || keys[j].uv.x != keys[i].uv.x || keys[j].uv.y != keys[i].uv.y;
      ++j;
    }
    if (differs) seams += j - i;
    i = j;
  }
  return seams;
}

template <class T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

bool same_mesh(const assets::MeshData& a, const assets::MeshData& b) {
  if (!same_bytes(a.positions, b.positions) || !same_bytes(a.normals, b.normals) ||
      !same_bytes(a.uvs, b.uvs) || !same_bytes(a.indices, b.indices) ||
      !same_bytes(a.vertex_ids, b.vertex_ids) || a.images.size() != b.images.size() ||
      a.materials.size() != b.materials.size()) {
    return false;
  }
  for (u32 i = 0; i < a.images.size(); ++i) {
    if (!same_bytes(a.images[i].bytes, b.images[i].bytes) || a.images[i].uri != b.images[i].uri)
      return false;
  }
  for (u32 m = 0; m < a.materials.size(); ++m) {
    if (a.materials[m].base_color_image != b.materials[m].base_color_image ||
        a.materials[m].normal_image != b.materials[m].normal_image)
      return false;
  }
  return true;
}

}  // namespace

TEST_CASE(
    "atlas: a shredded atlas is re-charted into a few charts and its texture carried across") {
  u32 islands = 0;
  u32 seams_before = 0;
  assets::MeshData mesh = shredded_mesh(islands, seams_before);
  const assets::MeshData source = mesh;
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(mesh, "", RepackOptions{}, nullptr, report, &error), error);

  CHECK(report.materials_repacked == 1);
  REQUIRE(report.materials.size() == 1);
  REQUIRE(report.images.size() == 1);
  const RepackedMaterial& m = report.materials[0];
  const RebakedImage& im = report.images[0];
  MESSAGE("islands " << islands << " -> charts " << m.charts << "; seam vertices " << seams_before
                     << "; utilization " << m.utilization << " after " << m.pack_attempts
                     << " packings; rebake error mean " << im.error.mean << ", p99 " << im.error.p99
                     << ", max " << im.error.max << " over " << im.error.samples << " samples");
  CHECK(m.triangles == source.indices.size() / 3);
  CHECK(m.resolution == k_texture);
  CHECK(m.charts * 8 < islands);
  CHECK(m.unatlased_triangles == 0);
  // 4,096 triangles is over twice the default proxy, so the charts were cut on a proxy.
  CHECK(m.proxy_triangles > 0);
  CHECK(m.proxy_triangles <= RepackOptions{}.proxy_triangles + 64);
  CHECK(m.folded_triangles * 100 < m.triangles);  // a smooth torus: under 1% folds
  CHECK(report.materials_declined == 0);
  // A smooth surface leaves no chart under a texel (atlas.md rule 8).
  CHECK(m.crumb_charts == 0);
  CHECK(m.crumb_triangles == 0);

  // Every triangle is where it was, corner for corner; only its vertices' UVs changed.
  REQUIRE(mesh.indices.size() == source.indices.size());
  for (u32 i = 0; i < mesh.indices.size(); ++i) {
    const Vec3 a = mesh.positions[mesh.indices[i]];
    const Vec3 b = source.positions[source.indices[i]];
    REQUIRE((a.x == b.x && a.y == b.y && a.z == b.z));
    const Vec3 na = mesh.normals[mesh.indices[i]];
    const Vec3 nb = source.normals[source.indices[i]];
    REQUIRE((na.x == nb.x && na.y == nb.y && na.z == nb.z));
    const Vec2 uv = mesh.uvs[mesh.indices[i]];
    REQUIRE((uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f));
  }

  // No triangle is stretched across the atlas: the charts are packed side by side, so their
  // triangles' UV areas add up to less than the atlas (atlas.md rule 7: a face whose corners
  // xatlas put in two charts once covered several atlases' worth of area on a generated prop).
  f64 uv_area = 0.0;
  for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
    const Vec2 a = mesh.uvs[mesh.indices[t]];
    const Vec2 b = mesh.uvs[mesh.indices[t + 1]];
    const Vec2 c = mesh.uvs[mesh.indices[t + 2]];
    const f64 ax = static_cast<f64>(a.x);
    const f64 ay = static_cast<f64>(a.y);
    uv_area += std::fabs((static_cast<f64>(b.x) - ax) * (static_cast<f64>(c.y) - ay) -
                         (static_cast<f64>(c.x) - ax) * (static_cast<f64>(b.y) - ay)) *
               0.5;
  }
  MESSAGE("summed UV area " << uv_area << " of the atlas");
  CHECK(uv_area <= 1.0);

  // The weld the content build runs next merges what the new atlas made one point.
  assets::weld_vertices(mesh);
  const u32 seams_after = count_seam_vertices(mesh);
  MESSAGE("seam vertices after the weld: " << seams_after << " of " << mesh.positions.size());
  // A torus cannot be flattened without cutting it, and at 4,096 triangles a chart border is a
  // large share of any chart; the ratio is the fixture's, not a promise (E10 has the real ones).
  CHECK(seams_after * 2 < seams_before);

  // The texture: one rebaked PNG in place of the probe, at the probe's size, named by the slot.
  REQUIRE(mesh.images.size() == 1);
  CHECK(mesh.materials[0].base_color_image == 0);
  CHECK(mesh.images[0].uri.empty());
  CHECK(mesh.images[0].mime_type == "image/png");
  image::Image decoded;
  REQUIRE(image::decode_image(
      std::span<const u8>(mesh.images[0].bytes.data(), mesh.images[0].bytes.size()), decoded, 4));
  CHECK(decoded.width == k_texture);
  CHECK(decoded.height == k_texture);
  CHECK(im.png_bytes == mesh.images[0].bytes.size());
  // The probe is a flat hue per island with a gentle gradient: the same point reads the same
  // colour through either atlas, to within the resampling.
  CHECK(im.error.samples > 1000);
  CHECK(im.error.mean < 1.0);
  CHECK(im.error.p99 < 4.0);
}

TEST_CASE("atlas: the repack is the same bytes on any number of threads") {
  u32 islands = 0;
  u32 seams = 0;
  const assets::MeshData source = shredded_mesh(islands, seams);
  assets::MeshData serial = source;
  RepackReport report;
  REQUIRE(repack_atlas(serial, "", RepackOptions{}, nullptr, report));
  for (const u32 workers : {1u, 6u}) {
    jobs::JobSystemConfig config;
    config.performance_workers = workers;
    config.efficiency_workers = 1;
    config.pin_threads = false;
    jobs::JobSystem pool(config);
    assets::MeshData parallel = source;
    RepackReport parallel_report;
    REQUIRE(repack_atlas(parallel, "", RepackOptions{}, &pool, parallel_report));
    CHECK(same_mesh(serial, parallel));
    CHECK(parallel_report.charts == report.charts);
  }
}

// Roadmap G7: the repacked fixture, section by section, so that one C library's bytes can be laid
// beside another's. **These are glibc's words** (2.39; Clang 18 at -O0 and GCC 13 at -O2 agree on
// every one, 2026-12-23, which is the compiler half of the promise and not the C library's). Two
// things here are still the library's: the fixture itself, whose torus is made with `std::sin` and
// `std::cos` (the four `source` words say whether a build started from the same mesh), and xatlas's
// own `acosf`, `sinf`, `cosf` and `atan2f` (roadmap G328). So the words are held only where they
// were taken, glibc 2.39 at x86-64-v3, and printed everywhere else: another release may round these
// functions otherwise, and glibc picks its kernels by the CPU, so the same release on one without
// FMA may too. A build that prints the same words has shown the repack of this mesh agrees; one
// that does not has shown where. The fixture carries no vertex ids: that word is `hash_bytes` of
// nothing, and holds only that the repack adds none.
TEST_CASE("atlas: the repacked fixture's sections hash to glibc's values") {
  u32 islands = 0;
  u32 seams = 0;
  const assets::MeshData source = shredded_mesh(islands, seams);
  assets::MeshData mesh = source;
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(mesh, "", RepackOptions{}, nullptr, report, &error), error);
  REQUIRE(mesh.images.size() == 1);
  const auto h = [](const auto& v) { return hash_bytes(v.data(), v.size() * sizeof(v[0])); };
  struct Section {
    const char* name;
    u64 hash;
    u64 glibc;
  };
  const Section sections[] = {
      {"source positions", h(source.positions), 0xefe7728d01e82439ull},
      {"source normals", h(source.normals), 0x18454ae753b719cfull},
      {"source uvs", h(source.uvs), 0x82f30ee1f28f8c07ull},
      {"source indices", h(source.indices), 0x9540bc470ad6c339ull},
      {"positions", h(mesh.positions), 0xd60635b0797a8cbdull},
      {"normals", h(mesh.normals), 0xf094a0996283b221ull},
      {"uvs", h(mesh.uvs), 0x05069ce83c892f28ull},
      {"indices", h(mesh.indices), 0x0a6b6d1f8e907c73ull},
      {"vertex_ids", h(mesh.vertex_ids), 0x9ca066f1a4ab2eeaull},
      {"image png", h(mesh.images[0].bytes), 0x481d032f6c26cdc4ull},
  };
  for (const Section& s : sections) {
    char word[24];
    std::snprintf(word, sizeof(word), "0x%016llx", static_cast<unsigned long long>(s.hash));
    MESSAGE("repacked fixture: " << std::string(s.name) << " " << std::string(word));
#if defined(__GLIBC__) && __GLIBC__ == 2 && __GLIBC_MINOR__ == 39 && defined(__FMA__)
    CHECK_MESSAGE(s.hash == s.glibc, std::string(s.name));
#else
    WARN_MESSAGE(s.hash == s.glibc, std::string(s.name));
#endif
  }
}

// Jobs inside jobs (G22): each material's charting is a job, and the conformal solves inside it are
// jobs of the same pool, so a material waits for its pieces on a worker, and that wait may run
// another material's charting. Three materials, one after the other with no pool, against three at
// once on pools smaller and larger than there are materials.
TEST_CASE("atlas: several materials solved at once are the same bytes as one after the other") {
  u32 islands = 0;
  u32 seams = 0;
  const assets::MeshData torus = shredded_mesh(islands, seams);
  assets::MeshData source;
  source.images = torus.images;
  const f32 squash[3] = {1.0f, 0.8f, 1.25f};  // three shapes, so no two materials' solves agree
  for (u32 m = 0; m < 3; ++m) {
    const u32 base = source.positions.size();
    const u32 first = source.indices.size();
    for (u32 v = 0; v < torus.positions.size(); ++v) {
      const Vec3 p = torus.positions[v];
      source.positions.push_back(Vec3{p.x, p.y, p.z * squash[m]});
      source.normals.push_back(torus.normals[v]);
      source.uvs.push_back(torus.uvs[v]);
    }
    for (const u32 i : torus.indices)
      source.indices.push_back(base + i);
    source.primitives.push_back(
        assets::Primitive{first, torus.indices.size(), static_cast<i32>(m), -1});
    source.materials.push_back(torus.materials[0]);
  }

  assets::MeshData serial = source;
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(serial, "", RepackOptions{}, nullptr, report, &error), error);
  REQUIRE(report.materials_repacked == 3);
  REQUIRE(report.materials.size() == 3);
  u32 as_jobs = 0;
  for (const RepackedMaterial& m : report.materials) {
    MESSAGE(m.pieces << " pieces, " << m.shared_vertices << " shared vertices");
    CHECK(m.pieces > 1);  // or there is nothing to share out
    as_jobs += m.shared_vertices == 0 ? 1u : 0u;
  }
  CHECK(as_jobs > 1);  // or no two materials wait for jobs at once, which is what this case is for
  for (const u32 workers : {1u, 2u, 8u}) {
    CAPTURE(workers);
    jobs::JobSystemConfig config;
    config.performance_workers = workers;
    config.efficiency_workers = 1;
    config.pin_threads = false;
    jobs::JobSystem pool(config);
    assets::MeshData parallel = source;
    RepackReport parallel_report;
    REQUIRE_MESSAGE(repack_atlas(parallel, "", RepackOptions{}, &pool, parallel_report, &error),
                    error);
    CHECK(same_mesh(serial, parallel));
    REQUIRE(parallel_report.materials.size() == 3);
    for (u32 m = 0; m < 3; ++m) {
      const RepackedMaterial& one = report.materials[m];
      const RepackedMaterial& many = parallel_report.materials[m];
      CAPTURE(m);
      CHECK(many.material == one.material);
      CHECK(many.charts == one.charts);
      CHECK(many.pieces == one.pieces);
      CHECK(many.largest_piece == one.largest_piece);
      CHECK(many.shared_vertices == one.shared_vertices);
      CHECK(many.folded_triangles == one.folded_triangles);
      // What holds of the times on any pool: a piece's solve lies inside the stage.
      CHECK(many.conformal_longest_ms <= many.conformal_ms);
    }
  }
}

// The split of the charting time (G22). Every part is an interval of its own inside the whole it is
// a part of, so the sums hold however loaded the machine is; what the parts are is not asserted.
TEST_CASE("atlas: the report's times are parts of the whole they are reported in") {
  u32 islands = 0;
  u32 seams = 0;
  assets::MeshData mesh = shredded_mesh(islands, seams);
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(mesh, "", RepackOptions{}, nullptr, report, &error), error);
  REQUIRE(report.materials.size() == 1);
  const RepackedMaterial& m = report.materials[0];
  MESSAGE("chart " << m.chart_ms << " ms: proxy " << m.proxy_ms << ", transfer " << m.transfer_ms
                   << ", conformal " << m.conformal_ms << " (" << m.pieces
                   << " pieces, the longest " << m.conformal_longest_ms << "); pack " << m.pack_ms
                   << "; the step " << report.total_ms);
  CHECK(m.pieces > 0);
  CHECK(m.largest_piece > 0);
  CHECK(m.largest_piece <= m.triangles);
  CHECK(m.proxy_ms > 0.0);
  CHECK(m.transfer_ms > 0.0);
  CHECK(m.conformal_work_ms > 0.0);
  CHECK(m.conformal_longest_ms <= m.conformal_work_ms);
  CHECK(m.conformal_work_ms <= m.conformal_ms);  // one thread: the solves follow one another
  CHECK(m.proxy_ms + m.transfer_ms + m.conformal_ms <= m.chart_ms);
  CHECK(m.chart_ms + m.pack_ms <= report.chart_ms);
  CHECK(report.decode_ms + report.chart_ms + report.rebake_ms + report.encode_ms <=
        report.total_ms);

  // Charted directly there is no proxy, and so no transfer and no piece.
  RepackOptions options;
  options.proxy_triangles = 0;
  assets::MeshData direct = shredded_mesh(islands, seams);
  REQUIRE_MESSAGE(repack_atlas(direct, "", options, nullptr, report, &error), error);
  REQUIRE(report.materials.size() == 1);
  CHECK(report.materials[0].pieces == 0);
  CHECK(report.materials[0].proxy_ms == 0.0);
  CHECK(report.materials[0].conformal_ms == 0.0);
  CHECK(report.materials[0].chart_ms > 0.0);
}

TEST_CASE("atlas: charted directly, without a proxy, the texture is carried across as well") {
  u32 islands = 0;
  u32 seams_before = 0;
  assets::MeshData mesh = shredded_mesh(islands, seams_before);
  RepackOptions options;
  options.proxy_triangles = 0;  // xatlas cuts the full mesh itself
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(mesh, "", options, nullptr, report, &error), error);
  REQUIRE(report.materials.size() == 1);
  const RepackedMaterial& m = report.materials[0];
  MESSAGE("directly: " << m.charts << " charts, rebake error mean " << report.images[0].error.mean);
  CHECK(m.proxy_triangles == 0);
  CHECK(m.folded_triangles == 0);  // xatlas's own charts never fold
  CHECK(m.charts < islands);
  CHECK(report.images[0].error.mean < 1.0);
  // And the same bytes again, which is the direct path's determinism.
  assets::MeshData again = shredded_mesh(islands, seams_before);
  RepackReport again_report;
  REQUIRE(repack_atlas(again, "", options, nullptr, again_report));
  CHECK(same_mesh(mesh, again));
}

TEST_CASE("atlas: the options key moves with every option that changes the bytes") {
  const RepackOptions base;
  const u64 key = repack_options_key(base);
  CHECK(key == repack_options_key(RepackOptions{}));
  RepackOptions o = base;
  o.padding = 8;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.max_chart_cost_milli = 4000;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.proxy_triangles = 0;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.normal_maps = NormalMapMode::resample;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.max_resolution = 4096;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.dilation = 4;
  CHECK(repack_options_key(o) != key);
  o = base;
  o.supersample = 2;
  CHECK(repack_options_key(o) != key);
  // Only the measurement, not the bytes.
  o = base;
  o.error_samples = 16;
  CHECK(repack_options_key(o) == key);
}

TEST_CASE("atlas: untextured and unreadable materials keep their UVs and images") {
  u32 islands = 0;
  u32 seams = 0;
  assets::MeshData untextured = shredded_mesh(islands, seams);
  untextured.materials[0].base_color_image = -1;
  const assets::MeshData before = untextured;
  RepackReport report;
  REQUIRE(repack_atlas(untextured, "", RepackOptions{}, nullptr, report));
  CHECK(report.materials_repacked == 0);
  CHECK(report.materials_untextured == 1);
  CHECK(same_mesh(untextured, before));

  assets::MeshData unreadable = shredded_mesh(islands, seams);
  unreadable.images[0].bytes.assign(64, u8{0x5a});
  const assets::MeshData unreadable_before = unreadable;
  REQUIRE(repack_atlas(unreadable, "", RepackOptions{}, nullptr, report));
  CHECK(report.materials_repacked == 0);
  CHECK(report.materials_unreadable == 1);
  REQUIRE(report.notes.size() == 1);
  CHECK(report.notes[0].find("could not be read") != std::string::npos);
  CHECK(same_mesh(unreadable, unreadable_before));
}

// A textured 6x6 grid of unit quads (72 triangles, one UV island) with `degenerate` triangles
// appended to its primitive, each naming one grid vertex twice: faces xatlas refuses, which is what
// the gate counts alongside folds.
assets::MeshData grid_with_degenerate(u32 degenerate) {
  assets::MeshData mesh;
  constexpr u32 k_side = 7;
  for (u32 y = 0; y < k_side; ++y) {
    for (u32 x = 0; x < k_side; ++x) {
      mesh.positions.push_back(Vec3{static_cast<f32>(x), static_cast<f32>(y), 0.0f});
      mesh.normals.push_back(Vec3{0.0f, 0.0f, 1.0f});
      mesh.uvs.push_back(
          Vec2{static_cast<f32>(x) / (k_side - 1), static_cast<f32>(y) / (k_side - 1)});
    }
  }
  for (u32 y = 0; y + 1 < k_side; ++y) {
    for (u32 x = 0; x + 1 < k_side; ++x) {
      const u32 a = y * k_side + x;
      for (const u32 i : {a, a + 1, a + k_side + 1, a, a + k_side + 1, a + k_side})
        mesh.indices.push_back(i);
    }
  }
  for (u32 d = 0; d < degenerate; ++d) {
    const u32 a = d % (k_side - 1);
    for (const u32 i : {a, a + 1, a})
      mesh.indices.push_back(i);
  }
  mesh.primitives.push_back(assets::Primitive{0, mesh.indices.size(), 0, -1});
  assets::Material material;
  material.base_color_image = 0;
  mesh.materials.push_back(material);
  Vector<u8> rgba(64 * 64 * 4, u8{120});
  assets::ImageRef image;
  REQUIRE(image::encode_png(64, 64, 4, std::span<const u8>(rgba.data(), rgba.size()), image.bytes));
  mesh.images.push_back(std::move(image));
  return mesh;
}

TEST_CASE("atlas: a material whose new charts would leave over 5% of it unusable keeps its own") {
  // 8 refused faces of 80 is 10%: declined, and the mesh is exactly as it was, with a note.
  assets::MeshData declined = grid_with_degenerate(8);
  const assets::MeshData before = declined;
  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(declined, "", RepackOptions{}, nullptr, report, &error), error);
  CHECK(report.materials_repacked == 0);
  CHECK(report.materials_declined == 1);
  REQUIRE(report.notes.size() == 1);
  MESSAGE(report.notes[0]);
  CHECK(report.notes[0].find("keeps its own UVs and images") != std::string::npos);
  CHECK(same_mesh(declined, before));

  // 2 of 74 is under 3%: repacked, and the refused faces borrow their corners' UVs from the chart
  // the same points are in, so they open no island of their own and stretch across nothing.
  assets::MeshData taken = grid_with_degenerate(2);
  REQUIRE_MESSAGE(repack_atlas(taken, "", RepackOptions{}, nullptr, report, &error), error);
  CHECK(report.materials_repacked == 1);
  CHECK(report.materials_declined == 0);
  REQUIRE(report.materials.size() == 1);
  CHECK(report.materials[0].unatlased_triangles == 2);
  for (u32 t = 72; t < 74; ++t) {
    for (u32 k = 0; k < 3; ++k) {
      const u32 v = taken.indices[t * 3 + k];
      bool found = false;  // a grid triangle's vertex at the same point with the same UV
      for (u32 i = 0; i < 72 * 3 && !found; ++i) {
        const u32 w = taken.indices[i];
        const Vec3 p = taken.positions[w];
        const Vec3 q = taken.positions[v];
        found = p.x == q.x && p.y == q.y && p.z == q.z && taken.uvs[w].x == taken.uvs[v].x &&
                taken.uvs[w].y == taken.uvs[v].y;
      }
      CHECK(found);
    }
  }
}

TEST_CASE("atlas: supersampling bakes the atlas and its images at a multiple of the source side") {
  RepackOptions options;
  options.min_resolution = 32;  // the grid's texture is 64 texels a side
  for (const u32 factor : {1u, 2u, 4u}) {
    assets::MeshData mesh = grid_with_degenerate(0);
    options.supersample = factor;
    RepackReport report;
    std::string error;
    REQUIRE_MESSAGE(repack_atlas(mesh, "", options, nullptr, report, &error), error);
    REQUIRE(report.materials.size() == 1);
    REQUIRE(report.images.size() == 1);
    CHECK(report.materials[0].resolution == 64 * factor);
    CHECK(report.images[0].width == 64 * factor);
    CHECK(report.images[0].error.mean < 1.0);  // a flat grey source comes back flat grey
  }
  assets::MeshData mesh = grid_with_degenerate(0);
  const assets::MeshData before = mesh;
  options.supersample = 3;
  RepackReport report;
  std::string error;
  CHECK_FALSE(repack_atlas(mesh, "", options, nullptr, report, &error));
  CHECK_FALSE(error.empty());
  CHECK(same_mesh(mesh, before));
}

TEST_CASE("atlas: skin bindings, morph deltas and vertex ids follow a vertex into every copy") {
  // A 6x6 grid of unit quads with one vertex per position (so a position names its vertex), one
  // UV island, a skin binding and a morph delta that encode the vertex's own index.
  assets::MeshData mesh;
  constexpr u32 k_side = 7;
  geometry::MorphChannelSource channel;
  channel.name = "index";
  for (u32 y = 0; y < k_side; ++y) {
    for (u32 x = 0; x < k_side; ++x) {
      const u32 v = y * k_side + x;
      // A fold down the middle, so xatlas has a reason to cut.
      const f32 z = x > k_side / 2 ? static_cast<f32>(x - k_side / 2) : 0.0f;
      mesh.positions.push_back(Vec3{static_cast<f32>(x), static_cast<f32>(y), z});
      mesh.normals.push_back(Vec3{0.0f, 0.0f, 1.0f});
      mesh.uvs.push_back(
          Vec2{static_cast<f32>(x) / (k_side - 1), static_cast<f32>(y) / (k_side - 1)});
      geometry::SkinBinding skin;
      skin.joints[0] = static_cast<u8>(v);
      mesh.skin_bindings.push_back(skin);
      mesh.vertex_ids.push_back(1000u + v);
      if (v % 3 != 0) {  // a sparse channel: not every vertex has a delta
        channel.vertices.push_back(v);
        channel.position_deltas.push_back(Vec3{static_cast<f32>(v), 0.0f, 0.0f});
        channel.normal_deltas.push_back(Vec3{0.0f, static_cast<f32>(v), 0.0f});
      }
    }
  }
  mesh.morph.push_back(channel);
  for (u32 y = 0; y + 1 < k_side; ++y) {
    for (u32 x = 0; x + 1 < k_side; ++x) {
      const u32 a = y * k_side + x;
      for (const u32 i : {a, a + 1, a + k_side + 1, a, a + k_side + 1, a + k_side})
        mesh.indices.push_back(i);
    }
  }
  mesh.primitives.push_back(assets::Primitive{0, mesh.indices.size(), 0, -1});
  assets::Material material;
  material.base_color_image = 0;
  mesh.materials.push_back(material);
  Vector<u8> rgba(64 * 64 * 4, u8{200});
  assets::ImageRef image;
  REQUIRE(image::encode_png(64, 64, 4, std::span<const u8>(rgba.data(), rgba.size()), image.bytes));
  mesh.images.push_back(std::move(image));
  const u32 before = mesh.positions.size();

  RepackReport report;
  std::string error;
  REQUIRE_MESSAGE(repack_atlas(mesh, "", RepackOptions{}, nullptr, report, &error), error);
  REQUIRE(mesh.positions.size() > before);
  REQUIRE(mesh.skin_bindings.size() == mesh.positions.size());
  REQUIRE(mesh.vertex_ids.size() == mesh.positions.size());
  const geometry::MorphChannelSource& out = mesh.morph[0];
  REQUIRE(out.vertices.size() == out.position_deltas.size());
  REQUIRE(out.vertices.size() == out.normal_deltas.size());
  CHECK(std::is_sorted(out.vertices.begin(), out.vertices.end()));
  u32 copies_with_delta = 0;
  for (u32 k = before; k < mesh.positions.size(); ++k) {
    const Vec3 p = mesh.positions[k];
    const u32 v = static_cast<u32>(p.y) * k_side + static_cast<u32>(p.x);
    CHECK(mesh.skin_bindings[k].joints[0] == v);
    CHECK(mesh.vertex_ids[k] == 1000u + v);  // a copy is the same point of the base
    const auto it = std::lower_bound(out.vertices.begin(), out.vertices.end(), k);
    const bool has = it != out.vertices.end() && *it == k;
    CHECK(has == (v % 3 != 0));
    if (has) {
      const u32 e = static_cast<u32>(it - out.vertices.begin());
      CHECK(out.position_deltas[e].x == static_cast<f32>(v));
      CHECK(out.normal_deltas[e].y == static_cast<f32>(v));
      ++copies_with_delta;
    }
  }
  CHECK(copies_with_delta > 0);
}

TEST_CASE("atlas: a malformed mesh is refused and left as it was") {
  u32 islands = 0;
  u32 seams = 0;
  assets::MeshData mesh = shredded_mesh(islands, seams);
  mesh.indices.push_back(mesh.positions.size() + 5);
  mesh.indices.push_back(0);
  mesh.indices.push_back(1);
  const assets::MeshData before = mesh;
  RepackReport report;
  std::string error;
  CHECK_FALSE(repack_atlas(mesh, "", RepackOptions{}, nullptr, report, &error));
  CHECK_FALSE(error.empty());
  CHECK(same_mesh(mesh, before));
}
