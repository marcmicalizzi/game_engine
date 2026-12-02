// The deform and motion pools dispatched over the dense list of the entries the allocator gave a
// block (`renderer.deform.dense`, R295; docs/experiments/deform-dispatch.md) write the bytes the
// runs' dispatch writes, block for block: a scene of rigid, swaying, skinned and terrain entries
// drawn with the list on and off, every block of every camera run read back by the pair it holds.
//
// Compiled where the terrain and flora capabilities both are (CMakeLists.txt): the dunes are the
// terrain level and the palm the swaying tree.
#include "test_device.h"

#include <core/memory/memory.h>
#include <domain/anim/skeleton.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>(v >> (8 * i)));
}
void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

// A two-metre bar of six vertices, skinned to two joints when `skinned` (the engine view tests'
// bar, without its clip), rigid otherwise, offset along x so the two stand apart.
bool write_bar_glb(const std::string& path, bool skinned, f32 x) {
  std::vector<u8> bin;
  for (u32 v = 0; v < 6; ++v) {
    put_f32(bin, x + ((v & 1) != 0 ? 0.5f : -0.5f));
    put_f32(bin, static_cast<f32>(v / 2));
    put_f32(bin, 0.0f);
  }
  const u32 joints_offset = static_cast<u32>(bin.size());
  for (u32 v = 0; v < 6; ++v)
    put_u32(bin, 0x00000100u);  // joints 0 and 1
  const u32 weights_offset = static_cast<u32>(bin.size());
  for (u32 v = 0; v < 6; ++v) {
    const f32 tip = static_cast<f32>(v / 2) * 0.5f;
    put_f32(bin, 1.0f - tip);
    put_f32(bin, tip);
    put_f32(bin, 0.0f);
    put_f32(bin, 0.0f);
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  for (const u32 i : {0u, 1u, 2u, 2u, 1u, 3u, 2u, 3u, 4u, 4u, 3u, 5u})
    put_u32(bin, i);
  const u32 inverse_offset = static_cast<u32>(bin.size());
  for (u32 j = 0; j < 2; ++j) {
    const f32 m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, j == 0 ? 0.0f : -1.0f, 0, 1};
    for (const f32 v : m)
      put_f32(bin, v);
  }
  const auto n = [](u32 v) { return std::to_string(v); };
  const std::string skin_attributes = skinned ? ",\"JOINTS_0\":1,\"WEIGHTS_0\":2" : "";
  const std::string json =
      std::string("{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0") +
      (skinned ? ",1" : "") + "]}],\"nodes\":[{\"mesh\":0" + (skinned ? ",\"skin\":0" : "") + "}" +
      (skinned ? ",{\"name\":\"root\",\"translation\":[" + std::to_string(x) +
                     ",0,0],\"children\":[2]},{\"name\":\"tip\",\"translation\":[0,1,0]}"
               : "") +
      "]," + (skinned ? "\"skins\":[{\"joints\":[1,2],\"inverseBindMatrices\":4}]," : "") +
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0" + skin_attributes +
      "},\"indices\":3}]}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\",\"min\":[" +
      std::to_string(x - 0.5f) + ",0,0],\"max\":[" + std::to_string(x + 0.5f) +
      ",2,0]},"
      "{\"bufferView\":1,\"componentType\":5121,\"count\":6,\"type\":\"VEC4\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":6,\"type\":\"VEC4\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":12,\"type\":\"SCALAR\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":2,\"type\":\"MAT4\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(joints_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(joints_offset) +
      ",\"byteLength\":24},{\"buffer\":0,\"byteOffset\":" + n(weights_offset) +
      ",\"byteLength\":96},{\"buffer\":0,\"byteOffset\":" + n(index_offset) +
      ",\"byteLength\":48},{\"buffer\":0,\"byteOffset\":" + n(inverse_offset) +
      ",\"byteLength\":128}],\"buffers\":[{\"byteLength\":" + n(static_cast<u32>(bin.size())) +
      "}]}";
  std::vector<u8> chunk(json.begin(), json.end());
  while (chunk.size() % 4 != 0)
    chunk.push_back(' ');
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + chunk.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(chunk.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), chunk.begin(), chunk.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// A whole device buffer on the host, or empty.
std::vector<u8> read_back(const gfx::Device& device, const gfx::BufferResource& buffer) {
  std::vector<u8> out;
  if (!buffer.buffer.valid() || buffer.size == 0) return out;
  gfx::BufferResource staging;
  std::string error;
  if (!gfx::create_buffer(device, buffer.size, gfx::BufferUsage::TransferDst, true, staging,
                          &error)) {
    return out;
  }
  const gfx::BufferCopy region{0, 0, buffer.size};
  const gfx::BufferHandle from = buffer.buffer;
  const gfx::BufferHandle to = staging.buffer;
  if (gfx::submit_immediate(
          device,
          [&](gfx::CommandList commands) {
            commands.copy_buffer(from, to, std::span<const gfx::BufferCopy>(&region, 1));
          },
          &error)) {
    out.resize(static_cast<usize>(buffer.size));
    std::memcpy(out.data(), staging.mapped, out.size());
  }
  gfx::destroy_buffer(device, staging);
  return out;
}

// One placed entry of a camera run: its (view, run, instance, cluster), its kind (the census's:
// 0 rigid, 1 terrain, 2 a swaying tree, 4 a skin, 7 anything else) and its block's bytes in the
// pool, the normal pool and the motion pool, one after another.
struct Block {
  u64 key = 0;
  u32 cluster = 0;
  u32 kind = 0;
  std::vector<u8> bytes;
  bool operator<(const Block& o) const { return key != o.key ? key < o.key : cluster < o.cluster; }
};

struct Frame {
  std::vector<Block> blocks;
  u32 entries = 0;  // camera runs' entries, placed or not
  u32 kinds[8] = {};
};

}  // namespace

TEST_CASE("renderer: the pools over the dense list are the runs' bytes, block for block") {
  test::TempDir tmp{"engine_renderer_deform_dense"};
  REQUIRE(write_bar_glb(tmp.file("skinned.glb"), true, 3.0f));
  REQUIRE(write_bar_glb(tmp.file("rigid.glb"), false, -3.0f));
  {
    std::ofstream palm(tmp.file("palm.flora.json"), std::ios::binary);
    palm << R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":6,)"
            R"("leaflet_count":8,"dead_skirt_fronds":1,"triangle_budget":3000}})";
    REQUIRE(palm.good());
  }
  SceneDesc desc;
  desc.meshes = {"", tmp.file("palm.flora.json"), tmp.file("skinned.glb"), tmp.file("rigid.glb")};
  desc.terrain.enabled = true;
  desc.terrain.size = 33;
  desc.terrain.extent = 16.0f;
  desc.terrain.seed = 5;
  desc.terrain.dune_height = 1.0f;
  desc.terrain.dune_wavelength = 10.0f;
  desc.terrain.generator = TerrainGenerator::dunes;
  desc.terrain.time_s = 94'608'000.0;
  // Each mesh placed once, the skinned bar with its two joints and room for its bend.
  desc.instances.push_back(SceneInstance{0, Transform3::identity()});
  desc.instances.push_back(SceneInstance{1, Transform3::identity()});
  desc.instances.push_back(SceneInstance{2, Transform3::identity(), 2, 2.0f});
  desc.instances.push_back(SceneInstance{3, Transform3::identity()});
  desc.max_joints = 2;
  desc.ddc = tmp.file("ddc");
  desc.cache = true;

  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE(device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  // Wind for the palm, and the motion pass's second pool (read at load).
  ScopedTunable wind("renderer.flora.wind_strength", "0.7");
  ScopedTunable inputs("renderer.reconstruction.inputs", "true");

  Frame frames[2];
  for (u32 side = 0; side < 2; ++side) {
    ScopedTunable dense("renderer.deform.dense", side == 0 ? "false" : "true");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    REQUIRE(data.instances.size() >= 4);
    RenderSettings settings;
    settings.time_rate_live = true;  // the dunes are a terrain level, which the pool deforms
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    REQUIRE(resolved.deform_pass);
    REQUIRE(resolved.terrain_levels);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 192;
    rd.height = 128;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    REQUIRE(renderer.motion_pool() != nullptr);

    // The skinned bar's tip bent a quarter turn about z through its root, every frame alike.
    std::vector<anim::JointMatrix> matrices(2);
    std::vector<InstanceJoints> runs(data.instances.size(), InstanceJoints{0, 0});
    for (u32 i = 0; i < data.instances.size(); ++i) {
      if (i < data.instance_joints.size() && data.instance_joints[i] == 2) runs[i] = {0, 2};
    }
    // The root's is the identity (the default); the tip's turns about (3, 1, 0): x' = 3 - (y - 1),
    // y' = 1 + (x - 3).
    matrices[1].rows[0] = Vec4{0.0f, -1.0f, 0.0f, 4.0f};
    matrices[1].rows[1] = Vec4{1.0f, 0.0f, 0.0f, -2.0f};
    matrices[1].rows[2] = Vec4{0.0f, 0.0f, 1.0f, 0.0f};

    CaptureChannels channels;
    CapturedFrame shot;
    for (u32 f = 0; f < 3; ++f) {
      FrameDesc frame;
      frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 14.0f});
      frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 1.5f, 0.0f});
      frame.frame_index = f;
      frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
      frame.instance_joints = std::span<const InstanceJoints>(runs.data(), runs.size());
      REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    }
    // The frame loop allocates nothing in a steady state (renderer.md, "The frame loop allocates
    // nothing"): two frames more to settle, then three counted, engine allocations and buffers.
    u64 allocations = 0;
    u64 buffers = 0;
    for (u32 f = 3; f < 8; ++f) {
      FrameDesc frame;
      frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 14.0f});
      frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 1.5f, 0.0f});
      frame.frame_index = 2;  // the captured frame's pose and time again
      frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
      frame.instance_joints = std::span<const InstanceJoints>(runs.data(), runs.size());
      const u64 a0 = mem::allocations_on_thread();
      const u64 b0 = gfx::buffers_created_on_thread();
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
      if (f >= 5) {
        allocations += mem::allocations_on_thread() - a0;
        buffers += gfx::buffers_created_on_thread() - b0;
      }
    }
    MESSAGE((side == 0 ? "runs" : "dense") << ": " << allocations << " allocations and " << buffers
                                           << " buffers over three settled frames");
    CHECK(allocations == 0);
    CHECK(buffers == 0);
    // And the frame the blocks are read back from is the captured one's again.
    {
      FrameDesc frame;
      frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 14.0f});
      frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 1.5f, 0.0f});
      frame.frame_index = 2;
      frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
      frame.instance_joints = std::span<const InstanceJoints>(runs.data(), runs.size());
      REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    }
    const Stats& stats = renderer.stats();
    const std::vector<u8> visible = read_back(device, scene.visible);
    const std::vector<u8> slots = read_back(device, scene.deform_slots);
    const std::vector<u8> pool = read_back(device, scene.deform_pool);
    const std::vector<u8> normals = read_back(device, scene.deform_normals);
    const std::vector<u8> motion = read_back(device, *renderer.motion_pool());
    REQUIRE(!visible.empty());
    REQUIRE(!slots.empty());
    REQUIRE(!pool.empty());
    REQUIRE(!motion.empty());
    const std::span<const gfx::DeformDesc> descs = scene.deform_descs();
    Frame& out = frames[side];
    for (u32 v = 0; v < scene.view_count(); ++v) {
      const ViewStats& view = stats.views[v];
      const u32 counts[k_visible_runs] = {view.visible_hw, view.visible_pass2,
                                          view.visible_sw + view.shadow_casters};
      for (u32 run = 0; run < k_visible_runs; ++run) {
        for (u32 e = 0; e < counts[run]; ++e) {
          const u32 entry = scene.visible_base(v, run) + e;
          u32 pair[2];
          std::memcpy(pair, visible.data() + u64{entry} * 8, 8);
          u32 slot = 0;
          std::memcpy(&slot, slots.data() + u64{entry} * 4, 4);
          const gfx::InstanceDesc* record = scene.instance_record(pair[0]);
          REQUIRE(record != nullptr);
          u32 kind = 0;
          if (record->deform != gfx::k_invalid_deform) {
            REQUIRE(record->deform < descs.size());
            const u32 stages = descs[record->deform].stages;
            kind = (stages & gfx::k_deform_stage_terrain) != 0 ? 1u
                   : (stages & gfx::k_deform_stage_flora) != 0 ? 2u
                   : (stages & gfx::k_deform_stage_skin) != 0  ? 4u
                                                               : 7u;
          }
          ++out.kinds[kind];
          ++out.entries;
          if (slot == gfx::k_no_pool_slot) continue;
          REQUIRE(kind != 0);  // a rigid entry never takes a block
          REQUIRE(pair[1] < data.lod.mesh.clusters.size());
          const u32 vertices = data.lod.mesh.clusters[pair[1]].vertex_count;
          REQUIRE(u64{slot + vertices} * 12 <= pool.size());
          Block block;
          block.key = (u64{v * k_visible_runs + run} << 32) | pair[0];
          block.cluster = pair[1];
          block.kind = kind;
          const u8* p = pool.data() + u64{slot} * 12;
          block.bytes.insert(block.bytes.end(), p, p + u64{vertices} * 12);
          if (!normals.empty() && scene.frame_normal_pool_address() != 0) {
            const u8* nrm = normals.data() + u64{slot} * 4;
            block.bytes.insert(block.bytes.end(), nrm, nrm + u64{vertices} * 4);
          }
          const u8* m = motion.data() + u64{slot} * 12;
          block.bytes.insert(block.bytes.end(), m, m + u64{vertices} * 12);
          out.blocks.push_back(std::move(block));
        }
      }
    }
    std::sort(out.blocks.begin(), out.blocks.end());
    MESSAGE((side == 0 ? "runs" : "dense")
            << ": " << out.entries << " entries, " << out.blocks.size() << " blocks; rigid "
            << out.kinds[0] << ", terrain " << out.kinds[1] << ", sway " << out.kinds[2]
            << ", skin " << out.kinds[4] << ", other " << out.kinds[7] << "; deform_entries "
            << stats.deform_entries);
  }
  // The scene holds every kind the case is about, on both sides.
  for (const Frame& f : frames) {
    CHECK(f.kinds[0] > 0);
    CHECK(f.kinds[1] > 0);
    CHECK(f.kinds[2] > 0);
    CHECK(f.kinds[4] > 0);
  }
  REQUIRE(frames[0].blocks.size() == frames[1].blocks.size());
  REQUIRE(!frames[0].blocks.empty());
  u32 differing = 0;
  u64 bytes = 0;
  for (u32 b = 0; b < frames[0].blocks.size(); ++b) {
    const Block& a = frames[0].blocks[b];
    const Block& c = frames[1].blocks[b];
    REQUIRE(a.key == c.key);
    REQUIRE(a.cluster == c.cluster);
    bytes += a.bytes.size();
    if (a.bytes != c.bytes) ++differing;
  }
  MESSAGE(frames[0].blocks.size() << " blocks compared, " << bytes << " bytes, " << differing
                                  << " differ");
  CHECK(differing == 0);
}
