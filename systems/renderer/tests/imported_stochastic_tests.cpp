// Stochastic sampling an imported material asks for (roadmap T150; renderer.md, "Stochastic mesh
// materials"; assets.md, "Stochastic sampling an imported material asks for"): a glTF written at
// test time, a large plane repeating one noise texture eight times, loaded through `load_scene` as
// any mesh is — the file's own `extras.sampling`, or the scene's `Mesh.sampling` for a file that
// does not say — and drawn in the albedo view. The repeat is measured, not looked at: how much of
// the picture is the picture one texture period along. Skipped with a message on a machine with no
// Vulkan device, as every renderer test is; the scene-file case and the two-folder case (F27)
// need no device.
#include "test_device.h"

#include <core/math/math.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 256;                       // the frame, square
constexpr u32 k_repeats = 8;                      // the texture's repeats across the plane
constexpr u32 k_texture = 64;                     // its side in texels
constexpr u32 k_period = 2 * k_size / k_repeats;  // its period on screen: 64 pixels, one a texel
constexpr f32 k_fov = 0.9599310886f;              // Camera's default, radians(55)
constexpr u32 k_albedo_view = static_cast<u32>(gfx::ResolveMode::Albedo);

bool write_file(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
}

// Hashed noise, a value per texel and channel: no structure for a repeat to hide in.
u8 noise(u32 x, u32 y, u32 c) {
  u32 h = x * 73856093u ^ y * 19349663u ^ c * 83492791u;
  h ^= h >> 13;
  h *= 0x5bd1e995u;
  h ^= h >> 15;
  return static_cast<u8>(40 + (h & 0xffu) * 175 / 255);
}

// A plane of half-width 1 in the XY plane facing +z, its UVs running 0 to `k_repeats`, one material
// whose base colour is `image.png` beside it (repeat, linear: no sampler) and whose `extras` are
// `extras` (empty: none). `material` false: a file with no materials at all, whose primitive the
// builders give the default they append.
bool write_plane(const std::filesystem::path& dir, const std::string& extras,
                 bool material = true) {
  std::filesystem::create_directories(dir);
  std::vector<u8> bin;
  constexpr f32 r = static_cast<f32>(k_repeats);
  const f32 positions[12] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const f32 uvs[8] = {0, r, r, r, r, 0, 0, 0};
  for (const f32 v : positions)
    put_f32(bin, v);
  for (const f32 v : normals)
    put_f32(bin, v);
  for (const f32 v : uvs)
    put_f32(bin, v);
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  for (const u16 i : indices) {
    bin.push_back(static_cast<u8>(i & 0xff));
    bin.push_back(static_cast<u8>(i >> 8));
  }
  if (!write_file((dir / "plane.bin").string(), bin.data(), bin.size())) return false;
  std::vector<u8> rgba(k_texture * k_texture * 4);
  for (u32 y = 0; y < k_texture; ++y) {
    for (u32 x = 0; x < k_texture; ++x) {
      u8* t = &rgba[(y * k_texture + x) * 4];
      for (u32 c = 0; c < 3; ++c)
        t[c] = noise(x, y, c);
      t[3] = 255;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(k_texture, k_texture, 4, std::span<const u8>(rgba.data(), rgba.size()),
                         png))
    return false;
  if (!write_file((dir / "image.png").string(), png.data(), png.size())) return false;
  const std::string materials =
      material ? "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},"
                 "\"metallicFactor\":0,\"roughnessFactor\":1}" +
                     (extras.empty() ? std::string() : ",\"extras\":" + extras) +
                     "}],"
                     "\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"image.png\"}],"
               : std::string();
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3" +
      std::string(material ? ",\"material\":0" : "") + "}]}]," + materials +
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-1,-1,0],\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
      "\"buffers\":[{\"uri\":\"plane.bin\",\"byteLength\":140}]}";
  return write_file((dir / "plane.gltf").string(), json.data(), json.size());
}

// One plane's scene, through the derived-data root in the test's scratch directory (built
// textures: the stochastic path takes its means from their small mips), in the albedo view.
// `sampling`: the scene's `Mesh.sampling` entries, none for a scene that says nothing.
struct PlaneRig {
  SceneData data;
  GpuScene scene;
  SceneRenderer renderer;
  bool made = false;

  void build(const gfx::Device& device, const std::string& mesh, const std::string& ddc,
             const Vector<SceneMeshInfo::MaterialSampling>& sampling = {}) {
    std::string error;
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.cache = true;
    desc.ddc = ddc;
    if (!sampling.empty()) {
      SceneMeshInfo info;
      info.name = "plane";
      info.sampling = sampling;
      desc.mesh_info.push_back(std::move(info));
    }
    REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.view_mode = k_albedo_view;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), "gpu scene: " << error);
    SceneRenderer::Desc rd;
    rd.width = k_size;
    rd.height = k_size;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), "renderer: " << error);
    made = true;
  }

  // Straight on from the distance at which the plane's width is twice the frame's, so a texture
  // period is `k_period` pixels everywhere on it (a plane square to the view projects affinely).
  CapturedFrame shot() {
    FrameDesc frame;
    const f32 distance = 0.5f / std::tan(0.5f * k_fov);
    frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, distance});
    frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 0.0f});
    frame.camera.fov_y = k_fov;
    frame.view_mode = k_albedo_view;
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame out;
    std::string error;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    return out;
  }

  ~PlaneRig() {
    if (!made) return;
    renderer.destroy();
    scene.destroy();
  }
};

// **The repeat, by count**: of the pixel pairs one texture period apart along x and along y, the
// share whose three channels all lie within 4 codes of each other, and the normalized correlation
// of their luminance. A tiled plane is the same picture a period along; a stochastic one is not.
struct Repeat {
  f64 same = 0.0;
  f64 correlation = 0.0;
  f64 mean[3] = {0.0, 0.0, 0.0};  // linear, through the display transform's inverse (1/2.2)
};

Repeat measure(const CapturedFrame& f) {
  REQUIRE(f.width == k_size);
  REQUIRE(f.height == k_size);
  const auto luma = [&](u32 x, u32 y) {
    const u8* p = &f.color[(y * k_size + x) * 4];
    return 0.25 * p[0] + 0.5 * p[1] + 0.25 * p[2];
  };
  Repeat r;
  u64 pairs = 0;
  u64 same = 0;
  f64 sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const u8* p = &f.color[(y * k_size + x) * 4];
      for (u32 c = 0; c < 3; ++c)  // in linear light, where the blend keeps the mean
        r.mean[c] += std::pow(static_cast<f64>(p[c]) / 255.0, 2.2);
      for (u32 axis = 0; axis < 2; ++axis) {
        const u32 x2 = axis == 0 ? x + k_period : x;
        const u32 y2 = axis == 1 ? y + k_period : y;
        if (x2 >= k_size || y2 >= k_size) continue;
        const u8* q = &f.color[(y2 * k_size + x2) * 4];
        int d = 0;
        for (u32 c = 0; c < 3; ++c)
          d = std::max(d, std::abs(int{p[c]} - int{q[c]}));
        ++pairs;
        if (d <= 4) ++same;
        const f64 a = luma(x, y);
        const f64 b = luma(x2, y2);
        sa += a;
        sb += b;
        saa += a * a;
        sbb += b * b;
        sab += a * b;
      }
    }
  }
  for (u32 c = 0; c < 3; ++c)
    r.mean[c] /= static_cast<f64>(k_size * k_size);
  const f64 n = static_cast<f64>(pairs);
  r.same = static_cast<f64>(same) / n;
  const f64 cov = sab / n - (sa / n) * (sb / n);
  const f64 va = saa / n - (sa / n) * (sa / n);
  const f64 vb = sbb / n - (sb / n) * (sb / n);
  r.correlation = va > 0.0 && vb > 0.0 ? cov / std::sqrt(va * vb) : 0.0;
  return r;
}

bool same_bytes(const CapturedFrame& a, const CapturedFrame& b) {
  return a.width == b.width && a.height == b.height && a.color.size() == b.color.size() &&
         std::memcmp(a.color.data(), b.color.data(), a.color.size()) == 0;
}

}  // namespace

// **The file asks, or the scene asks for it, and the repeat is gone; nothing asked, nothing
// changed.** Five loads of one plane: no extras, `"tiled"`, `"stochastic"` (twice: the first load
// builds the derived-data entry, the second reads it back), the plain file with the scene's
// `Mesh.sampling` asking, and the stochastic file with the scene's word `Tiled`. The plain plane
// repeats (nearly every pair a period apart the same); the stochastic one does not, and keeps the
// plain one's mean colour. A load that asks for nothing draws through the plain module, and
// `"tiled"` and the scene's `Tiled` draw its bytes; the scene's `Stochastic` draws the file's.
TEST_CASE("renderer: an imported material that asks for stochastic sampling loses its repeat") {
  const test::TempDir tmp("engine_renderer_imported_stochastic");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_plane(root / "plain", ""));
  REQUIRE(write_plane(root / "tiled", "{\"sampling\":\"tiled\"}"));
  REQUIRE(write_plane(root / "asked", "{\"sampling\":\"stochastic\"}"));
  const auto mesh = [&](const char* name) { return (root / name / "plane.gltf").string(); };

  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  std::string last_cache;  // the derived-data cache's word on the last draw's mesh
  const auto draw = [&](const std::string& path,
                        const Vector<SceneMeshInfo::MaterialSampling>& sampling, bool& stochastic) {
    PlaneRig rig;
    rig.build(device, path, ddc, sampling);
    stochastic = rig.scene.has_stochastic_materials();
    last_cache = rig.data.sources.empty() ? std::string() : rig.data.sources[0].cache;
    return rig.shot();
  };
  bool plain_module = true;
  bool tiled_module = true;
  bool asked_module = false;
  bool asked_again_module = false;
  bool scene_module = false;
  bool scene_tiled_module = true;
  const CapturedFrame plain = draw(mesh("plain"), {}, plain_module);
  const CapturedFrame tiled = draw(mesh("tiled"), {}, tiled_module);
  const CapturedFrame asked = draw(mesh("asked"), {}, asked_module);
  CHECK(last_cache == "miss");  // the first load builds the entry
  const CapturedFrame asked_again = draw(mesh("asked"), {}, asked_again_module);
  CHECK(last_cache == "hit");  // and the second reads it back
  const CapturedFrame by_scene = draw(mesh("plain"), {{-1, true}}, scene_module);
  const CapturedFrame scene_tiled = draw(mesh("asked"), {{0, false}}, scene_tiled_module);

  CHECK_FALSE(plain_module);  // nothing asked: the plain resolve, the pipeline it always compiled
  CHECK_FALSE(tiled_module);
  CHECK(asked_module);
  CHECK(asked_again_module);
  CHECK(scene_module);
  CHECK_FALSE(scene_tiled_module);

  const Repeat p = measure(plain);
  const Repeat s = measure(asked);
  MESSAGE("plain: " << p.same * 100.0 << "% of pairs a period apart within 4 codes, correlation "
                    << p.correlation << "; stochastic: " << s.same * 100.0 << "%, correlation "
                    << s.correlation << "; means (" << p.mean[0] << ", " << p.mean[1] << ", "
                    << p.mean[2] << ") and (" << s.mean[0] << ", " << s.mean[1] << ", " << s.mean[2]
                    << ")");
  CHECK(p.same > 0.9);
  CHECK(p.correlation > 0.9);
  CHECK(s.same < 0.2);
  CHECK(s.correlation < 0.3);
  for (u32 c = 0; c < 3; ++c)
    CHECK(std::fabs(s.mean[c] - p.mean[c]) < 0.03 * p.mean[c]);

  CHECK(same_bytes(plain, tiled));        // "tiled" is the plain material
  CHECK(same_bytes(asked, asked_again));  // the cache's hit draws what its miss drew
  CHECK(same_bytes(asked, by_scene));     // the scene's word reaches the file's variant
  CHECK(same_bytes(plain, scene_tiled));  // and wins over the file's
  device.destroy();
}

// **The scene file's word, read**: `Mesh.sampling` through `read_scene_file` and `load_scene`, with
// no device — the entries in order, a later one over an earlier, an index past the file's
// materials refused by name, and a load that names none keeping what the file says. **Every leg
// three ways** (T150's review, finding 1): with the cache off, through a fresh derived-data root
// (a miss, which writes the entry) and through it again (a hit, which reads it back), and the
// three give one answer: the file's own materials are the bound and what -1 reaches, never the
// default a build appends for a primitive with none. The material's `stochastic` says what its
// flag says after every load (finding 5).
TEST_CASE("renderer: a scene's Mesh.sampling sets its materials' sampling over the file's") {
  const test::TempDir tmp("engine_renderer_scene_sampling");
  const std::filesystem::path root = tmp.native();
  REQUIRE(write_plane(root / "plain", ""));
  REQUIRE(write_plane(root / "asked", "{\"sampling\":\"stochastic\"}"));
  REQUIRE(write_plane(root / "bare", "", false));
  const u32 k_on = geometry::k_material_sampling_stochastic;
  u32 roots = 0;
  // One load: the flags of every mesh's own materials, or empty with `error`.
  const auto load_once = [&](const std::string& meshes, const std::string& ddc,
                             const char* expect_cache, std::string& error) {
    const std::string scene_path = (root / "scene.json").string();
    const std::string json = "{\"meshes\":[" + meshes + "]}";
    REQUIRE(write_file(scene_path, json.data(), json.size()));
    SceneDesc desc;
    REQUIRE_MESSAGE(read_scene_file(scene_path, desc, error), error);
    desc.cache = !ddc.empty();
    desc.ddc = ddc;
    SceneData data;
    Vector<u32> flags;
    if (!load_scene(desc, data, error)) return flags;
    for (const SourceMesh& source : data.sources) {
      CHECK(std::string(source.cache) == expect_cache);
      const u32 own = std::min<u32>(source.file_materials, source.data.materials.size());
      for (u32 k = 0; k < source.data.materials.size(); ++k) {
        const u32 f =
            k < source.material_sampling_flags.size() ? source.material_sampling_flags[k] : 0u;
        CHECK(source.data.materials[k].stochastic == ((f & k_on) != 0));
        if (k < own) {
          flags.push_back(f);
        } else {
          CHECK(f == 0u);  // the appended default: no entry reaches it
        }
      }
    }
    return flags;
  };
  // The same leg three ways; the answer and the error (empty when it loads) must agree.
  const auto flags_of = [&](const std::string& meshes, std::string& error) {
    std::string off_error;
    std::string miss_error;
    std::string hit_error;
    const Vector<u32> off = load_once(meshes, "", "none", off_error);
    const std::string ddc = (root / ("ddc" + std::to_string(roots++))).string();
    const Vector<u32> miss = load_once(meshes, ddc, "miss", miss_error);
    const Vector<u32> hit = load_once(meshes, ddc, "hit", hit_error);
    CHECK(miss_error == off_error);
    CHECK(hit_error == off_error);
    REQUIRE(miss.size() == off.size());
    REQUIRE(hit.size() == off.size());
    for (u32 k = 0; k < off.size(); ++k) {
      CHECK(miss[k] == off[k]);
      CHECK(hit[k] == off[k]);
    }
    error = off_error;
    return off;
  };
  std::string error;
  Vector<u32> f = flags_of(
      "{\"name\":\"a\",\"path\":\"plain/plane.gltf\"},"
      "{\"name\":\"b\",\"path\":\"asked/plane.gltf\"}",
      error);
  REQUIRE_MESSAGE(f.size() == 2, error);
  CHECK(f[0] == 0u);
  CHECK(f[1] == k_on);
  f = flags_of(
      "{\"name\":\"a\",\"path\":\"plain/plane.gltf\",\"sampling\":[{}]},"
      "{\"name\":\"b\",\"path\":\"asked/plane.gltf\","
      "\"sampling\":[{\"material\":0,\"sampling\":\"Tiled\"}]}",
      error);
  REQUIRE_MESSAGE(f.size() == 2, error);
  CHECK(f[0] == k_on);  // an entry's defaults: every material, stochastic
  CHECK(f[1] == 0u);
  f = flags_of(
      "{\"name\":\"a\",\"path\":\"plain/plane.gltf\",\"sampling\":["
      "{\"sampling\":\"Stochastic\"},{\"material\":-1,\"sampling\":\"Tiled\"}]}",
      error);
  REQUIRE_MESSAGE(f.size() == 1, error);
  CHECK(f[0] == 0u);  // the later entry wins
  error.clear();
  f = flags_of("{\"name\":\"a\",\"path\":\"plain/plane.gltf\",\"sampling\":[{\"material\":1}]}",
               error);
  CHECK(f.empty());
  CHECK(error.find("sampling names material 1 of 1") != std::string::npos);
  // A file with no materials: material 0 is refused on every route (the hit's container holds the
  // default, which is not the file's), and -1 asks for nothing there is.
  error.clear();
  f = flags_of("{\"name\":\"a\",\"path\":\"bare/plane.gltf\",\"sampling\":[{\"material\":0}]}",
               error);
  CHECK(f.empty());
  CHECK(error.find("sampling names material 0 of 0") != std::string::npos);
  error.clear();
  f = flags_of("{\"name\":\"a\",\"path\":\"bare/plane.gltf\",\"sampling\":[{}]}", error);
  CHECK(error.empty());
  CHECK(f.empty());

  // **Validated where the bound is** (finding 4): a `SceneDesc` built in code, which no scene
  // file's reader checked, is refused for an index below -1.
  {
    SceneDesc desc;
    desc.meshes.push_back((root / "plain" / "plane.gltf").string());
    desc.cache = false;  // nothing written outside the test's scratch directory
    SceneMeshInfo info;
    info.name = "coded";
    info.sampling.push_back({-2, true});
    desc.mesh_info.push_back(std::move(info));
    SceneData data;
    std::string why;
    CHECK_FALSE(load_scene(desc, data, why));
    CHECK_MESSAGE(why.find("coded: sampling names material -2") != std::string::npos, why);
  }

  // **The early resolve reads a container's own word** (finding 3): the entries the two loads above
  // wrote are `.clusters` files, read by range without a decode on its worker — the asked plane's
  // flag predicts the stochastic module, the plain one's does not, and the scene's word over the
  // container's is read in order as the load reads it.
  {
    SceneDesc built;
    built.meshes.push_back((root / "asked" / "plane.gltf").string());
    built.cache = true;
    built.ddc = (root / "ddc-predict").string();
    SceneData data;
    std::string why;
    REQUIRE_MESSAGE(load_scene(built, data, why), why);
    REQUIRE(data.sources.size() == 1);
    const std::string asked_container = data.sources[0].container;
    REQUIRE_FALSE(asked_container.empty());
    built.meshes[0] = (root / "plain" / "plane.gltf").string();
    SceneData plain_data;
    REQUIRE_MESSAGE(load_scene(built, plain_data, why), why);
    const std::string plain_container = plain_data.sources[0].container;
    REQUIRE_FALSE(plain_container.empty());
    ResolvedSettings resolved;
    const auto predicts = [&](const std::string& path,
                              const Vector<SceneMeshInfo::MaterialSampling>& sampling) {
      SceneDesc desc;
      desc.meshes.push_back(path);
      desc.materials = (root / "no-pack").string();
      SceneMeshInfo info;
      info.sampling = sampling;
      desc.mesh_info.push_back(std::move(info));
      // Since the join of T150 and R234 the container is read on the early compile's worker, in
      // the pass that reads its reflectance, and never by the prediction on the load's thread:
      // the prediction opens nothing and names plain, and the worker's read of the files it is
      // handed, with the scene's word over each, gives the answer the key takes.
      const u64 reads = mesh_declaration_reads();
      const bool predicted =
          predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm).stochastic;
      CHECK(mesh_declaration_reads() == reads);
      CHECK_FALSE(predicted);
      MeshDeclarations declared;
      for (const MeshFileToRead& file : mesh_files_to_read(desc))
        (void)read_mesh_declarations(file.path, declared, file.sampling);
      return predicted || declared.stochastic;
    };
    CHECK(predicts(asked_container, {}));
    CHECK_FALSE(predicts(plain_container, {}));
    CHECK_FALSE(predicts(asked_container, {{0, false}}));
    CHECK(predicts(plain_container, {{0, true}}));
    CHECK_FALSE(predicts(plain_container, {{-1, true}, {0, false}}));
    CHECK_FALSE(predicts(plain_container, {{1, true}}));  // refused by the load: past its one
  }
}

// **A byte-identical glTF in a second folder reads its own folder's images** (F27; renderer.md,
// "Built textures"). The cache's key covers a glTF's bytes and its buffers' and never an image it
// names by path (assets.md, "Source hash"), so the plane copied into a second folder beside another
// `image.png` hits the entry the first folder's load wrote, and that entry records the first
// glTF's path. The hit must still read the image beside the file the scene names: its image folder,
// and the source hash and key of its built texture, are the ones a cold load of the second folder
// gives through a root of its own, and not the first folder's. Then both in one scene, the entry
// warm: each its own. No device; the textures are built on the CPU, 64 texels a side.
TEST_CASE("renderer: a byte-identical glTF in a second folder reads its own folder's images") {
  const test::TempDir tmp("engine_renderer_two_folders");
  const std::filesystem::path root = tmp.native();
  REQUIRE(write_plane(root / "first", ""));
  REQUIRE(write_plane(root / "second", ""));
  {  // the second folder's image: other bytes under the same name
    std::vector<u8> rgba(k_texture * k_texture * 4);
    for (u32 y = 0; y < k_texture; ++y) {
      for (u32 x = 0; x < k_texture; ++x) {
        u8* t = &rgba[(y * k_texture + x) * 4];
        for (u32 c = 0; c < 3; ++c)
          t[c] = noise(x + 101, y + 37, c);
        t[3] = 255;
      }
    }
    Vector<u8> png;
    REQUIRE(image::encode_png(k_texture, k_texture, 4,
                              std::span<const u8>(rgba.data(), rgba.size()), png));
    REQUIRE(write_file((root / "second" / "image.png").string(), png.data(), png.size()));
  }
  const std::string first = (root / "first" / "plane.gltf").string();
  const std::string second = (root / "second" / "plane.gltf").string();

  // What one load gives each of its meshes: the cache's word, the folder its images are read from,
  // and its one image's built texture by source hash and key.
  struct Seen {
    std::string cache;
    std::string image_dir;
    u64 source_hash = 0;
    u64 key = 0;
  };
  const auto load = [&](const std::vector<std::string>& meshes, const std::string& ddc) {
    SceneDesc desc;
    for (const std::string& mesh : meshes)
      desc.meshes.push_back(mesh);
    // The first alone is placed: what is read is each mesh's source, and nothing is drawn.
    desc.instances.push_back(SceneInstance{0, Transform3::identity()});
    desc.cache = true;
    desc.ddc = ddc;
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    REQUIRE(data.sources.size() == meshes.size());
    std::vector<Seen> seen;
    for (const SourceMesh& source : data.sources) {
      REQUIRE(source.textures.size() == 1);
      Seen s;
      s.cache = source.cache;
      s.image_dir = source.image_dir;
      s.source_hash = source.textures[0].source_hash;
      s.key = source.textures[0].key;
      seen.push_back(std::move(s));
    }
    return seen;
  };
  const std::string ddc = (root / "ddc").string();
  const std::vector<Seen> a = load({first}, ddc);
  CHECK(a[0].cache == "miss");
  CHECK(a[0].image_dir == std::string(io::parent_path(first)));
  const std::vector<Seen> b = load({second}, ddc);
  CHECK(b[0].cache == "hit");  // the premise: one entry for the two files
  const std::vector<Seen> cold = load({second}, (root / "ddc-second").string());
  CHECK(cold[0].cache == "miss");
  CHECK(cold[0].image_dir == std::string(io::parent_path(second)));
  REQUIRE(cold[0].key != 0);
  CHECK(cold[0].source_hash != a[0].source_hash);  // the two images are other bytes
  CHECK(cold[0].key != a[0].key);
  MESSAGE("first folder " << a[0].image_dir << "; the hit's " << b[0].image_dir);
  CHECK(b[0].image_dir == cold[0].image_dir);
  CHECK(b[0].source_hash == cold[0].source_hash);
  CHECK(b[0].key == cold[0].key);

  const std::vector<Seen> both = load({first, second}, ddc);
  CHECK(both[0].cache == "hit");
  CHECK(both[1].cache == "hit");
  CHECK(both[0].image_dir == a[0].image_dir);
  CHECK(both[0].key == a[0].key);
  CHECK(both[1].image_dir == cold[0].image_dir);
  CHECK(both[1].key == cold[0].key);
}

// **The layered ground draws the same bytes beside a stochastic mesh as without one** (R304;
// docs/experiments/resolve-in-passes.md, "The layered ground's reads by the plain reads"). Every
// read `terrain_material.slang` makes of a layer or of the root is a plain read, so the module with
// MATERIAL_STOCHASTIC (`*_terrain_stochastic`, chosen because the plane asks for stochastic
// sampling) and the module without it (`*_terrain`, the plane asking for nothing) run the same
// terrain text. The plane stands behind the camera, so every pixel drawn is the ground's and the
// two frames are compared whole: colour and ids to the byte. The ground holds a stochastic layer
// (the terrain's own hex tiles, turned, with a normal map), a tiled layer under a mask and a layer
// in the map's projection under another, so each kind of the terrain's reads is in the picture.
// Shadows are traced where the device traces them (the `_rt_` modules) and off where it does not.
TEST_CASE("renderer: a layered ground draws the same bytes beside a stochastic mesh as without") {
  const test::TempDir tmp("engine_renderer_terrain_plain_reads");
  const std::filesystem::path root = tmp.native();
  REQUIRE(write_plane(root / "plane", ""));
  constexpr u32 k_n = 32;
  for (u32 picture = 0; picture < 5; ++picture) {
    std::vector<u8> rgba(k_n * k_n * 4);
    for (u32 y = 0; y < k_n; ++y) {
      for (u32 x = 0; x < k_n; ++x) {
        u8* t = &rgba[(y * k_n + x) * 4];
        if (picture == 2) {  // a normal map's gentle slopes, in x and in y
          t[0] = static_cast<u8>(128 + ((x * 7 + y * 3) % 17) - 8);
          t[1] = static_cast<u8>(128 + ((x * 5 + y * 11) % 13) - 6);
          t[2] = 250;
        } else if (picture >= 3) {  // two masks: the left half, the top half
          const bool on = picture == 3 ? x < k_n / 2 : y < k_n / 2;
          t[0] = t[1] = t[2] = on ? 255 : 0;
        } else {
          for (u32 c = 0; c < 3; ++c)
            t[c] = noise(x + 97 * picture, y, c);
        }
        t[3] = 255;
      }
    }
    Vector<u8> png;
    REQUIRE(image::encode_png(k_n, k_n, 4, std::span<const u8>(rgba.data(), rgba.size()), png));
    const char* names[5] = {"a.png", "b.png", "n.png", "left.png", "top.png"};
    REQUIRE(write_file((root / names[picture]).string(), png.data(), png.size()));
  }

  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  CapturedFrame shots[2];
  bool stochastic_module[2] = {true, false};
  const char* shadows[2] = {"", ""};
  for (u32 asked = 0; asked < 2; ++asked) {
    const std::string scene_path = (root / "scene.json").string();
    const std::string json =
        std::string(
            "{\"format\":\"engine.scene.v1\",\"terrain\":{\"size\":17,\"extent\":8,"
            "\"materials\":{\"layer_budget\":4,\"layers\":["
            "{\"name\":\"a\",\"base_color\":\"a.png\",\"normal\":\"n.png\",\"tile_m\":2,"
            "\"sampling\":\"Stochastic\",\"rotation_deg\":30},"
            "{\"name\":\"b\",\"base_color\":\"b.png\",\"mask\":\"left.png\",\"tile_m\":1.5},"
            "{\"name\":\"c\",\"base_color\":\"a.png\",\"mask\":\"top.png\","
            "\"projection\":\"Map\"}]}},"
            "\"meshes\":[{\"name\":\"plane\",\"path\":\"plane/plane.gltf\","
            "\"sampling\":[{\"material\":-1,\"sampling\":\"") +
        (asked == 1 ? "Stochastic" : "Tiled") +
        "\"}]}],\"instances\":[{\"mesh\":0,\"name\":\"behind\",\"translation\":[0,1,30]}]}";
    REQUIRE(write_file(scene_path, json.data(), json.size()));
    SceneDesc desc;
    REQUIRE_MESSAGE(read_scene_file(scene_path, desc, error), error);
    desc.cache = true;  // built textures: a stochastic material takes its means from their mips
    desc.ddc = (root / "ddc").string();
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    shadows[asked] = "traced";
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      settings.shadows = ShadowMode::Off;
      resolve_settings(settings, device.features(), &data, resolved);
      shadows[asked] = "off";
    }
    REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    stochastic_module[asked] = scene.has_stochastic_materials();
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 160;
    rd.height = 120;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    frame.camera.position = WorldPos{0, 4, 7};
    frame.camera.target = WorldPos{0, 0, -1};
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shots[asked], &error), error);
    renderer.destroy();
    scene.destroy();
  }
  CHECK_FALSE(stochastic_module[0]);  // nothing asked: the `_terrain` module
  CHECK(stochastic_module[1]);        // the plane asks: the `_terrain_stochastic` module
  CHECK(std::string(shadows[0]) == shadows[1]);
  const CapturedFrame& plain = shots[0];
  const CapturedFrame& beside = shots[1];
  REQUIRE(plain.color.size() == beside.color.size());
  REQUIRE(plain.ids.size() == beside.ids.size());
  // The ground is drawn and is not one colour: the comparison is of something.
  u32 distinct = 0;
  for (u32 p = 4; p < plain.color.size(); p += 4)
    if (std::memcmp(&plain.color[p], &plain.color[p - 4], 3) != 0) ++distinct;
  u32 colour_differs = 0;
  for (u32 p = 0; p < plain.color.size(); p += 4)
    if (std::memcmp(&plain.color[p], &beside.color[p], 4) != 0) ++colour_differs;
  u32 ids_differ = 0;
  for (u32 i = 0; i < plain.ids.size(); ++i)
    if (plain.ids[i] != beside.ids[i]) ++ids_differ;
  MESSAGE("shadows " << std::string(shadows[0]) << "; " << plain.covered << " of "
                     << plain.width * plain.height << " pixels covered, " << distinct
                     << " differ from their left neighbour; " << colour_differs
                     << " pixels' colour and " << ids_differ
                     << " id words differ between the two modules");
  CHECK(plain.covered > plain.width * plain.height / 2);
  CHECK(distinct > plain.width * plain.height / 4);
  CHECK(colour_differs == 0);
  CHECK(ids_differ == 0);
  device.destroy();
}
