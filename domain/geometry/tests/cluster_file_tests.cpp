// The .clusters container: a DAG plus its materials written, read back, and compared array by
// array (including the eight words of the material record that used to be padding, and a
// material that leaves them zero as an older file does); the forward-compatibility rule
// (unknown sections are skipped); and the five ways a file can be broken, each with its own
// message and an untouched output.
#include <core/hash/hash.h>
#include <domain/geometry/cluster_file.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

// The same heightfield the LOD tests use, so the DAG has several levels and real error bounds.
void make_terrain(u32 n, f32 extent, Vector<Vec3>& positions, Vector<u32>& indices) {
  positions.clear();
  indices.clear();
  for (u32 z = 0; z < n; ++z) {
    for (u32 x = 0; x < n; ++x) {
      const f32 fx = -extent + 2.0f * extent * static_cast<f32>(x) / (n - 1);
      const f32 fz = -extent + 2.0f * extent * static_cast<f32>(z) / (n - 1);
      const f32 h = 0.9f * std::sin(fx * 0.55f) * std::cos(fz * 0.4f) +
                    0.35f * std::sin(fx * 1.7f + fz * 1.1f);
      positions.push_back(Vec3{fx, h, fz});
    }
  }
  for (u32 z = 0; z + 1 < n; ++z) {
    for (u32 x = 0; x + 1 < n; ++x) {
      const u32 a = z * n + x;
      indices.push_back(a);
      indices.push_back(a + n);
      indices.push_back(a + 1);
      indices.push_back(a + 1);
      indices.push_back(a + n);
      indices.push_back(a + n + 1);
    }
  }
}

template <class T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  if (a.size() != b.size()) return false;
  if (a.empty()) return true;
  return std::memcmp(a.data(), b.data(), static_cast<usize>(a.size()) * sizeof(T)) == 0;
}

// Stand-in bytes for an embedded image: this module carries encoded files without looking at
// them, so what matters here is that they are a run of bytes that is not all the same and is long
// enough that a memcmp is doing work. `foundation/image` is where real PNGs are made.
Vector<u8> fake_png() {
  Vector<u8> bytes;
  bytes.reserve(1024);
  const u8 signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  for (const u8 b : signature)
    bytes.push_back(b);
  for (u32 i = 8; i < 1024; ++i)
    bytes.push_back(static_cast<u8>((i * 37u + (i >> 3)) & 0xffu));
  return bytes;
}

// A DAG over a small terrain, wrapped with two materials, three images (one named by a path, two
// embedded with the same bytes), and a material index per cluster. `indices` is what
// validate_cluster_lod checks the result against.
void make_fixture(ClusterFileData& data, Vector<u32>& indices) {
  Vector<Vec3> positions;
  make_terrain(65, 10.0f, positions, indices);
  std::string error;
  // With the ids every container built from a glTF carries: the base's rule for a mesh nobody
  // named, so the stream is the one `engine-content build` writes.
  Vector<u32> ids;
  position_weld_ids(positions, ids);
  AttributeSource attributes;
  attributes.vertex_ids = std::span<const u32>(ids.data(), ids.size());
  attributes.vertex_id_source = VertexIdSource::position_weld;
  REQUIRE_MESSAGE(
      build_cluster_lod(positions, indices, ClusterLodOptions{}, data.mesh, &error, attributes),
      error);
  // Laid out in streaming pages, as `engine-content build` writes it: the clusters are renumbered
  // and the two page sections travel with them.
  ClusterPagesOptions page_options;
  page_options.page_bytes = 64 * 1024;
  REQUIRE_MESSAGE(build_cluster_pages(data.mesh, page_options, data.pages, &error), error);
  data.materials.resize(2);
  data.materials[0].base_color = Vec4{0.82f, 0.71f, 0.49f, 1.0f};
  data.materials[0].metallic = 0.0f;
  data.materials[0].roughness = 0.85f;
  data.materials[0].base_color_image = 0;
  // The eight words that used to be padding: the three one-based image slots, the emissive
  // factor, the normal scale, and the packed alpha word.
  data.materials[0].normal_image = 1;
  data.materials[0].metallic_roughness_image = encode_optional_image(1);
  data.materials[0].occlusion_image = encode_optional_image(1);
  data.materials[0].emissive_image = encode_optional_image(0);
  data.materials[0].emissive = Vec3{0.05f, 0.02f, 0.0f};
  data.materials[0].normal_scale = 1.5f;
  data.materials[0].alpha = encode_alpha_word(1 /* mask */, true, 0.25f);
  data.materials[1].base_color = Vec4{0.18f, 0.32f, 0.91f, 1.0f};
  data.materials[1].metallic = 1.0f;
  data.materials[1].roughness = 0.2f;
  data.materials[1].alpha = 0;  // what a file written before the word existed reads
  data.image_paths.push_back("textures/sand_basecolor.png");
  data.image_paths.push_back("");  // an embedded image keeps its slot with an empty path
  data.image_paths.push_back("");  // and so does a second one with the same bytes
  // The images themselves: the first is a file beside the source and carries nothing, the second
  // is embedded, and the third is the same bytes again — which is what an exporter that packs
  // occlusion, roughness, and metallic into one texture and names it twice produces.
  data.images.resize(3);
  data.images[1].mime_type = "image/png";
  data.images[1].bytes = fake_png();
  data.images[2].mime_type = "image/png";
  data.images[2].bytes = fake_png();
  data.source_path = "content/samples/Terrain/terrain.gltf";
  data.source_hash = 0x0123'4567'89ab'cdefull;
  data.build_key =
      cluster_cache_key(data.source_hash, ClusterLodOptions{}, true, page_options.page_bytes);
  data.cluster_material.reserve(data.mesh.mesh.clusters.size());
  for (u32 i = 0; i < data.mesh.mesh.clusters.size(); ++i)
    data.cluster_material.push_back(i % 2);
}

void check_equal(const ClusterFileData& read, const ClusterFileData& written) {
  CHECK(same_bytes(read.mesh.mesh.clusters, written.mesh.mesh.clusters));
  CHECK(same_bytes(read.mesh.lod, written.mesh.lod));
  CHECK(same_bytes(read.mesh.mesh.vertices, written.mesh.mesh.vertices));
  CHECK(same_bytes(read.mesh.mesh.attributes, written.mesh.mesh.attributes));
  CHECK(same_bytes(read.mesh.mesh.triangles, written.mesh.mesh.triangles));
  CHECK(same_bytes(read.mesh.mesh.vertex_source, written.mesh.mesh.vertex_source));
  CHECK(same_bytes(read.mesh.mesh.skin, written.mesh.mesh.skin));
  CHECK(read.mesh.mesh.skin_joint_count == written.mesh.mesh.skin_joint_count);
  CHECK(same_bytes(read.mesh.mesh.vertex_ids, written.mesh.mesh.vertex_ids));
  CHECK(read.mesh.mesh.vertex_id_source == written.mesh.mesh.vertex_id_source);
  CHECK(same_bytes(read.mesh.level_cluster_counts, written.mesh.level_cluster_counts));
  CHECK(same_bytes(read.cluster_material, written.cluster_material));
  CHECK(same_bytes(read.materials, written.materials));
  CHECK(same_bytes(read.material_sampling, written.material_sampling));
  CHECK(same_bytes(read.pages.pages, written.pages.pages));
  CHECK(same_bytes(read.pages.child_pages, written.pages.child_pages));
  CHECK(read.pages.page_bytes_target == written.pages.page_bytes_target);
  CHECK(read.mesh.group_count == written.mesh.group_count);
  CHECK(read.mesh.leaf_triangle_count == written.mesh.leaf_triangle_count);
  CHECK(read.mesh.mesh.source_vertex_count == written.mesh.mesh.source_vertex_count);
  CHECK(read.mesh.mesh.source_triangle_count == written.mesh.mesh.source_triangle_count);
  REQUIRE(read.image_paths.size() == written.image_paths.size());
  for (u32 i = 0; i < read.image_paths.size(); ++i)
    CHECK(read.image_paths[i] == written.image_paths[i]);
  REQUIRE(read.images.size() == written.images.size());
  for (u32 i = 0; i < read.images.size(); ++i) {
    CHECK(read.images[i].mime_type == written.images[i].mime_type);
    CHECK(same_bytes(read.images[i].bytes, written.images[i].bytes));
  }
  CHECK(read.source_path == written.source_path);
  CHECK(read.source_hash == written.source_hash);
  CHECK(read.build_key == written.build_key);
}

std::span<const u8> view(const std::string& file) {
  return std::span<const u8>(reinterpret_cast<const u8*>(file.data()), file.size());
}

// The file offset of the table record for `kind`, and the record itself; 0 when there is none.
usize find_section(const std::string& file, ClusterSection kind, ClusterFileSection& out) {
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(ClusterFileHeader) + sizeof(ClusterFileSection) * i;
    ClusterFileSection record;
    std::memcpy(&record, file.data() + at, sizeof(record));
    if (record.kind == static_cast<u32>(kind)) {
      out = record;
      return at;
    }
  }
  return 0;
}

void patch(std::string& file, usize at, const void* data, usize size) {
  std::memcpy(file.data() + at, data, size);
}

// Recomputes the content hash after a deliberate edit, so a test can change the structure
// without the hash check hiding what it wanted to exercise.
void rehash(std::string& file) {
  const u64 content = hash_bytes(file.data() + 32, file.size() - 32);
  patch(file, 24, &content, sizeof(content));
}

// A copy of `file` with one section of an unknown kind inserted: 48 bytes go between the table
// and the first payload (24 for the record and 24 of padding), so every payload offset shifts
// by a multiple of the 16-byte alignment, and the unknown payload is appended at the end.
std::string with_unknown_section(const std::string& file) {
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  const u64 table_end =
      sizeof(ClusterFileHeader) + sizeof(ClusterFileSection) * header.section_count;
  Vector<ClusterFileSection> sections(header.section_count);
  u64 first_payload = header.total_bytes;
  for (u32 i = 0; i < header.section_count; ++i) {
    std::memcpy(&sections[i],
                file.data() + sizeof(ClusterFileHeader) + sizeof(ClusterFileSection) * i,
                sizeof(ClusterFileSection));
    if (sections[i].offset < first_payload) first_payload = sections[i].offset;
  }
  // Payloads move to the first 16-byte boundary after the table grown by one record.
  const u64 shift = (table_end + sizeof(ClusterFileSection) + 15) / 16 * 16 - first_payload;

  std::string out;
  out.append(file, 0, sizeof(ClusterFileHeader));
  for (ClusterFileSection section : sections) {
    section.offset += shift;
    out.append(reinterpret_cast<const char*>(&section), sizeof(section));
  }
  ClusterFileSection unknown;
  unknown.kind = 4242;  // a kind from a build that does not exist yet
  unknown.element_size = 4;
  unknown.element_count = 4;
  const usize unknown_record_at = out.size();
  out.append(reinterpret_cast<const char*>(&unknown), sizeof(unknown));
  out.append(static_cast<usize>(first_payload + shift) - out.size(), '\0');
  out.append(file, static_cast<usize>(first_payload),
             static_cast<usize>(header.total_bytes - first_payload));
  while (out.size() % 16 != 0)
    out.push_back('\0');
  unknown.offset = out.size();
  out.append(16, static_cast<char>(0xab));
  patch(out, unknown_record_at, &unknown, sizeof(unknown));

  header.section_count += 1;
  header.total_bytes = out.size();
  std::memcpy(out.data(), &header, sizeof(header));
  rehash(out);
  return out;
}

}  // namespace

TEST_CASE("cluster file: a DAG with materials survives a round trip array by array") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const std::string path = tmp.file("terrain.clusters");

  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  check_equal(read, data);
  CHECK_MESSAGE(validate_cluster_lod(read.mesh, indices, &error), error);
  CHECK(read.mesh.leaf_triangle_count == 8192);
  CHECK(read.mesh.level_cluster_counts.size() >= 3);

  // The record's second half, which was padding: the slots come back one-based and decode to
  // the -1 convention, the packed alpha word unpacks, and a zero word is opaque with no
  // image anywhere, which is exactly what a file written before these words existed reads.
  CHECK(decode_optional_image(read.materials[0].metallic_roughness_image) == 1);
  CHECK(decode_optional_image(read.materials[0].occlusion_image) == 1);
  CHECK(decode_optional_image(read.materials[0].emissive_image) == 0);
  CHECK(length(read.materials[0].emissive - Vec3{0.05f, 0.02f, 0.0f}) < 1e-6f);
  CHECK(std::fabs(read.materials[0].normal_scale - 1.5f) < 1e-6f);
  CHECK(alpha_word_mode(read.materials[0].alpha) == 1);
  CHECK(alpha_word_double_sided(read.materials[0].alpha));
  CHECK(std::fabs(alpha_word_cutoff(read.materials[0].alpha) - 0.25f) < 1e-4f);
  CHECK(decode_optional_image(read.materials[1].metallic_roughness_image) == -1);
  CHECK(decode_optional_image(read.materials[1].occlusion_image) == -1);
  CHECK(decode_optional_image(read.materials[1].emissive_image) == -1);
  CHECK(alpha_word_mode(read.materials[1].alpha) == 0);
  CHECK_FALSE(alpha_word_double_sided(read.materials[1].alpha));
  CHECK(alpha_word_cutoff(read.materials[1].alpha) == 0.0f);

  // The bytes on disk say what the header promised, and the hash is the one computed in memory.
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  CHECK(std::memcmp(header.magic, "CLST", 4) == 0);
  CHECK(header.version == k_cluster_file_version);
  CHECK(header.flags == 0);
  CHECK(header.section_count == 33);
  CHECK(header.total_bytes == file.size());
  CHECK(header.content_hash == cluster_file_hash(data));
  for (u32 i = 0; i < header.section_count; ++i) {
    ClusterFileSection section;
    std::memcpy(&section, file.data() + sizeof(header) + sizeof(section) * i, sizeof(section));
    CHECK(section.offset % k_cluster_file_alignment == 0);
    CHECK(section.offset + section.element_size * section.element_count <= header.total_bytes);
    CHECK(std::string(cluster_section_name(section.kind)) != "unknown");
  }
  MESSAGE("terrain.clusters: " << file.size() << " bytes, " << data.mesh.mesh.clusters.size()
                               << " clusters, " << data.mesh.level_cluster_counts.size()
                               << " levels");

  // Reading the same bytes from memory gives the same thing as reading the file.
  ClusterFileData from_memory;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(file), from_memory, &error), error);
  check_equal(from_memory, read);
}

TEST_CASE("cluster file: the page table round-trips, and a file without one reads empty") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  REQUIRE(data.pages.pages.size() > 1);
  const std::string path = tmp.file("pages.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);

  // The descriptors and the flat child-page list come back as they were written, and the two
  // per-cluster tables the file does not store are rebuilt from them.
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  check_equal(read, data);
  CHECK(read.pages.page_of_cluster.size() == read.mesh.mesh.clusters.size());
  CHECK(read.pages.children.size() == read.mesh.mesh.clusters.size());
  // The byte target is written down rather than guessed at: the largest page is only a lower
  // bound on it, and for a mesh that fits in one page it is that page's own size.
  CHECK(read.pages.page_bytes_target == 64 * 1024);
  CHECK(same_bytes(read.pages.page_of_cluster, data.pages.page_of_cluster));
  CHECK(same_bytes(read.pages.children, data.pages.children));
  CHECK_MESSAGE(validate_cluster_pages(read.mesh, read.pages, &error), error);
  CHECK_MESSAGE(validate_cluster_lod(read.mesh, indices, &error), error);
  // The container's clusters are in page order, so the coarsest level is first rather than last.
  CHECK(read.mesh.lod[0].level + 1 == read.mesh.level_cluster_counts.size());
  MESSAGE("pages.clusters: " << data.pages.pages.size() << " pages over "
                             << data.mesh.mesh.clusters.size() << " clusters, "
                             << data.pages.child_pages.size() << " child page entries");

  // Both sections are written even when there is no page table, so the section list does not
  // depend on how the container was built, and a mesh with no pages reads back with none.
  ClusterFileData unpaged = data;
  unpaged.pages = ClusterPages{};
  const std::string unpaged_path = tmp.file("unpaged.clusters");
  REQUIRE_MESSAGE(write_cluster_file(unpaged_path, unpaged, &error), error);
  ClusterFileData read_unpaged;
  REQUIRE_MESSAGE(read_cluster_file(unpaged_path, read_unpaged, &error), error);
  CHECK(read_unpaged.pages.pages.empty());
  CHECK(read_unpaged.pages.page_of_cluster.empty());
  check_equal(read_unpaged, unpaged);

  // A file from a build that did not know about pages: the kind becomes one this build does not
  // know, and everything else still loads.
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  usize pages_at = 0;
  ClusterFileSection section{};
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(section) * i;
    ClusterFileSection record;
    std::memcpy(&record, file.data() + at, sizeof(record));
    if (record.kind == static_cast<u32>(ClusterSection::Pages)) {
      pages_at = at;
      section = record;
    }
  }
  REQUIRE(pages_at != 0);
  CHECK(section.element_size == sizeof(ClusterPageDesc));
  CHECK(section.element_count == data.pages.pages.size());
  CHECK(std::string(cluster_section_name(section.kind)) == "pages");
  std::string older = file;
  ClusterFileSection renamed = section;
  renamed.kind = 31339;
  patch(older, pages_at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.pages.pages.empty());
  check_equal(without, unpaged);
}

TEST_CASE("cluster file: a reader gives the resident tables now and the page streams by range") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  REQUIRE(data.pages.pages.size() > 1);
  const std::string path = tmp.file("ranged.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData whole;
  REQUIRE_MESSAGE(read_cluster_file(path, whole, &error), error);

  ClusterFileReader reader;
  ClusterFileData resident;
  REQUIRE_MESSAGE(reader.open(path, &resident, &error), error);
  CHECK(reader.valid());
  CHECK(reader.path() == path);
  CHECK(reader.file().size() > 0);

  // **The resident read is the full read minus the paged streams**, and the only way to keep two
  // readers of one format from drifting is to say so as an assertion rather than in a comment.
  CHECK(same_bytes(resident.mesh.mesh.clusters, whole.mesh.mesh.clusters));
  CHECK(same_bytes(resident.mesh.lod, whole.mesh.lod));
  CHECK(same_bytes(resident.mesh.level_cluster_counts, whole.mesh.level_cluster_counts));
  CHECK(resident.mesh.group_count == whole.mesh.group_count);
  CHECK(resident.mesh.leaf_triangle_count == whole.mesh.leaf_triangle_count);
  CHECK(resident.mesh.mesh.source_vertex_count == whole.mesh.mesh.source_vertex_count);
  CHECK(resident.mesh.mesh.source_triangle_count == whole.mesh.mesh.source_triangle_count);
  // The 16-bit grid comes off the scalars and not off a requantization of an empty mesh, which is
  // why the paged sections are listed with zero elements rather than left out.
  CHECK(resident.mesh.mesh.quant_scale == whole.mesh.mesh.quant_scale);
  CHECK(resident.mesh.mesh.quant_origin.x == whole.mesh.mesh.quant_origin.x);
  CHECK(same_bytes(resident.pages.pages, whole.pages.pages));
  CHECK(same_bytes(resident.pages.child_pages, whole.pages.child_pages));
  CHECK(same_bytes(resident.pages.page_of_cluster, whole.pages.page_of_cluster));
  CHECK(same_bytes(resident.pages.children, whole.pages.children));
  CHECK(resident.pages.page_bytes_target == whole.pages.page_bytes_target);
  CHECK(same_bytes(resident.cluster_material, whole.cluster_material));
  CHECK(same_bytes(resident.materials, whole.materials));
  REQUIRE(resident.image_paths.size() == whole.image_paths.size());
  for (u32 i = 0; i < resident.image_paths.size(); ++i)
    CHECK(resident.image_paths[i] == whole.image_paths[i]);
  REQUIRE(resident.images.size() == whole.images.size());
  for (u32 i = 0; i < resident.images.size(); ++i) {
    CHECK(resident.images[i].mime_type == whole.images[i].mime_type);
    CHECK(same_bytes(resident.images[i].bytes, whole.images[i].bytes));
  }
  CHECK(resident.source_path == whole.source_path);
  CHECK(resident.source_hash == whole.source_hash);
  CHECK(resident.build_key == whole.build_key);
  CHECK(reader.header_hash() == cluster_file_hash(whole));

  // And the paged streams are **not** in it: that is the whole point.
  CHECK(resident.mesh.mesh.vertices.empty());
  CHECK(resident.mesh.mesh.quantized.empty());
  CHECK(resident.mesh.mesh.attributes.empty());
  CHECK(resident.mesh.mesh.triangles.empty());
  CHECK(resident.mesh.mesh.vertex_source.empty());
  CHECK(reader.element_count(ClusterSection::Quantized) == whole.mesh.mesh.quantized.size());
  CHECK(reader.element_count(ClusterSection::Triangles) == whole.mesh.mesh.triangles.size());
  // The ids are a paged stream like the bindings, but the word saying what id space they are in
  // is resident: it is what a caller checks before fetching any of them.
  REQUIRE(!whole.mesh.mesh.vertex_ids.empty());
  CHECK(resident.mesh.mesh.vertex_ids.empty());
  CHECK(resident.mesh.mesh.vertex_id_source == VertexIdSource::position_weld);
  CHECK(reader.element_count(ClusterSection::VertexIds) == whole.mesh.mesh.vertex_ids.size());

  // Every page's slice of every paged stream is one contiguous range, and reading it gives what
  // the full read has at the same indices. This is the property the whole file-backed page source
  // rests on — `build_cluster_pages` reordered the streams so that it holds.
  Vector<u8> buffer;
  for (u32 p = 0; p < resident.pages.pages.size(); ++p) {
    const ClusterPageDesc& page = resident.pages.pages[p];
    u64 offset = 0;
    u64 bytes = 0;
    REQUIRE(reader.range(ClusterSection::Quantized, sizeof(u16), u64{page.first_vertex} * 3,
                         u64{page.vertex_count} * 3, offset, bytes));
    CHECK(bytes == u64{page.vertex_count} * 3 * sizeof(u16));
    buffer.resize(static_cast<u32>(bytes));
    u64 read = 0;
    REQUIRE(reader.file().read_at(offset, buffer.data(), bytes, read) == io::Status::Ok);
    REQUIRE(read == bytes);
    CHECK(std::memcmp(buffer.data(), whole.mesh.mesh.quantized.data() + u64{page.first_vertex} * 3,
                      static_cast<usize>(bytes)) == 0);

    REQUIRE(reader.range(ClusterSection::Attributes, sizeof(VertexAttributes), page.first_vertex,
                         page.vertex_count, offset, bytes));
    buffer.resize(static_cast<u32>(bytes));
    REQUIRE(reader.file().read_at(offset, buffer.data(), bytes, read) == io::Status::Ok);
    REQUIRE(read == bytes);
    CHECK(std::memcmp(buffer.data(), whole.mesh.mesh.attributes.data() + page.first_vertex,
                      static_cast<usize>(bytes)) == 0);

    REQUIRE(reader.range(ClusterSection::Triangles, sizeof(u32), page.first_triangle,
                         page.triangle_count, offset, bytes));
    buffer.resize(static_cast<u32>(bytes));
    REQUIRE(reader.file().read_at(offset, buffer.data(), bytes, read) == io::Status::Ok);
    REQUIRE(read == bytes);
    CHECK(std::memcmp(buffer.data(), whole.mesh.mesh.triangles.data() + page.first_triangle,
                      static_cast<usize>(bytes)) == 0);

    REQUIRE(reader.range(ClusterSection::Vertices, sizeof(Vec3), page.first_vertex,
                         page.vertex_count, offset, bytes));
    buffer.resize(static_cast<u32>(bytes));
    REQUIRE(reader.file().read_at(offset, buffer.data(), bytes, read) == io::Status::Ok);
    REQUIRE(read == bytes);
    CHECK(std::memcmp(buffer.data(), whole.mesh.mesh.vertices.data() + page.first_vertex,
                      static_cast<usize>(bytes)) == 0);

    REQUIRE(reader.range(ClusterSection::VertexIds, sizeof(u32), page.first_vertex,
                         page.vertex_count, offset, bytes));
    buffer.resize(static_cast<u32>(bytes));
    REQUIRE(reader.file().read_at(offset, buffer.data(), bytes, read) == io::Status::Ok);
    REQUIRE(read == bytes);
    CHECK(std::memcmp(buffer.data(), whole.mesh.mesh.vertex_ids.data() + page.first_vertex,
                      static_cast<usize>(bytes)) == 0);
  }

  // A range that asks for the wrong element size, a run past the end, and a kind the container
  // does not carry are all answered with false and zeros rather than a fault, so a caller may ask
  // about a section an older container has none of.
  u64 offset = 0;
  u64 bytes = 1;
  CHECK_FALSE(reader.range(ClusterSection::Triangles, sizeof(u16), 0, 1, offset, bytes));
  CHECK(bytes == 0);
  CHECK_FALSE(reader.range(ClusterSection::Triangles, sizeof(u32), whole.mesh.mesh.triangles.size(),
                           1, offset, bytes));
  CHECK(reader.range(ClusterSection::Triangles, sizeof(u32), 0, 0, offset, bytes));
  CHECK(bytes == 0);
  CHECK(reader.element_count(static_cast<ClusterSection>(31339)) == 0);
  CHECK_FALSE(reader.range(static_cast<ClusterSection>(31339), 4, 0, 1, offset, bytes));

  // Header and table only: no resident decode at all, and the ranges still answer.
  ClusterFileReader table_only;
  REQUIRE_MESSAGE(table_only.open(path, nullptr, &error), error);
  CHECK(table_only.range(ClusterSection::Triangles, sizeof(u32), 0, 1, offset, bytes));
  CHECK(bytes == sizeof(u32));
  table_only.close();
  CHECK_FALSE(table_only.valid());
  CHECK_FALSE(table_only.range(ClusterSection::Triangles, sizeof(u32), 0, 1, offset, bytes));

  // The structural checks are the full read's, so a broken container is refused here too and by
  // the same sentence; the payload hash is the one thing this reader does not look at.
  ClusterFileReader missing;
  CHECK_FALSE(missing.open(tmp.file("nothing.clusters"), &resident, &error));
  CHECK(error.find("cannot open") != std::string::npos);
  const std::string wrong = tmp.file("wrong.clusters");
  REQUIRE(io::write_file(wrong, "NOPE and then some padding to get past the header size") ==
          io::Status::Ok);
  CHECK_FALSE(missing.open(wrong, &resident, &error));
  CHECK(error.find("magic") != std::string::npos);
  CHECK(resident.mesh.mesh.clusters.empty());
}

TEST_CASE("cluster file: the skin bindings round-trip, and a file without them reads unskinned") {
  const test::TempDir tmp("cluster_file_skin");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  // Bind the fixture's vertices to two joints. The mesh is already laid out in pages, so this
  // stands in for a skinned container exactly as `engine-content build` would write one.
  ClusterMesh& geo = data.mesh.mesh;
  geo.skin.clear();
  geo.skin.reserve(geo.vertices.size());
  for (u32 v = 0; v < geo.vertices.size(); ++v) {
    const u32 joints[4] = {0, 1, 0, 0};
    const f32 t = (geo.vertices[v].x + 10.0f) / 20.0f;
    const f32 weights[4] = {1.0f - t, t, 0.0f, 0.0f};
    geo.skin.push_back(make_skin_binding(joints, weights));
  }
  geo.skin_joint_count = 2;

  const std::string path = tmp.file("skinned.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  check_equal(read, data);
  REQUIRE(read.mesh.mesh.skin.size() == read.mesh.mesh.vertices.size());
  CHECK(read.mesh.mesh.skin_joint_count == 2);
  CHECK_MESSAGE(validate_cluster_lod(read.mesh, indices, &error), error);

  // A container written before skinning existed: the kind becomes one this build does not know,
  // and what comes back is the same mesh with no bindings rather than a failure.
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  usize skin_at = 0;
  ClusterFileSection section{};
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(section) * i;
    ClusterFileSection record;
    std::memcpy(&record, file.data() + at, sizeof(record));
    if (record.kind == static_cast<u32>(ClusterSection::Skin)) {
      skin_at = at;
      section = record;
    }
  }
  REQUIRE(skin_at != 0);
  CHECK(section.element_size == sizeof(SkinBinding));
  CHECK(section.element_count == geo.skin.size());
  CHECK(std::string(cluster_section_name(section.kind)) == "skin");
  std::string older = file;
  ClusterFileSection renamed = section;
  renamed.kind = 31341;
  patch(older, skin_at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.mesh.mesh.skin.empty());
  CHECK(without.mesh.mesh.skin_joint_count == 0);
  CHECK(same_bytes(without.mesh.mesh.vertices, data.mesh.mesh.vertices));

  // Bindings with no joint count is the one combination that is refused: a palette nothing can
  // be checked against is worse than no palette at all.
  std::string orphaned = file;
  usize width_at = 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(section) * i;
    ClusterFileSection record;
    std::memcpy(&record, file.data() + at, sizeof(record));
    if (record.kind == static_cast<u32>(ClusterSection::SkinScalars)) width_at = at;
  }
  REQUIRE(width_at != 0);
  ClusterFileSection dropped;
  std::memcpy(&dropped, file.data() + width_at, sizeof(dropped));
  dropped.kind = 31342;
  patch(orphaned, width_at, &dropped, sizeof(dropped));
  rehash(orphaned);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file_memory(view(orphaned), refused, &error));
  CHECK(error.find("joint count") != std::string::npos);
}

TEST_CASE("cluster file: the vertex ids round-trip, and a file without them reads with none") {
  const test::TempDir tmp("cluster_file_ids");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  // Authored ids rather than derived ones, sparse and far from zero, so a reader that assumed ids
  // were dense ranks would show it. The fixture's source vertices are the terrain's; every copy of
  // one gets the same id, which is the property the validator checks.
  ClusterMesh& geo = data.mesh.mesh;
  for (u32 v = 0; v < geo.vertices.size(); ++v)
    geo.vertex_ids[v] = geo.vertex_source[v] * 3u + 1000u;
  geo.vertex_id_source = VertexIdSource::authored;

  const std::string path = tmp.file("ids.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  check_equal(read, data);
  REQUIRE(read.mesh.mesh.vertex_ids.size() == read.mesh.mesh.vertices.size());
  CHECK(read.mesh.mesh.vertex_id_source == VertexIdSource::authored);
  CHECK_MESSAGE(validate_cluster_lod(read.mesh, indices, &error), error);

  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileSection ids{};
  const usize ids_at = find_section(file, ClusterSection::VertexIds, ids);
  ClusterFileSection words{};
  const usize words_at = find_section(file, ClusterSection::VertexIdScalars, words);
  REQUIRE(ids_at != 0);
  REQUIRE(words_at != 0);
  CHECK(ids.kind == 30);
  CHECK(words.kind == 31);
  CHECK(ids.element_size == sizeof(u32));
  CHECK(ids.element_count == geo.vertices.size());
  CHECK(words.element_count == 1);
  CHECK(std::string(cluster_section_name(ids.kind)) == "vertex_ids");
  CHECK(std::string(cluster_section_name(words.kind)) == "vertex_id_scalars");

  // A container written before the ids existed: both kinds become ones this build does not know,
  // and what comes back is the same mesh with no ids rather than a failure.
  std::string older = file;
  ClusterFileSection renamed = ids;
  renamed.kind = 31344;
  patch(older, ids_at, &renamed, sizeof(renamed));
  renamed = words;
  renamed.kind = 31345;
  patch(older, words_at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.mesh.mesh.vertex_ids.empty());
  CHECK(without.mesh.mesh.vertex_id_source == VertexIdSource::none);
  CHECK(same_bytes(without.mesh.mesh.vertices, data.mesh.mesh.vertices));

  // Ids with nothing saying what they are is refused: a name with no meaning is worse than none.
  std::string orphaned = file;
  renamed = words;
  renamed.kind = 31346;
  patch(orphaned, words_at, &renamed, sizeof(renamed));
  rehash(orphaned);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file_memory(view(orphaned), refused, &error));
  CHECK(error.find("does not say where they came from") != std::string::npos);
  CHECK(refused.mesh.mesh.clusters.empty());

  // A source this build does not know — a later derivation rule — is kept as the number it is, so
  // a caller can see it is not the id space it expects rather than being told it is none.
  std::string newer = file;
  const u32 later_rule = 3;
  patch(newer, static_cast<usize>(words.offset), &later_rule, sizeof(later_rule));
  rehash(newer);
  ClusterFileData from_newer;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(newer), from_newer, &error), error);
  CHECK(static_cast<u32>(from_newer.mesh.mesh.vertex_id_source) == 3);
  CHECK(std::string(vertex_id_source_name(from_newer.mesh.mesh.vertex_id_source)) == "unknown");
  CHECK(same_bytes(from_newer.mesh.mesh.vertex_ids, data.mesh.mesh.vertex_ids));

  // A stream that is not one id per vertex is refused by name.
  std::string short_ids = file;
  ClusterFileSection shortened = ids;
  shortened.element_count -= 1;
  patch(short_ids, ids_at, &shortened, sizeof(shortened));
  rehash(short_ids);
  CHECK_FALSE(read_cluster_file_memory(view(short_ids), refused, &error));
  CHECK(error.find("vertex ids for") != std::string::npos);

  // A mesh with no ids writes both sections — empty, and `none` — and reads back with none.
  ClusterFileData plain = data;
  plain.mesh.mesh.vertex_ids.clear();
  plain.mesh.mesh.vertex_id_source = VertexIdSource::none;
  const std::string plain_path = tmp.file("plain.clusters");
  REQUIRE_MESSAGE(write_cluster_file(plain_path, plain, &error), error);
  ClusterFileData plain_read;
  REQUIRE_MESSAGE(read_cluster_file(plain_path, plain_read, &error), error);
  CHECK(plain_read.mesh.mesh.vertex_ids.empty());
  CHECK(plain_read.mesh.mesh.vertex_id_source == VertexIdSource::none);
  std::string plain_file;
  REQUIRE(io::read_file(plain_path, plain_file) == io::Status::Ok);
  CHECK(find_section(plain_file, ClusterSection::VertexIds, ids) != 0);
  CHECK(ids.element_count == 0);
}

TEST_CASE("cluster file: an embedded image travels whole, once per distinct blob") {
  const test::TempDir tmp("cluster_file_images");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const Vector<u8> png = fake_png();
  const std::string path = tmp.file("images.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);

  // Three image slots: one named by a path, two carrying the same bytes. Both embedded slots read
  // back byte for byte with their media type, and the file holds one copy of the bytes.
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  check_equal(read, data);
  REQUIRE(read.images.size() == 3);
  CHECK(read.images[0].bytes.empty());
  CHECK(read.images[0].mime_type.empty());
  CHECK(same_bytes(read.images[1].bytes, png));
  CHECK(same_bytes(read.images[2].bytes, png));
  CHECK(read.images[1].mime_type == "image/png");
  CHECK(read.images[2].mime_type == "image/png");

  const ClusterImageSummary summary = summarize_cluster_images(data);
  CHECK(summary.count == 3);
  CHECK(summary.embedded == 2);
  CHECK(summary.distinct == 1);
  CHECK(summary.deduplicated == 1);
  CHECK(summary.bytes == png.size());
  // What a reader reports of a container is what the build that wrote it reported, which is the
  // property `engine-content info` rests on.
  const ClusterImageSummary reread = summarize_cluster_images(read);
  CHECK(reread.count == summary.count);
  CHECK(reread.embedded == summary.embedded);
  CHECK(reread.distinct == summary.distinct);
  CHECK(reread.deduplicated == summary.deduplicated);
  CHECK(reread.bytes == summary.bytes);

  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileSection payload{};
  REQUIRE(find_section(file, ClusterSection::ImageBytes, payload) != 0);
  CHECK(payload.element_size == 1);
  CHECK(payload.element_count == png.size());  // one copy, not two
  ClusterFileSection records{};
  const usize records_at = find_section(file, ClusterSection::Images, records);
  REQUIRE(records_at != 0);
  CHECK(records.element_size == sizeof(ClusterFileImage));
  CHECK(records.element_count == 3);
  // The two duplicates point at the same range, and the hash is the content hash of the bytes,
  // which is what a texture derivative in the cache will be addressed by.
  ClusterFileImage first;
  ClusterFileImage second;
  std::memcpy(&first, file.data() + records.offset + sizeof(ClusterFileImage), sizeof(first));
  std::memcpy(&second, file.data() + records.offset + 2 * sizeof(ClusterFileImage), sizeof(second));
  CHECK(first.offset == second.offset);
  CHECK(first.bytes == png.size());
  CHECK(first.hash == hash_bytes(png.data(), png.size()));

  // A container from a build that carried no image bytes: the kind becomes one this build does
  // not know, and the mesh comes back with its paths and no bytes — which is exactly the older
  // container, and exactly what it drew.
  std::string older = file;
  ClusterFileSection renamed = records;
  renamed.kind = 31343;
  patch(older, records_at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.images.empty());
  REQUIRE(without.image_paths.size() == 3);
  CHECK(without.image_paths[0] == data.image_paths[0]);
  CHECK(same_bytes(without.mesh.mesh.vertices, data.mesh.mesh.vertices));

  // A file that disagrees with itself about how many images it has is refused rather than
  // half-read: a record array shorter than the path array would silently drop a texture.
  std::string short_records = file;
  ClusterFileSection fewer = records;
  fewer.element_count = 2;
  patch(short_records, records_at, &fewer, sizeof(fewer));
  rehash(short_records);
  ClusterFileData mismatched;
  CHECK_FALSE(read_cluster_file_memory(view(short_records), mismatched, &error));
  CHECK(error.find("image records") != std::string::npos);

  // And a record whose bytes run past the payload is named as such rather than read out of it.
  std::string overrun = file;
  ClusterFileImage broken = first;
  broken.bytes = 0xffffffffu;
  patch(overrun, static_cast<usize>(records.offset) + sizeof(ClusterFileImage), &broken,
        sizeof(broken));
  rehash(overrun);
  ClusterFileData outside;
  CHECK_FALSE(read_cluster_file_memory(view(overrun), outside, &error));
  CHECK(error.find("image payload") != std::string::npos);
}

TEST_CASE("cluster file: the built-texture records round-trip, and a file without them has none") {
  const test::TempDir tmp("cluster_file_textures");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  // One record per image: the file named by path records its options and no key (its bytes are
  // not the container's), the two embedded ones a key over their bytes, and the values are the
  // records' own business — this module stores them and does not interpret them.
  data.textures.resize(3);
  data.textures[0].options = 0x96u;
  data.textures[0].roles = 17u;
  data.textures[1].key = 0x1111'2222'3333'4444ull;
  data.textures[1].source_hash = 0x5555'6666'7777'8888ull;
  data.textures[1].options = 0xa5u;
  data.textures[1].roles = 14u;
  data.textures[2] = data.textures[1];
  const std::string path = tmp.file("textures.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  REQUIRE(read.textures.size() == 3);
  for (u32 i = 0; i < 3; ++i) {
    CHECK(read.textures[i].key == data.textures[i].key);
    CHECK(read.textures[i].source_hash == data.textures[i].source_hash);
    CHECK(read.textures[i].options == data.textures[i].options);
    CHECK(read.textures[i].roles == data.textures[i].roles);
  }
  // The streaming reader's resident read carries them too: the texture upload reads them at load.
  ClusterFileReader reader;
  ClusterFileData resident;
  REQUIRE_MESSAGE(reader.open(path, &resident, &error), error);
  REQUIRE(resident.textures.size() == 3);
  CHECK(resident.textures[1].key == data.textures[1].key);
  reader.close();

  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileSection record{};
  const usize at = find_section(file, ClusterSection::Textures, record);
  REQUIRE(at != 0);
  CHECK(record.element_size == sizeof(ClusterFileTexture));
  CHECK(record.element_count == 3);

  // A file from before the section existed — the kind renamed to one this build does not know —
  // reads with no records, which draws every image through the decode.
  std::string older = file;
  ClusterFileSection renamed = record;
  renamed.kind = 4243;
  patch(older, at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.textures.empty());
  CHECK(without.image_paths.size() == 3);

  // Records that disagree with the paths about how many images there are are refused.
  data.textures.resize(2);
  const std::string short_path = tmp.file("short.clusters");
  REQUIRE_MESSAGE(write_cluster_file(short_path, data, &error), error);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file(short_path, refused, &error));
  CHECK_MESSAGE(error.find("texture records for 3 image paths") != std::string::npos, error);
}

TEST_CASE(
    "cluster file: how materials sample their images round-trips, and an older file reads "
    "the glTF defaults") {
  const test::TempDir tmp("cluster_file_sampling");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  // Material 0 tiles its base colour with a mirrored repeat across s, clamps it in t, reads it
  // nearest, and carries a transform; its normal map is the default sampler with a transform of
  // its own. Material 1 has every slot at the glTF default, which is also what a record that is
  // all zero sampler words and unit scales means.
  TextureSlotSampling slots[k_material_slots];
  slots[k_slot_base_color].sampler.wrap_s = TextureWrap::mirrored_repeat;
  slots[k_slot_base_color].sampler.wrap_t = TextureWrap::clamp_to_edge;
  slots[k_slot_base_color].sampler.mag = TextureFilter::nearest;
  slots[k_slot_base_color].sampler.mip = TextureFilter::nearest;
  slots[k_slot_base_color].transform.offset = Vec2{0.25f, -0.5f};
  slots[k_slot_base_color].transform.rotation = 0.3f;
  slots[k_slot_base_color].transform.scale = Vec2{8.0f, 4.0f};
  slots[k_slot_normal].transform.scale = Vec2{2.0f, 2.0f};
  data.material_sampling.push_back(encode_material_sampling(slots, 0.6f));
  TextureSlotSampling defaults[k_material_slots];
  data.material_sampling.push_back(encode_material_sampling(defaults, 1.0f));

  const std::string path = tmp.file("sampling.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  REQUIRE(read.material_sampling.size() == 2);
  TextureSlotSampling back[k_material_slots];
  f32 strength = 0.0f;
  decode_material_sampling(cluster_material_sampling(read, 0), back, strength);
  CHECK(strength == 0.6f);
  for (u32 s = 0; s < k_material_slots; ++s) {
    CHECK(back[s].sampler == slots[s].sampler);
    CHECK(back[s].transform == slots[s].transform);
  }
  CHECK(back[k_slot_base_color].sampler.min == TextureFilter::linear);
  CHECK_FALSE(back[k_slot_base_color].transform.identity());
  CHECK(back[k_slot_occlusion].transform.identity());
  // The default record packs to zero sampler words: zero is repeat and linear, as in glTF.
  CHECK(read.material_sampling[1].slots[k_slot_base_color].sampler == 0u);
  CHECK(pack_texture_sampler(TextureSampler{}) == 0u);
  // The resident read carries the records with the materials they describe.
  ClusterFileReader reader;
  ClusterFileData resident;
  REQUIRE_MESSAGE(reader.open(path, &resident, &error), error);
  CHECK(same_bytes(resident.material_sampling, data.material_sampling));
  reader.close();

  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileSection record{};
  const usize at = find_section(file, ClusterSection::MaterialSampling, record);
  REQUIRE(at != 0);
  CHECK(record.element_size == 128);
  CHECK(record.element_count == 2);

  // A file from before the section existed reads with no records, and every slot of every
  // material then reads as glTF says a texture with no sampler and no transform does.
  std::string older = file;
  ClusterFileSection renamed = record;
  renamed.kind = 4244;
  patch(older, at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.material_sampling.empty());
  CHECK(without.materials.size() == 2);
  decode_material_sampling(cluster_material_sampling(without, 0), back, strength);
  CHECK(strength == 1.0f);
  for (u32 s = 0; s < k_material_slots; ++s) {
    CHECK(back[s].sampler == TextureSampler{});
    CHECK(back[s].sampler.wrap_s == TextureWrap::repeat);
    CHECK(back[s].sampler.min == TextureFilter::linear);
    CHECK(back[s].transform.identity());
  }

  // Records that disagree with the materials about how many there are are refused.
  data.material_sampling.resize(1);
  const std::string short_path = tmp.file("short.clusters");
  REQUIRE_MESSAGE(write_cluster_file(short_path, data, &error), error);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file(short_path, refused, &error));
  CHECK_MESSAGE(error.find("material sampling records for 2 materials") != std::string::npos,
                error);
}

TEST_CASE("cluster file: a sampler word packs every combination and refuses what it cannot read") {
  const TextureWrap wraps[3] = {TextureWrap::repeat, TextureWrap::mirrored_repeat,
                                TextureWrap::clamp_to_edge};
  const TextureFilter filters[2] = {TextureFilter::linear, TextureFilter::nearest};
  u32 seen = 0;
  for (const TextureWrap s : wraps) {
    for (const TextureWrap t : wraps) {
      for (const TextureFilter mag : filters) {
        for (const TextureFilter min : filters) {
          for (const TextureFilter mip : filters) {
            const TextureSampler sampler{s, t, mag, min, mip};
            TextureSampler back;
            REQUIRE(unpack_texture_sampler(pack_texture_sampler(sampler), back));
            CHECK(back == sampler);
            ++seen;
          }
        }
      }
    }
  }
  CHECK(seen == 72);
  // A wrap value of 3, and a bit past the known ones, are a newer build's: refused, and the
  // output left at the default a reader falls back to.
  TextureSampler out;
  out.mag = TextureFilter::nearest;
  CHECK_FALSE(unpack_texture_sampler(3u, out));
  CHECK(out == TextureSampler{});
  CHECK_FALSE(unpack_texture_sampler(1u << 7, out));
  CHECK_FALSE(unpack_texture_sampler(3u << 2, out));
  // And the decoder gives such a slot the default sampler rather than failing the material.
  ClusterFileMaterialSampling record;
  record.slots[k_slot_emissive].sampler = 0xffu;
  record.slots[k_slot_emissive].scale[0] = 3.0f;
  TextureSlotSampling slots[k_material_slots];
  f32 strength = 0.0f;
  decode_material_sampling(record, slots, strength);
  CHECK(slots[k_slot_emissive].sampler == TextureSampler{});
  CHECK(slots[k_slot_emissive].transform.scale.x == 3.0f);
  CHECK(strength == 1.0f);
  CHECK(std::string(texture_wrap_name(TextureWrap::mirrored_repeat)) == "mirrored_repeat");
}

TEST_CASE("cluster file: a section of an unknown kind is skipped") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const std::string path = tmp.file("forward.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);

  const std::string newer = with_unknown_section(file);
  CHECK(newer.size() > file.size());
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(newer), read, &error), error);
  check_equal(read, data);
}

TEST_CASE("cluster file: the source path travels with the mesh, and its absence is not an error") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);

  // The path is a section of its own, so it is there and it is what was written.
  const std::string path = tmp.file("source.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  usize source_at = 0;
  ClusterFileSection source{};
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(source) * i;
    ClusterFileSection section;
    std::memcpy(&section, file.data() + at, sizeof(section));
    if (section.kind == static_cast<u32>(ClusterSection::SourcePath)) {
      source_at = at;
      source = section;
    }
  }
  REQUIRE(source_at != 0);
  CHECK(source.element_size == 1);
  CHECK(source.element_count == data.source_path.size() + 1);  // the NUL travels too
  CHECK(std::string(cluster_section_name(source.kind)) == "source_path");
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  CHECK(read.source_path == "content/samples/Terrain/terrain.gltf");

  // A file from a build that did not write the section: the kind becomes one this build does
  // not know, which is exactly what an older file looks like. Everything else survives and the
  // path comes back empty rather than as a failure.
  std::string older = file;
  ClusterFileSection renamed = source;
  renamed.kind = 31337;
  patch(older, source_at, &renamed, sizeof(renamed));
  rehash(older);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(older), without, &error), error);
  CHECK(without.source_path.empty());
  ClusterFileData expected = data;
  expected.source_path.clear();
  check_equal(without, expected);

  // A mesh built from bytes with no file behind them writes an empty path and reads one back.
  ClusterFileData anonymous;
  Vector<u32> anonymous_indices;
  make_fixture(anonymous, anonymous_indices);
  anonymous.source_path.clear();
  const std::string anonymous_path = tmp.file("anonymous.clusters");
  REQUIRE_MESSAGE(write_cluster_file(anonymous_path, anonymous, &error), error);
  ClusterFileData anonymous_read;
  REQUIRE_MESSAGE(read_cluster_file(anonymous_path, anonymous_read, &error), error);
  CHECK(anonymous_read.source_path.empty());
  check_equal(anonymous_read, anonymous);
}

// G201 stage 2 (flora.md, "The seat"): a tree's seat is one 12-byte record of section 42, written
// only when it has a radius, read back by the whole read and the resident one; a file without it,
// which every mesh but a tree's is, reads with none and its bytes are what they were.
TEST_CASE("cluster file: a seat round-trips, and a mesh without one writes no section") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("plain.clusters"), data, &error), error);
  data.seat = ClusterFileSeat{0.41f, 0.03f, -0.56f};
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("seat.clusters"), data, &error), error);
  std::string plain;
  std::string seated;
  REQUIRE(io::read_file(tmp.file("plain.clusters"), plain) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("seat.clusters"), seated) == io::Status::Ok);
  CHECK(seated.size() > plain.size());
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(seated), read, &error), error);
  CHECK(read.has_seat());
  CHECK(read.seat.radius_m == 0.41f);
  CHECK(read.seat.rim_y_m == 0.03f);
  CHECK(read.seat.skirt_y_m == -0.56f);
  ClusterFileData none;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(plain), none, &error), error);
  CHECK_FALSE(none.has_seat());
  CHECK(std::string(cluster_section_name(static_cast<u32>(ClusterSection::Seat))) == "seat");
  // The resident read (a paged container's tables) carries it too.
  const std::string path = tmp.file("seated.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData from_disk;
  REQUIRE_MESSAGE(read_cluster_file(path, from_disk, &error), error);
  CHECK(from_disk.seat.radius_m == 0.41f);
}

// G304 (geometry.md, "Leaf area"): a stand's drawn and canopy leaf area are one 4-byte record of
// section 59, written only when a canopy is stated, so a container without one is the bytes it was.
// Done wrongly — written for every mesh, or read under another kind — the hash or the values fail.
TEST_CASE("cluster file: a leaf area round-trips, and a mesh stating none writes no section") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  std::string error;
  const u64 before = cluster_file_hash(data);
  // A drawn area with no canopy is no statement: the record a law reads is the canopy's.
  data.leaf_area = make_leaf_area(1.5, 0.0);
  CHECK_FALSE(data.has_leaf_area());
  CHECK(cluster_file_hash(data) == before);

  data.leaf_area = make_leaf_area(3.53, 4.0);  // G237's tall fescue, drawn against its canopy
  CHECK(data.has_leaf_area());
  CHECK(data.leaf_area.drawn_centi == 353);
  CHECK(data.leaf_area.canopy_centi == 400);
  CHECK(cluster_file_hash(data) != before);
  const std::string path = tmp.file("stand.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  CHECK(read.has_leaf_area());
  CHECK(read.leaf_area.drawn_centi == 353);
  CHECK(read.leaf_area.canopy_centi == 400);
  CHECK(cluster_file_hash(read) == cluster_file_hash(data));
  CHECK(static_cast<u32>(ClusterSection::LeafArea) == 59u);
  CHECK(std::string(cluster_section_name(59u)) == "leaf_area");

  // A record that states no canopy is a file nobody's writer makes: refused, not read as none.
  std::string bytes;
  REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
  ClusterFileSection section;
  const usize record_at = find_section(bytes, ClusterSection::LeafArea, section);
  REQUIRE(record_at != 0);
  CHECK(section.element_size == 4u);
  CHECK(section.element_count == 1u);
  std::string barren = bytes;
  const ClusterFileLeafArea no_canopy{353, 0};
  patch(barren, static_cast<usize>(section.offset), &no_canopy, sizeof(no_canopy));
  rehash(barren);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file_memory(view(barren), refused, &error));
  CHECK(error.find("leaf_area") != std::string::npos);
  // Nor is a record of another size read as the first bytes of one.
  std::string halved = bytes;
  section.element_size = 2;
  section.element_count = 2;
  patch(halved, record_at, &section, sizeof(section));
  rehash(halved);
  CHECK_FALSE(read_cluster_file_memory(view(halved), refused, &error));
  CHECK(error.find("leaf_area") != std::string::npos);
}

// The rounding and the ends of `make_leaf_area`: hundredths to the nearest, an index past the u16
// held rather than wrapped, and what is not a number or not above zero is no record.
TEST_CASE("cluster file: a leaf area is held to its u16 and never wraps") {
  CHECK(make_leaf_area(0.186, 4.0).drawn_centi == 19);
  CHECK(make_leaf_area(0.0, 4.0).drawn_centi == 0);
  CHECK(make_leaf_area(0.0, 4.0).canopy_centi == 400);
  CHECK(make_leaf_area(1e9, 1e9).drawn_centi == 65500);
  CHECK(make_leaf_area(1e9, 1e9).canopy_centi == 65500);
  CHECK(make_leaf_area(2.0, -1.0).canopy_centi == 0);
  CHECK(make_leaf_area(2.0, -1.0).drawn_centi == 0);
  const f64 nan = std::numeric_limits<f64>::quiet_NaN();
  CHECK(make_leaf_area(nan, 4.0).drawn_centi == 0);
  CHECK(make_leaf_area(2.0, nan).canopy_centi == 0);
}

// C62 (geometry.md, "Content classes"): section 54 keeps the classes module's record as bytes,
// written only when there is one, so an unclassified container is the bytes it was; 53 is the
// door leaves' (S91).
TEST_CASE("cluster file: content classes are section 54, written only when classified") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  std::string error;
  const u64 before = cluster_file_hash(data);
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("plain.clusters"), data, &error), error);
  std::string plain;
  REQUIRE(io::read_file(tmp.file("plain.clusters"), plain) == io::Status::Ok);
  ClusterFileData none;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(plain), none, &error), error);
  CHECK(none.content_classes.empty());
  CHECK(cluster_file_hash(none) == before);

  // The bytes are opaque here: any record round-trips as it was given.
  for (u8 b : {u8{24}, u8{0}, u8{0}, u8{0}, u8{'e'}, u8{'n'}, u8{'g'}})
    data.content_classes.push_back(b);
  CHECK(cluster_file_hash(data) != before);
  const std::string path = tmp.file("classed.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string classed;
  REQUIRE(io::read_file(path, classed) == io::Status::Ok);
  CHECK(classed.size() > plain.size());
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  REQUIRE(read.content_classes.size() == data.content_classes.size());
  for (u32 i = 0; i < read.content_classes.size(); ++i)
    CHECK(read.content_classes[i] == data.content_classes[i]);
  CHECK(std::string(cluster_section_name(static_cast<u32>(ClusterSection::ContentClasses))) ==
        "content_classes");
  CHECK(static_cast<u32>(ClusterSection::ContentClasses) == 54u);  // 53 is the door leaves' (S91)
}

// A43 (geometry.md, "Perches"): a mesh's perches are 32-byte records of section 43, written only
// when it declares one, read back by the whole read and the resident one; a perch with no size or
// an `up` that is not unit is refused.
TEST_CASE(
    "cluster file: perches round-trip, a mesh without one writes no section, a bad one is "
    "refused") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("plain.clusters"), data, &error), error);
  ClusterFilePerch perch;
  perch.position = Vec3{0.1f, 1.2f, -0.3f};
  perch.up = Vec3{0.0f, 1.0f, 0.0f};
  perch.size_m = 0.04f;
  data.perches.push_back(perch);
  perch.position = Vec3{-0.4f, 0.9f, 0.0f};
  perch.up = Vec3{0.6f, 0.8f, 0.0f};
  perch.size_m = 0.02f;
  data.perches.push_back(perch);
  const std::string path = tmp.file("perches.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string plain;
  std::string perched;
  REQUIRE(io::read_file(tmp.file("plain.clusters"), plain) == io::Status::Ok);
  REQUIRE(io::read_file(path, perched) == io::Status::Ok);
  CHECK(perched.size() >= plain.size() + 64);  // the two records, at least
  ClusterFileData none;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(plain), none, &error), error);
  CHECK(none.perches.empty());
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  REQUIRE(read.perches.size() == 2u);
  CHECK(read.perches[0].position == Vec3{0.1f, 1.2f, -0.3f});
  CHECK(read.perches[1].up == Vec3{0.6f, 0.8f, 0.0f});
  CHECK(read.perches[1].size_m == 0.02f);
  CHECK(std::string(cluster_section_name(static_cast<u32>(ClusterSection::Perches))) == "perches");
  data.perches[1].up = Vec3{0.0f, 2.0f, 0.0f};
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("bad.clusters"), data, &error), error);
  std::string bad;
  REQUIRE(io::read_file(tmp.file("bad.clusters"), bad) == io::Status::Ok);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file_memory(view(bad), refused, &error));
  CHECK(error.find("perches") != std::string::npos);
}

// S91 (geometry.md, "Doors"): a mesh's leaves on hinges are 48-byte records of section 53, written
// only when it declares one; a leaf with no size, a swing that is not perpendicular to its shut
// direction, or an angle past 180 degrees is refused.
TEST_CASE(
    "cluster file: doors round-trip, a mesh without one writes no section, a bad one is "
    "refused") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("plain.clusters"), data, &error), error);
  ClusterFileDoor door;
  door.pivot = Vec3{1.25f, 0.05f, -2.5f};
  door.shut_x = 0.0f;
  door.shut_z = 1.0f;
  door.swing_x = -1.0f;
  door.swing_z = 0.0f;
  door.width_m = 0.73f;
  door.height_m = 1.82f;
  door.thickness_m = 0.055f;
  door.opening = 3;
  door.open_deg = 90;
  door.flags = k_door_flag_door;
  data.doors.push_back(door);
  door.shut_x = 0.6f;
  door.shut_z = 0.8f;
  door.swing_x = 0.8f;
  door.swing_z = -0.6f;
  door.opening = 5;
  door.open_deg = 0;
  door.flags = k_door_flag_paired;
  data.doors.push_back(door);
  const std::string path = tmp.file("doors.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string plain;
  std::string doored;
  REQUIRE(io::read_file(tmp.file("plain.clusters"), plain) == io::Status::Ok);
  REQUIRE(io::read_file(path, doored) == io::Status::Ok);
  CHECK(doored.size() >= plain.size() + 96);  // the two records, at least
  ClusterFileData none;
  REQUIRE_MESSAGE(read_cluster_file_memory(view(plain), none, &error), error);
  CHECK(none.doors.empty());
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  REQUIRE(read.doors.size() == 2u);
  CHECK(read.doors[0].pivot == Vec3{1.25f, 0.05f, -2.5f});
  CHECK(read.doors[0].swing_x == -1.0f);
  CHECK(read.doors[0].opening == 3u);
  CHECK(read.doors[0].open_deg == 90);
  CHECK(read.doors[0].flags == k_door_flag_door);
  CHECK(read.doors[1].shut_z == 0.8f);
  CHECK(read.doors[1].flags == k_door_flag_paired);
  CHECK(std::string(cluster_section_name(static_cast<u32>(ClusterSection::Doors))) == "doors");
  data.doors[1].swing_x = 0.6f;  // along its shut direction: not a hinge
  data.doors[1].swing_z = 0.8f;
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("bad.clusters"), data, &error), error);
  std::string bad;
  REQUIRE(io::read_file(tmp.file("bad.clusters"), bad) == io::Status::Ok);
  ClusterFileData refused;
  CHECK_FALSE(read_cluster_file_memory(view(bad), refused, &error));
  CHECK(error.find("doors") != std::string::npos);
  data.doors[1].swing_x = 0.8f;
  data.doors[1].swing_z = -0.6f;
  data.doors[1].open_deg = 181;
  REQUIRE_MESSAGE(write_cluster_file(tmp.file("bad-angle.clusters"), data, &error), error);
  REQUIRE(io::read_file(tmp.file("bad-angle.clusters"), bad) == io::Status::Ok);
  CHECK_FALSE(read_cluster_file_memory(view(bad), refused, &error));
}

// S91 (geometry.md, "Doors"): a host builds a box from a leaf's sizes and tries its arc every
// degree out to 17 m from the hinge, so a size that is not finite, or past `k_door_max_size_m`,
// is refused; one at the ceiling reads.
TEST_CASE("cluster file: a door whose size is not finite or past the ceiling is refused") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  ClusterFileDoor door;
  door.shut_x = 1.0f;
  door.swing_z = 1.0f;
  door.width_m = 0.9f;
  door.height_m = 2.0f;
  door.thickness_m = 0.05f;
  door.flags = k_door_flag_door;
  const f32 inf = std::numeric_limits<f32>::infinity();
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  const f32 bad_sizes[] = {inf, 1e30f, k_door_max_size_m * 1.001f, 13.0f, nan};
  std::string error;
  for (u32 field = 0; field < 3; ++field) {
    for (const f32 size : bad_sizes) {
      CAPTURE(field);
      CAPTURE(size);
      ClusterFileDoor d = door;
      (field == 0 ? d.width_m : field == 1 ? d.height_m : d.thickness_m) = size;
      data.doors.clear();
      data.doors.push_back(d);
      const std::string path = tmp.file("big.clusters");
      REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
      std::string bytes;
      REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
      ClusterFileData refused;
      error.clear();
      CHECK_FALSE(read_cluster_file_memory(view(bytes), refused, &error));
      CHECK(error.find("doors") != std::string::npos);
    }
  }
  door.width_m = door.height_m = door.thickness_m = k_door_max_size_m;
  data.doors.clear();
  data.doors.push_back(door);
  const std::string path = tmp.file("ceiling.clusters");
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  CHECK(read.doors.size() == 1u);
}

// S91 (geometry.md, "Doors"): a host stands a door's hinge at the pivot placed by the mesh's
// instance, so a pivot far outside the mesh is a door in another tile or past the world's grid;
// and a host makes a body a record, so the count has a ceiling of its own. A pivot outside the
// mesh's bounds grown by `k_door_max_size_m` is refused, as is a section of more than
// `k_door_max_records`; one at the ceiling, and a pivot at the grown bounds' edge, read.
TEST_CASE("cluster file: a door whose pivot is off its mesh, or one record too many, is refused") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  ClusterFileDoor door;
  door.shut_x = 1.0f;
  door.swing_z = 1.0f;
  door.width_m = 0.9f;
  door.height_m = 2.0f;
  door.thickness_m = 0.05f;
  door.flags = k_door_flag_door;
  std::string error;
  const auto reads = [&](const char* name) {
    const std::string path = tmp.file(name);
    REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
    std::string bytes;
    REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
    ClusterFileData back;
    error.clear();
    const bool ok = read_cluster_file_memory(view(bytes), back, &error);
    if (!ok) CHECK(error.find("doors") != std::string::npos);
    return ok;
  };
  const Vec3 far_pivots[] = {Vec3{1e7f, 0.0f, 0.0f}, Vec3{0.0f, -1e7f, 0.0f},
                             Vec3{0.0f, 0.0f, 1e7f}};
  for (const Vec3& pivot : far_pivots) {
    CAPTURE(pivot.x);
    CAPTURE(pivot.y);
    CAPTURE(pivot.z);
    ClusterFileDoor d = door;
    d.pivot = pivot;
    data.doors.clear();
    data.doors.push_back(d);
    CHECK_FALSE(reads("far.clusters"));
  }
  // Just inside the grown bounds, beyond the low side of the grid the reader takes the mesh's.
  data.doors.clear();
  REQUIRE(reads("plain.clusters"));
  ClusterFileData plain;
  REQUIRE_MESSAGE(read_cluster_file(tmp.file("plain.clusters"), plain, &error), error);
  const Vec3 lo = plain.mesh.mesh.quant_origin;
  ClusterFileDoor edge = door;
  edge.pivot = Vec3{lo.x - (k_door_max_size_m - 0.5f), lo.y, lo.z};
  data.doors.clear();
  data.doors.push_back(edge);
  CHECK(reads("edge.clusters"));
  // At the grown box's faces on every axis, both sides: half a metre outside refused, half a metre
  // inside read, so a bound looser than the grid's (10^6 m), or one missing its margin on the far
  // side, fails here.
  const f32 extent = 65535.0f * plain.mesh.mesh.quant_scale;
  for (u32 axis = 0; axis < 3; ++axis) {
    const f32 low = axis == 0 ? lo.x : axis == 1 ? lo.y : lo.z;
    const f32 tries[][2] = {{low - (k_door_max_size_m + 0.5f), 0.0f},
                            {low + extent + (k_door_max_size_m + 0.5f), 0.0f},
                            {low - (k_door_max_size_m - 0.5f), 1.0f},
                            {low + extent + (k_door_max_size_m - 0.5f), 1.0f}};
    for (const auto& t : tries) {
      CAPTURE(axis);
      CAPTURE(t[0]);
      ClusterFileDoor d = door;
      d.pivot = lo;
      (axis == 0 ? d.pivot.x : axis == 1 ? d.pivot.y : d.pivot.z) = t[0];
      data.doors.clear();
      data.doors.push_back(d);
      CHECK(reads("face.clusters") == (t[1] != 0.0f));
    }
  }
  data.doors.clear();
  for (u32 i = 0; i < k_door_max_records; ++i)
    data.doors.push_back(door);
  CHECK(reads("ceiling.clusters"));
  data.doors.push_back(door);
  CHECK_FALSE(reads("over.clusters"));
}

// S91 (geometry.md, "Doors"; fuzzing-design.md, `.clusters`): a door's pivot is bounded by the
// mesh's grid box, which is built from the file's own `quant_origin` and `quant_scale`, so the grid
// is held first, door or none: an origin or a scale that is not finite, a negative scale, or a box
// whose far corner is past the float range is refused for the file. Until 2026-11-21 nothing held
// it, and under an infinite scale a hinge 10^7 m from its house read.
TEST_CASE("cluster file: a grid that is not finite or has a negative scale is refused") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  REQUIRE_FALSE(data.mesh.mesh.quantized.empty());
  const Vec3 origin = data.mesh.mesh.quant_origin;
  const f32 scale = data.mesh.mesh.quant_scale;
  const f32 inf = std::numeric_limits<f32>::infinity();
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  std::string error;
  const auto reads = [&](const char* name) {
    const std::string path = tmp.file(name);
    REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
    std::string bytes;
    REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
    ClusterFileData back;
    error.clear();
    const bool ok = read_cluster_file_memory(view(bytes), back, &error);
    if (!ok) CHECK(error.find("grid") != std::string::npos);
    return ok;
  };
  ClusterFileDoor door;
  door.shut_x = 1.0f;
  door.swing_z = 1.0f;
  door.width_m = 0.9f;
  door.height_m = 2.0f;
  door.thickness_m = 0.05f;
  door.flags = k_door_flag_door;
  door.pivot = Vec3{1e7f, 0.0f, 0.0f};
  data.mesh.mesh.quant_scale = inf;
  data.doors.push_back(door);
  CHECK_FALSE(reads("far_door.clusters"));
  data.doors.clear();
  struct Grid {
    Vec3 origin;
    f32 scale;
  };
  const Grid bad[] = {
      {origin, inf},
      {origin, -scale},
      {origin, nan},
      {origin, 1e35f},  // 65535 steps of it are past the float range
      {Vec3{inf, origin.y, origin.z}, scale},
      {Vec3{origin.x, nan, origin.z}, scale},
      {Vec3{origin.x, origin.y, -inf}, scale},
  };
  for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    CAPTURE(i);
    data.mesh.mesh.quant_origin = bad[i].origin;
    data.mesh.mesh.quant_scale = bad[i].scale;
    CHECK_FALSE(reads("bad_grid.clusters"));
  }
  data.mesh.mesh.quant_origin = origin;
  data.mesh.mesh.quant_scale = scale;
  CHECK(reads("good_grid.clusters"));
}

// S91 (geometry.md, "Doors"; fuzzing-design.md, `.clusters`): a file that declares doors holds its
// grid within `k_door_max_reach_m` of the mesh's origin on every axis, at both corners, since past
// 2^17 m a float cannot place a hinge to a centimetre. Until 2026-11-21 a finite huge grid read, so
// under a scale of 200 (a box of 1.3e7 m) a hinge 10^7 m from its house read. A file with no door
// is untouched.
TEST_CASE("cluster file: a grid past a hinge's reach is refused for a file with doors") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  REQUIRE_FALSE(data.mesh.mesh.quantized.empty());
  std::string error;
  const auto reads = [&](const char* name) {
    const std::string path = tmp.file(name);
    REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
    std::string bytes;
    REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
    ClusterFileData back;
    error.clear();
    const bool ok = read_cluster_file_memory(view(bytes), back, &error);
    if (!ok) CHECK(error.find("grid") != std::string::npos);
    return ok;
  };
  ClusterFileDoor door;
  door.shut_x = 1.0f;
  door.swing_z = 1.0f;
  door.width_m = 0.9f;
  door.height_m = 2.0f;
  door.thickness_m = 0.05f;
  door.flags = k_door_flag_door;
  door.pivot = Vec3{1e7f, 0.0f, 0.0f};
  data.doors.push_back(door);
  data.mesh.mesh.quant_origin = Vec3{0.0f, 0.0f, 0.0f};
  data.mesh.mesh.quant_scale = 200.0f;
  CHECK_FALSE(reads("far_door.clusters"));
  // Just inside the ceiling, a door on its far side reads; just past it, either corner, it does
  // not.
  const f32 inside = 131000.0f / 65535.0f;
  data.doors[0].pivot = Vec3{130000.0f, 1.0f, 0.0f};
  data.mesh.mesh.quant_scale = inside;
  CHECK(reads("reach_inside.clusters"));
  data.mesh.mesh.quant_scale = 131200.0f / 65535.0f;
  CHECK_FALSE(reads("reach_far_corner.clusters"));
  data.doors[0].pivot = Vec3{-130000.0f, 1.0f, 0.0f};
  data.mesh.mesh.quant_scale = 1.0f;
  data.mesh.mesh.quant_origin = Vec3{-131100.0f, 0.0f, 0.0f};
  CHECK_FALSE(reads("reach_near_corner.clusters"));
  for (u32 axis = 1; axis < 3; ++axis) {
    CAPTURE(axis);
    // The pivot on the box, which only the reach refuses.
    data.doors[0].pivot = axis == 1 ? Vec3{1.0f, -100000.0f, 1.0f} : Vec3{1.0f, 1.0f, -100000.0f};
    data.mesh.mesh.quant_origin =
        axis == 1 ? Vec3{0.0f, -131100.0f, 0.0f} : Vec3{0.0f, 0.0f, -131100.0f};
    CHECK_FALSE(reads("reach_axis.clusters"));
  }
  // The same grid with no door reads: the ceiling is a door's, not a mesh's.
  data.doors.clear();
  data.mesh.mesh.quant_origin = Vec3{0.0f, 0.0f, 0.0f};
  data.mesh.mesh.quant_scale = 200.0f;
  CHECK(reads("far_no_door.clusters"));
}

TEST_CASE("cluster file: the source identity reads back without decoding the mesh") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const std::string path = tmp.file("identity.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);

  // Two u64 in one section, the source hash first and the build key second.
  std::string file;
  REQUIRE(io::read_file(path, file) == io::Status::Ok);
  ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  usize identity_at = 0;
  ClusterFileSection identity{};
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(identity) * i;
    ClusterFileSection section;
    std::memcpy(&section, file.data() + at, sizeof(section));
    if (section.kind == static_cast<u32>(ClusterSection::SourceHash)) {
      identity_at = at;
      identity = section;
    }
  }
  REQUIRE(identity_at != 0);
  CHECK(identity.element_size == 8);
  CHECK(identity.element_count == 2);
  CHECK(std::string(cluster_section_name(identity.kind)) == "source_hash");

  // The cheap reader agrees with the full one and costs no mesh.
  u64 source_hash = 0;
  u64 build_key = 0;
  REQUIRE_MESSAGE(read_cluster_file_identity(path, source_hash, build_key, &error), error);
  CHECK(source_hash == data.source_hash);
  CHECK(build_key == data.build_key);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(path, read, &error), error);
  CHECK(read.source_hash == source_hash);
  CHECK(read.build_key == build_key);

  // A file from before the section existed: the kind becomes one this build does not know, and
  // the identity reads as zero rather than as a failure, which is what makes a build rebuild it.
  std::string older = file;
  ClusterFileSection renamed = identity;
  renamed.kind = 31338;
  patch(older, identity_at, &renamed, sizeof(renamed));
  rehash(older);
  const std::string older_path = tmp.file("older.clusters");
  REQUIRE(io::write_file(older_path, older) == io::Status::Ok);
  REQUIRE_MESSAGE(read_cluster_file_identity(older_path, source_hash, build_key, &error), error);
  CHECK(source_hash == 0);
  CHECK(build_key == 0);
  ClusterFileData without;
  REQUIRE_MESSAGE(read_cluster_file(older_path, without, &error), error);
  CHECK(without.source_hash == 0);
  CHECK(without.build_key == 0);
  ClusterFileData expected = data;
  expected.source_hash = 0;
  expected.build_key = 0;
  check_equal(without, expected);

  // A file that is not a container, and one that is not there, are failures with zeros left.
  CHECK_FALSE(read_cluster_file_identity(tmp.file("missing.clusters"), source_hash, build_key));
  CHECK(source_hash == 0);
  std::string corrupt = file;
  corrupt[0] = 'X';
  const std::string corrupt_path = tmp.file("corrupt.clusters");
  REQUIRE(io::write_file(corrupt_path, corrupt) == io::Status::Ok);
  std::string message;
  CHECK_FALSE(read_cluster_file_identity(corrupt_path, source_hash, build_key, &message));
  CHECK_MESSAGE(message.find("magic") != std::string::npos, message);
}

TEST_CASE("cluster file: the cache key answers to everything that went into the build") {
  const ClusterLodOptions options;
  constexpr u32 k_page_bytes = 128 * 1024;
  const u64 key = cluster_cache_key(0x1234'5678'9abc'def0ull, options, true, k_page_bytes);
  CHECK(key != 0);
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, options, true, k_page_bytes) ==
        key);  // deterministic

  // Every input moves it: a different source, either per-cluster limit, the cone and ray
  // tracing switches, and welding.
  CHECK(cluster_cache_key(0x1234'5678'9abc'def1ull, options, true, k_page_bytes) != key);
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, options, false, k_page_bytes) != key);
  ClusterLodOptions other = options;
  other.max_triangles = options.max_triangles - 1;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.max_vertices = options.max_vertices - 1;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.normal_cones = !options.normal_cones;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.ray_tracing = !options.ray_tracing;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  // The attribute metric and the seam rules, because they decide which triangles survive: a
  // container built with one set of them is not the answer to a question that asked for another.
  other = options;
  other.normal_weight = options.normal_weight + 0.25f;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.uv_weight = 0.0f;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.uv_seams = SeamRule::none;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.uv_seams = SeamRule::lock;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.normal_seams = SeamRule::protect;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.skin_seams = SeamRule::none;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.morph_seams = SeamRule::none;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  other = options;
  other.id_seams = SeamRule::none;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  // A heightfield's `up` holds its levels to the ground, so a terrain built with it is not the
  // answer to a question asked without it (geometry.md, "Heightfield levels never fold"), and
  // the count-only build is a third mesh again. Unset, it leaves the key what it was.
  other = options;
  other.refuse_folds = false;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) == key);
  other = options;
  other.up = Vec3{0.0f, 1.0f, 0.0f};
  const u64 held = cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes);
  CHECK(held != key);
  other.refuse_folds = false;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != held);
  // One level (W226) is another mesh; unset, the key is the one it was, for an import's options
  // too.
  other = options;
  other.finest_only = false;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) == key);
  other.finest_only = true;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  const ClusterLodOptions imported = imported_lod_options(options);
  ClusterLodOptions imported_finest = imported;
  imported_finest.finest_only = true;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, imported_finest, true, k_page_bytes) !=
        cluster_cache_key(0x1234'5678'9abc'def0ull, imported, true, k_page_bytes));
  // Holding the borders an import's parts share (G346) is another mesh, and off until the caller
  // asks for it; unset, the key is the one it was, an import's too.
  other = options;
  other.part_borders = true;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) != key);
  CHECK(!imported.part_borders);
  const ClusterLodOptions imported_held = imported_lod_options(other);
  CHECK(imported_held.part_borders);
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, imported_held, true, k_page_bytes) !=
        cluster_cache_key(0x1234'5678'9abc'def0ull, imported, true, k_page_bytes));
  // So is holding an import's closed parts to their groups' boxes (G351), off until the caller
  // asks, alone and beside the borders; and with no loose-island rule there is nothing for it to
  // bound, so the key does not take it.
  other = options;
  other.bound_closed_parts = true;
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, other, true, k_page_bytes) == key);
  CHECK(!imported.bound_closed_parts);
  const ClusterLodOptions imported_bound = imported_lod_options(other);
  CHECK(imported_bound.bound_closed_parts);
  const u64 bound = cluster_cache_key(0x1234'5678'9abc'def0ull, imported_bound, true, k_page_bytes);
  CHECK(bound != cluster_cache_key(0x1234'5678'9abc'def0ull, imported, true, k_page_bytes));
  CHECK(bound != cluster_cache_key(0x1234'5678'9abc'def0ull, imported_held, true, k_page_bytes));
  other.part_borders = true;
  const u64 both =
      cluster_cache_key(0x1234'5678'9abc'def0ull, imported_lod_options(other), true, k_page_bytes);
  CHECK(both != bound);
  CHECK(both != cluster_cache_key(0x1234'5678'9abc'def0ull, imported_held, true, k_page_bytes));
  // And the page target, because paging renumbers the clusters: two page sizes are two
  // containers, and "no pages" is a third.
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, options, true, k_page_bytes / 2) != key);
  CHECK(cluster_cache_key(0x1234'5678'9abc'def0ull, options, true, 0) != key);

  // The path is the root, "clusters", and sixteen lower-case hex digits of the key.
  CHECK(cluster_cache_path("D:/repo/ddc", 0x0123456789abcdefull) ==
        "D:/repo/ddc/clusters/0123456789abcdef.clusters");
  CHECK(cluster_cache_path("ddc", 0) == "ddc/clusters/0000000000000000.clusters");
  CHECK(cluster_cache_path("ddc", ~u64{0}) == "ddc/clusters/ffffffffffffffff.clusters");
}

TEST_CASE("cluster file: the derived-data root is the directory above that holds AGENTS.md") {
  const test::TempDir tmp("engine_cluster_file");
  const std::string deep = tmp.file("build/msvc-debug/bin");
  std::filesystem::create_directories(std::filesystem::path(deep));
  CHECK(find_ddc_root(deep).empty());  // nothing above it says this is a repository

  REQUIRE(io::write_file(tmp.file("AGENTS.md"), "# marker\n") == io::Status::Ok);
  CHECK(find_ddc_root(deep) == tmp.file("ddc"));
  CHECK(find_ddc_root(tmp.path()) == tmp.file("ddc"));  // the root itself counts
}

TEST_CASE("cluster file: broken files fail with distinct messages and an empty result") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const std::string path = tmp.file("broken.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string good;
  REQUIRE(io::read_file(path, good) == io::Status::Ok);

  Vector<std::string> messages;
  auto refuses = [&](const std::string& file, const char* what) {
    ClusterFileData read;
    std::string message;
    CHECK_FALSE(read_cluster_file_memory(view(file), read, &message));
    CHECK_MESSAGE(message.find(what) != std::string::npos, message);
    CHECK(read.mesh.mesh.clusters.empty());
    CHECK(read.mesh.mesh.vertices.empty());
    CHECK(read.materials.empty());
    CHECK(read.cluster_material.empty());
    CHECK(read.image_paths.empty());
    CHECK(read.source_path.empty());
    messages.push_back(message);
  };

  refuses(good.substr(0, good.size() / 2), "truncated");
  refuses(std::string(), "truncated");

  std::string bad_magic = good;
  bad_magic[0] = 'X';
  refuses(bad_magic, "magic");

  std::string bad_version = good;
  const u32 version = k_cluster_file_version + 1;
  patch(bad_version, 4, &version, sizeof(version));
  refuses(bad_version, "version");

  // The first section's payload is moved past the end. The table is covered by the content
  // hash, so this also pins the order of the checks: structure is reported before integrity.
  std::string past_end = good;
  ClusterFileHeader header;
  std::memcpy(&header, good.data(), sizeof(header));
  ClusterFileSection section;
  std::memcpy(&section, good.data() + sizeof(header), sizeof(section));
  section.offset = header.total_bytes - 16;
  patch(past_end, sizeof(header), &section, sizeof(section));
  refuses(past_end, "past the end");

  std::string corrupt = good;
  corrupt[corrupt.size() - 1] = static_cast<char>(corrupt[corrupt.size() - 1] ^ 0x5a);
  refuses(corrupt, "hash mismatch");

  // A required section renamed to an unknown kind is missing, not silently empty.
  std::string no_scalars = good;
  ClusterFileSection scalars;
  usize scalars_at = 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(scalars) * i;
    std::memcpy(&scalars, good.data() + at, sizeof(scalars));
    if (scalars.kind == static_cast<u32>(ClusterSection::Scalars)) scalars_at = at;
  }
  REQUIRE(scalars_at != 0);
  std::memcpy(&scalars, good.data() + scalars_at, sizeof(scalars));
  scalars.kind = 7777;
  patch(no_scalars, scalars_at, &scalars, sizeof(scalars));
  rehash(no_scalars);
  refuses(no_scalars, "has no scalars");

  // Every failure says something different, which is the point of reporting them separately.
  for (u32 i = 0; i < messages.size(); ++i) {
    for (u32 j = i + 1; j < messages.size(); ++j) {
      if (i == 0 && j == 1) continue;  // both truncations, the same sentence with other numbers
      CHECK_MESSAGE(messages[i] != messages[j], messages[i]);
    }
  }
}

TEST_CASE("cluster file: a missing file and an unwritable directory report the reason") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData read;
  std::string error;
  CHECK_FALSE(read_cluster_file(tmp.file("nothing.clusters"), read, &error));
  CHECK(error.find("cannot read") != std::string::npos);
  CHECK(read.mesh.mesh.clusters.empty());

  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  error.clear();
  CHECK_FALSE(write_cluster_file(tmp.file("no/such/dir/out.clusters"), data, &error));
  CHECK(error.find("cannot write") != std::string::npos);
}

// **A cache entry written again while someone holds it** (roadmap F33; io.md, "Writing a file"):
// a second copy of a test, or a scanner reading the file just written, holds it as MSVC's runtime
// opens a file (an `ifstream` shares reading and writing, never deletion), and on Windows the
// rename over it is refused. The container there is the same bytes, so the write succeeds, leaves
// it and leaves no temporary. Through `write_file_atomic` it failed after its retries.
TEST_CASE("cluster file: a write over a held file of the same bytes succeeds and leaves no temp") {
  const test::TempDir tmp("engine_cluster_file");
  ClusterFileData data;
  Vector<u32> indices;
  make_fixture(data, indices);
  const std::string path = tmp.file("held.clusters");
  std::string error;
  REQUIRE_MESSAGE(write_cluster_file(path, data, &error), error);
  std::string first;
  REQUIRE(io::read_file(path, first) == io::Status::Ok);
  {
    std::ifstream holder(path, std::ios::binary);
    REQUIRE(holder.is_open());
    error.clear();
    CHECK_MESSAGE(write_cluster_file(path, data, &error), error);
  }
  std::string after;
  REQUIRE(io::read_file(path, after) == io::Status::Ok);
  CHECK(after == first);
  Vector<io::DirEntry> entries;
  REQUIRE(io::list_directory(tmp.path(), entries) == io::Status::Ok);
  REQUIRE(entries.size() == 1);
  CHECK(entries[0].name == "held.clusters");
}
