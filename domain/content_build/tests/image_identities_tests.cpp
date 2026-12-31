// One hash per source image per load, and a material pack's from its index (image_identities.h;
// content_build.md, "One hash per image, and a pack's from its manifest"; roadmap W75), and one per
// run of a manifest's meshes (G368).
#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/assets/mesh_generator.h>
#include <domain/content_build/content_build.h>
#include <domain/content_build/generator_hosts.h>
#include <domain/content_build/image_identities.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/materials/materials.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <atomic>
#include <span>
#include <string>
#include <utility>

using namespace engine;

namespace {

bool write(const std::string& path, const std::string& text) {
  return io::write_file(path, text) == io::Status::Ok;
}

// A pack of one role whose five maps are the test's own files, in the scratch folder `where`.
bool make_pack(const test::TempDir& tmp, materials::Pack& out, const std::string& where = "pack") {
  if (io::make_directories(tmp.file(where + "/bark")) != io::Status::Ok) return false;
  const char* maps[] = {"base_color", "normal", "roughness", "metallic", "height"};
  std::string text =
      R"({"format":"engine.materials.pack/1","name":"t","version":"1","roles":{"palm/bark":)"
      R"({"tile_m":0.5,"normal_convention":"opengl","maps":{)";
  for (u32 i = 0; i < 5; ++i) {
    if (!write(tmp.file(where + "/bark/" + maps[i] + ".png"), std::string("bytes of ") + maps[i]))
      return false;
    text += std::string(i > 0 ? "," : "") + "\"" + maps[i] + "\":{\"file\":\"bark/" + maps[i] +
            ".png\"}";
  }
  text += "}}}}";
  std::string error;
  return materials::parse_pack(text, tmp.file(where), out, error);
}

}  // namespace

TEST_CASE("image identities: a file is read and hashed once however often it is asked for") {
  const test::TempDir tmp("image_identities_once");
  REQUIRE(tmp.ok());
  const std::string file = tmp.file("leaf.png");
  REQUIRE(write(file, "leaf bytes"));
  content_build::ImageIdentities identities("", nullptr);
  u64 hash = 0;
  u64 size = 0;
  std::string error;
  for (u32 i = 0; i < 3; ++i) {
    REQUIRE_MESSAGE(identities.identify(file, hash, size, error), error);
    CHECK(hash == hash_bytes("leaf bytes", 10));
    CHECK(size == 10);
  }
  const content_build::ImageIdentities::Counts counts = identities.counts();
  CHECK(counts.reads == 1);
  CHECK(counts.hashed == 1);
  CHECK(counts.repeats == 2);
  CHECK(counts.from_index == 0);
  // A file that is not there is an answer too, said once.
  CHECK_FALSE(identities.identify(tmp.file("missing.png"), hash, size, error));
  CHECK_FALSE(error.empty());
}

TEST_CASE("image identities: a pack's files are answered from its index without a read") {
  const test::TempDir tmp("image_identities_pack");
  REQUIRE(tmp.ok());
  materials::Pack pack;
  REQUIRE(make_pack(tmp, pack));
  const std::string ddc = tmp.file("ddc");
  const std::string base = materials::image_file(pack.roles[0].set.base_color, "", pack.root);
  u64 first = 0;
  u64 size = 0;
  std::string error;
  {
    content_build::ImageIdentities identities(ddc, &pack);
    REQUIRE_MESSAGE(identities.identify(base, first, size, error), error);
    CHECK(identities.counts().reads == 1);
    identities.save();
  }
  CHECK(io::exists(content_build::pack_index_path(ddc, pack.hash)));
  {
    // The next load: the same pack, the same answer, no read.
    content_build::ImageIdentities identities(ddc, &pack);
    u64 again = 0;
    REQUIRE_MESSAGE(identities.identify(base, again, size, error), error);
    CHECK(again == first);
    const content_build::ImageIdentities::Counts counts = identities.counts();
    CHECK(counts.reads == 0);
    CHECK(counts.from_index == 1);
    // A file the pack does not name is not the index's to answer: it is read.
    REQUIRE(write(tmp.file("other.png"), "other"));
    REQUIRE(identities.identify(tmp.file("other.png"), again, size, error));
    CHECK(identities.counts().reads == 1);
  }
  {
    // Another pack (its text differs, so its hash does): its own index, which knows nothing yet.
    materials::Pack moved = pack;
    moved.hash ^= 1u;
    content_build::ImageIdentities identities(ddc, &moved);
    u64 again = 0;
    REQUIRE(identities.identify(base, again, size, error));
    CHECK(identities.counts().reads == 1);
  }
  {
    // A pack file edited in place without its manifest: the index still answers what it holds —
    // that is the pack's contract — and the one reader that reads the bytes (a build) says so and
    // takes the bytes' hash from then on.
    REQUIRE(write(base, "repainted"));
    content_build::ImageIdentities identities(ddc, &pack);
    u64 indexed = 0;
    REQUIRE(identities.identify(base, indexed, size, error));
    CHECK(indexed == first);
    std::string bytes;
    u64 read_hash = 0;
    REQUIRE(identities.read(base, bytes, read_hash, error));
    CHECK(bytes == "repainted");
    CHECK(read_hash == hash_bytes("repainted", 9));
    CHECK(identities.counts().pack_changed == 1);
    u64 now = 0;
    REQUIRE(identities.identify(base, now, size, error));
    CHECK(now == read_hash);
  }
}

// G360: the index is under the pack's key, which holds no place, so its rows hold none either: a
// pack that moved is answered by the index its first place wrote.
TEST_CASE("image identities: a pack that moved is answered by the same index") {
  const test::TempDir tmp("image_identities_moved");
  REQUIRE(tmp.ok());
  materials::Pack at_a;
  materials::Pack at_b;
  REQUIRE(make_pack(tmp, at_a, "a"));
  REQUIRE(make_pack(tmp, at_b, "b"));
  REQUIRE(at_a.root != at_b.root);
  REQUIRE(at_a.hash == at_b.hash);
  const std::string ddc = tmp.file("ddc");
  u64 first = 0;
  u64 size = 0;
  std::string error;
  {
    content_build::ImageIdentities identities(ddc, &at_a);
    REQUIRE_MESSAGE(
        identities.identify(materials::image_file(at_a.roles[0].set.normal, "", at_a.root), first,
                            size, error),
        error);
    identities.save();
  }
  std::string index;
  REQUIRE(io::read_file(content_build::pack_index_path(ddc, at_a.hash), index) == io::Status::Ok);
  CHECK(index.find("pack:bark/normal.png") != std::string::npos);
  CHECK(index.find(at_a.root) == std::string::npos);
  content_build::ImageIdentities identities(ddc, &at_b);
  u64 again = 0;
  REQUIRE_MESSAGE(
      identities.identify(materials::image_file(at_b.roles[0].set.normal, "", at_b.root), again,
                          size, error),
      error);
  CHECK(again == first);
  CHECK(identities.counts().reads == 0);
  CHECK(identities.counts().from_index == 1);
}

TEST_CASE("image identities: a generator's hash hook answers from the table, as its bytes would") {
  const test::TempDir tmp("image_identities_hosts");
  REQUIRE(tmp.ok());
  REQUIRE(write(tmp.file("leaf.png"), "leaf"));
  content_build::ImageIdentities identities("", nullptr);
  content_build::GeneratorHosts hosts(tmp.file("tree.flora.json"), {}, 0, nullptr);
  hosts.set_identities(&identities);
  const assets::MeshGeneratorHosts* hooks = hosts.hooks();
  REQUIRE(hooks->hash_image != nullptr);
  u64 hash = 0;
  std::string error;
  REQUIRE_MESSAGE(hooks->hash_image(hooks->context, "leaf.png", hash, error), error);
  CHECK(hash == hash_bytes("leaf", 4));
  REQUIRE(hooks->hash_image(hooks->context, "leaf.png", hash, error));
  CHECK(identities.counts().reads == 1);
  // And without a table the hook still answers, from the bytes.
  content_build::GeneratorHosts plain(tmp.file("tree.flora.json"), {}, 0, nullptr);
  u64 direct = 0;
  REQUIRE(plain.hooks()->hash_image(plain.hooks()->context, "leaf.png", direct, error));
  CHECK(direct == hash);
}

// ---- G368: a manifest's meshes share one table ------------------------------------------------

namespace {

// The image `fixturebake` writes over once its first hash is given (empty: none), and how many
// hashes it was given. A generator has no context of its own, so a case sets these before a run.
std::string g_repaint;
std::atomic<u32> g_answers{0};

// A generator of the test's own whose key takes in `leaf.png` beside its recipe and whose container
// is made from it, as a baked tree's is from its pack's images. It takes the identity it records
// **before** it reads the image, the order a vine's host is taken in (`GeneratorHosts::load`), so a
// hash that is not the file's own as the build finds it is recorded over other bytes.
bool fixture_bake_hash(std::span<const u8> bytes, u64& out, std::string&) {
  out = hash_bytes(bytes.data(), bytes.size());
  return true;
}
bool fixture_bake_hash_with(std::span<const u8> bytes, const assets::MeshGeneratorInputs& inputs,
                            u64& out, std::string& error) {
  u64 image = 0;
  if (inputs.hosts == nullptr || inputs.hosts->hash_image == nullptr) {
    error = "the fixture's image needs a host";
    return false;
  }
  if (!inputs.hosts->hash_image(inputs.hosts->context, "leaf.png", image, error)) return false;
  out = hash_combine(hash_bytes(bytes.data(), bytes.size()), image);
  if (g_answers.fetch_add(1) == 0 && !g_repaint.empty() && !write(g_repaint, "repainted")) {
    error = "the fixture's image was not repainted";
    return false;
  }
  return true;
}
// What the container says of the image it was made from: a roughness that is its length.
f32 baked_roughness(usize image_bytes) { return static_cast<f32>(image_bytes) * 0.0625f; }
// A flat grid of 8 x 8 quads, whatever the recipe says.
bool fixture_bake_build(std::span<const u8> bytes, const assets::MeshGeneratorInputs& inputs,
                        const geometry::ClusterLodOptions& lod, u32 page_bytes,
                        geometry::ClusterFileData& out, std::string& error) {
  Vector<Vec3> positions;
  Vector<u32> indices;
  for (u32 z = 0; z < 9; ++z)
    for (u32 x = 0; x < 9; ++x)
      positions.push_back(Vec3{static_cast<f32>(x), 0.0f, static_cast<f32>(z)});
  for (u32 z = 0; z < 8; ++z) {
    for (u32 x = 0; x < 8; ++x) {
      const u32 a = z * 9 + x;
      for (const u32 v : {a, a + 9, a + 1, a + 1, a + 9, a + 10})
        indices.push_back(v);
    }
  }
  if (!geometry::build_cluster_lod(positions, indices, lod, out.mesh, &error)) return false;
  if (!fixture_bake_hash_with(bytes, inputs, out.source_hash, error)) return false;
  out.build_key = assets::generated_mesh_build_key(out.source_hash, inputs, lod, page_bytes);
  Vector<u8> image;
  if (!inputs.hosts->read_image(inputs.hosts->context, "leaf.png", image, error)) return false;
  geometry::ClusterFileMaterial material;
  material.roughness = baked_roughness(image.size());
  out.materials.push_back(material);
  out.cluster_material = Vector<u32>(out.mesh.mesh.clusters.size(), 0u);
  return true;
}
constexpr assets::MeshGeneratorDesc k_fixture_bake{.name = "fixturebake",
                                                   .source_hash = fixture_bake_hash,
                                                   .build = fixture_bake_build,
                                                   .source_hash_with = fixture_bake_hash_with,
                                                   .names_hosts = false};

// `count` recipes beside one `leaf.png`, each its own text, and an entry a recipe whose output is
// in the scratch folder `where`.
bool make_recipes(const test::TempDir& tmp, u32 count, const std::string& where,
                  Vector<content_build::ManifestEntry>& out) {
  out.clear();
  if (io::make_directories(tmp.file(where)) != io::Status::Ok) return false;
  for (u32 i = 0; i < count; ++i) {
    const std::string stem = "r" + std::to_string(i);
    content_build::ManifestEntry entry;
    entry.source = tmp.file(stem + ".fixturebake.json");
    entry.output = tmp.file(where + "/" + stem + ".clusters");
    if (!write(entry.source, "{\"recipe\":" + std::to_string(i) + "}")) return false;
    out.push_back(std::move(entry));
  }
  return true;
}

// The hash a recipe of `make_recipes` has over an image of these bytes.
u64 recipe_hash(u32 i, const std::string& image) {
  const std::string recipe = "{\"recipe\":" + std::to_string(i) + "}";
  return hash_combine(hash_bytes(recipe.data(), recipe.size()),
                      hash_bytes(image.data(), image.size()));
}

Vector<content_build::MeshTask> tasks_of(const Vector<content_build::ManifestEntry>& entries,
                                         const std::string& ddc,
                                         content_build::ImageIdentities* images) {
  Vector<content_build::MeshTask> tasks;
  for (const content_build::ManifestEntry& entry : entries) {
    content_build::MeshTask task;
    task.entry = &entry;
    task.ddc = &ddc;
    task.images = images;
    tasks.push_back(std::move(task));
  }
  return tasks;
}

}  // namespace

// The image is read once for every source hash the run takes, of entries it builds and of entries
// that are up to date, and each entry comes out as it does on its own with no table: the same
// identity, key and bytes at any worker count.
TEST_CASE("image identities: a manifest's meshes read an image they share once for its hash") {
  REQUIRE(assets::MeshGeneratorRegistry::global().add(k_fixture_bake));
  const test::TempDir tmp("image_identities_run");
  REQUIRE(tmp.ok());
  REQUIRE(write(tmp.file("leaf.png"), "leaf bytes"));
  const std::string ddc = tmp.file("ddc");
  constexpr u32 k_count = 6;
  g_repaint.clear();

  Vector<content_build::ManifestEntry> alone;
  REQUIRE(make_recipes(tmp, k_count, "alone", alone));
  Vector<content_build::MeshTask> expected = tasks_of(alone, ddc, nullptr);
  Vector<std::string> expected_bytes;
  for (u32 i = 0; i < k_count; ++i) {
    content_build::run_mesh_task(&expected[i]);
    REQUIRE_MESSAGE(expected[i].state == content_build::TaskState::Built,
                    expected[i].error.message);
    REQUIRE(expected[i].result.source_hash == recipe_hash(i, "leaf bytes"));
    std::string bytes;
    REQUIRE(io::read_file(alone[i].output, bytes) == io::Status::Ok);
    expected_bytes.push_back(std::move(bytes));
  }

  for (const u32 workers : {1u, 3u}) {
    CAPTURE(workers);
    jobs::JobSystem pool(content_build::job_config(workers));
    Vector<content_build::ManifestEntry> entries;
    REQUIRE(make_recipes(tmp, k_count, "w" + std::to_string(workers), entries));
    {
      content_build::ImageIdentities images("", nullptr);
      Vector<content_build::MeshTask> tasks = tasks_of(entries, ddc, &images);
      content_build::run_mesh_tasks(
          std::span<content_build::MeshTask>(tasks.data(), tasks.size()), pool);
      for (u32 i = 0; i < k_count; ++i) {
        CAPTURE(i);
        REQUIRE_MESSAGE(tasks[i].state == content_build::TaskState::Built, tasks[i].error.message);
        CHECK(tasks[i].images == &images);  // the caller's table stays the caller's
        CHECK(tasks[i].result.source_hash == expected[i].result.source_hash);
        CHECK(tasks[i].result.build_key == expected[i].result.build_key);
        std::string bytes;
        REQUIRE(io::read_file(entries[i].output, bytes) == io::Status::Ok);
        CHECK(bytes == expected_bytes[i]);
      }
      // Asked once an entry, for its source hash: its build asks the files and not the table.
      const content_build::ImageIdentities::Counts counts = images.counts();
      CHECK(counts.reads == 1);
      CHECK(counts.repeats == k_count - 1);
    }
    {
      content_build::ImageIdentities images("", nullptr);
      Vector<content_build::MeshTask> tasks = tasks_of(entries, ddc, &images);
      content_build::run_mesh_tasks(
          std::span<content_build::MeshTask>(tasks.data(), tasks.size()), pool);
      for (u32 i = 0; i < k_count; ++i)
        CHECK(tasks[i].state == content_build::TaskState::Skipped);
      const content_build::ImageIdentities::Counts counts = images.counts();
      CHECK(counts.reads == 1);
      CHECK(counts.repeats == k_count - 1);
    }
  }
}

// What a host's `build-all` or `content.build` runs: no table given. Every entry is built, and run
// again with the image written over right after its first hash is given: an entry that read the
// file for itself would take the new bytes' hash and be built, and the run holds the first, so all
// are up to date by it. The next run is a table of its own, and builds them all from the new bytes.
TEST_CASE("image identities: a run given no table makes one for its length and no longer") {
  REQUIRE(assets::MeshGeneratorRegistry::global().add(k_fixture_bake));
  const test::TempDir tmp("image_identities_own");
  REQUIRE(tmp.ok());
  const std::string leaf = tmp.file("leaf.png");
  REQUIRE(write(leaf, "leaf bytes"));
  const std::string ddc = tmp.file("ddc");
  constexpr u32 k_count = 8;
  Vector<content_build::ManifestEntry> entries;
  REQUIRE(make_recipes(tmp, k_count, "out", entries));
  jobs::JobSystem pool(content_build::job_config(1));

  g_repaint.clear();
  Vector<content_build::MeshTask> first = tasks_of(entries, ddc, nullptr);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(first.data(), first.size()),
                                pool);
  for (u32 i = 0; i < k_count; ++i)
    REQUIRE_MESSAGE(first[i].state == content_build::TaskState::Built, first[i].error.message);

  g_repaint = leaf;
  g_answers = 0;
  Vector<content_build::MeshTask> second = tasks_of(entries, ddc, nullptr);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(second.data(), second.size()),
                                pool);
  g_repaint.clear();
  std::string now;
  REQUIRE(io::read_file(leaf, now) == io::Status::Ok);
  REQUIRE(now == "repainted");  // written over while the run was going
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    CHECK(second[i].state == content_build::TaskState::Skipped);
    CHECK(second[i].result.source_hash == recipe_hash(i, "leaf bytes"));
    CHECK(second[i].images == nullptr);  // the run's table went with the run
  }

  Vector<content_build::MeshTask> third = tasks_of(entries, ddc, nullptr);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(third.data(), third.size()),
                                pool);
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    CHECK_MESSAGE(third[i].state == content_build::TaskState::Built, third[i].error.message);
    CHECK(third[i].result.source_hash == recipe_hash(i, "repainted"));
  }
}

// The table never decides what a container records. Two runs share a caller's table, so the second
// stands for the entries a run reaches after an image it has hashed was written over: their source
// hashes are the table's old one, their builds find the new bytes, and each is refused with nothing
// written. Were the build given the table, the old hash would be recorded over the new bytes, and a
// load whose pack index still held it would trust the container.
TEST_CASE("image identities: an image written over after its hash is never built under it") {
  REQUIRE(assets::MeshGeneratorRegistry::global().add(k_fixture_bake));
  const test::TempDir tmp("image_identities_stale");
  REQUIRE(tmp.ok());
  const std::string leaf = tmp.file("leaf.png");
  const std::string before = "leaf bytes";
  const std::string after = "repainted";
  REQUIRE(baked_roughness(before.size()) != baked_roughness(after.size()));
  REQUIRE(write(leaf, before));
  const std::string ddc = tmp.file("ddc");
  constexpr u32 k_count = 4;
  g_repaint.clear();
  jobs::JobSystem pool(content_build::job_config(3));
  content_build::ImageIdentities images("", nullptr);
  std::string error;

  Vector<content_build::ManifestEntry> early;
  REQUIRE(make_recipes(tmp, k_count, "early", early));
  Vector<content_build::MeshTask> built = tasks_of(early, ddc, &images);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(built.data(), built.size()),
                                pool);
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    REQUIRE_MESSAGE(built[i].state == content_build::TaskState::Built, built[i].error.message);
    geometry::ClusterFileData data;
    REQUIRE_MESSAGE(geometry::read_cluster_file(early[i].output, data, &error), error);
    REQUIRE(data.materials.size() == 1);
    CHECK(data.source_hash == recipe_hash(i, before));
    CHECK(data.materials[0].roughness == baked_roughness(before.size()));
  }

  REQUIRE(write(leaf, after));
  Vector<content_build::ManifestEntry> late;
  REQUIRE(make_recipes(tmp, k_count, "late", late));
  Vector<content_build::MeshTask> stale = tasks_of(late, ddc, &images);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(stale.data(), stale.size()),
                                pool);
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    CHECK(stale[i].result.source_hash == recipe_hash(i, before));
    CHECK(stale[i].state == content_build::TaskState::Failed);
    CHECK_MESSAGE(stale[i].error.message.find("another identity") != std::string::npos,
                  stale[i].error.message);
    CHECK_FALSE(io::exists(late[i].output));
  }
  CHECK(images.counts().reads == 1);  // no build read an image through the table

  // The next run hashes what is there, and records what it writes under the bytes it is made of.
  Vector<content_build::MeshTask> next = tasks_of(late, ddc, nullptr);
  content_build::run_mesh_tasks(std::span<content_build::MeshTask>(next.data(), next.size()), pool);
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    REQUIRE_MESSAGE(next[i].state == content_build::TaskState::Built, next[i].error.message);
    geometry::ClusterFileData data;
    REQUIRE_MESSAGE(geometry::read_cluster_file(late[i].output, data, &error), error);
    REQUIRE(data.materials.size() == 1);
    CHECK(data.source_hash == recipe_hash(i, after));
    CHECK(data.materials[0].roughness == baked_roughness(after.size()));
  }
}
