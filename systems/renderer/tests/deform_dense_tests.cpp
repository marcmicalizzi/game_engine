// The deform and motion pools dispatched over the dense lists of the entries the allocator gave a
// block (`renderer.deform.dense`, R295; docs/experiments/deform-dispatch.md) write the bytes the
// runs' dispatches write, block for block: a scene of rigid, swaying, skinned and terrain entries
// drawn with the lists on and off, every block of every camera run and every cascade read back by
// the pair it holds, after the pools were filled with a sentinel, and the lists held to the
// entries their dispatches placed.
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

// The value the three pools are filled with before the compared frame: a block the frame does not
// write keeps it, and no position the pass writes is this float (about -6.3e18).
constexpr u32 k_sentinel = 0xDEADBEEFu;

// One placed entry of a run: its (view and run, or cascade; instance) key and cluster, its kind
// (the census's: 0 rigid, 1 terrain, 2 a swaying tree, 4 a skin, 7 anything else) and its block's
// bytes in the pool, the normal pool and (a camera run's) the motion pool, one after another.
struct Block {
  u64 key = 0;
  u32 cluster = 0;
  u32 kind = 0;
  std::vector<u8> bytes;
  bool operator<(const Block& o) const { return key != o.key ? key < o.key : cluster < o.cluster; }
};

struct Side {
  std::vector<Block> blocks;
  std::vector<u32> ids;  // the compared frame's id picture
  u32 entries = 0;       // camera runs' entries, placed or not
  u32 kinds[8] = {};
  u32 cascade_entries = 0;
  u32 cascade_blocks = 0;
  u32 unwritten = 0;  // placed blocks with a position word still the sentinel
  u32 lists = 0;      // dense lists read back and held to the placed entries (the list's side)
  bool maps = false;  // the frame drew the cascaded maps
};

// Fills a whole device buffer with `value`, the device idle before and after.
void fill(gfx::Device& device, const gfx::BufferResource& buffer, u32 value) {
  if (!buffer.buffer.valid() || buffer.size < 4) return;
  std::string error;
  const gfx::BufferHandle handle = buffer.buffer;
  const u64 size = buffer.size & ~u64{3};
  REQUIRE_MESSAGE(
      gfx::submit_immediate(
          device, [&](gfx::CommandList commands) { commands.fill_buffer(handle, 0, size, value); },
          &error),
      error);
}

// The word at byte `offset`, which the caller has bounded.
u32 raw_word(const std::vector<u8>& bytes, u64 offset) {
  u32 w = 0;
  std::memcpy(&w, bytes.data() + offset, 4);
  return w;
}
u32 word_at(const std::vector<u8>& bytes, u64 offset) {
  REQUIRE(offset + 4 <= bytes.size());
  return raw_word(bytes, offset);
}

// One side of the comparison: `desc` drawn under `shadows` with the list on or off, three frames,
// three more counted for allocations, then the pools filled with the sentinel and the compared
// frame drawn and read back.
void draw_side(gfx::Device& device, const SceneDesc& desc, ShadowMode shadows, bool dense,
               Side& out) {
  ScopedTunable dense_switch("renderer.deform.dense", dense ? "true" : "false");
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  REQUIRE(data.instances.size() >= 4);
  RenderSettings settings;
  settings.time_rate_live = true;  // the dunes are a terrain level, which the pool deforms
  settings.shadows = shadows;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(resolved.deform_pass);
  REQUIRE(resolved.terrain_levels);
  out.maps = resolved.csm;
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
  const auto frame_at = [&](u32 index) {
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 4.0f, 14.0f});
    frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 1.5f, 0.0f});
    frame.frame_index = index;
    frame.joints = std::span<const anim::JointMatrix>(matrices.data(), matrices.size());
    frame.instance_joints = std::span<const InstanceJoints>(runs.data(), runs.size());
    return frame;
  };

  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame shot;
  for (u32 f = 0; f < 3; ++f)
    REQUIRE_MESSAGE(renderer.capture(frame_at(f), channels, shot, &error), error);
  // The frame loop allocates nothing in a steady state (renderer.md, "The frame loop allocates
  // nothing"): two frames more to settle, then three counted, engine allocations and buffers.
  u64 allocations = 0;
  u64 buffers = 0;
  for (u32 f = 3; f < 8; ++f) {
    const FrameDesc frame = frame_at(2);  // the captured frame's pose and time again
    const u64 a0 = mem::allocations_on_thread();
    const u64 b0 = gfx::buffers_created_on_thread();
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    if (f >= 5) {
      allocations += mem::allocations_on_thread() - a0;
      buffers += gfx::buffers_created_on_thread() - b0;
    }
  }
  MESSAGE(std::string(dense ? "dense" : "runs") << ": " << allocations << " allocations and "
                                                << buffers << " buffers over three settled frames");
  CHECK(allocations == 0);
  CHECK(buffers == 0);
  // **Every block the compared frame names is one it wrote**: the three pools are filled with the
  // sentinel first, so a block the dispatch skipped cannot keep the other side's bytes, which a
  // second scene on the same device may be handed back at the same offsets.
  device.wait_idle();
  fill(device, scene.deform_pool, k_sentinel);
  fill(device, scene.deform_normals, k_sentinel);
  fill(device, *renderer.motion_pool(), k_sentinel);
  REQUIRE_MESSAGE(renderer.capture(frame_at(2), channels, shot, &error), error);
  device.wait_idle();
  out.ids.assign(shot.ids.begin(), shot.ids.end());

  const std::vector<u8> visible = read_back(device, scene.visible);
  const std::vector<u8> slots = read_back(device, scene.deform_slots);
  const std::vector<u8> pool = read_back(device, scene.deform_pool);
  const std::vector<u8> normals = read_back(device, scene.deform_normals);
  const std::vector<u8> motion = read_back(device, *renderer.motion_pool());
  const std::vector<u8> args[k_visible_runs] = {read_back(device, scene.draw_args[0]),
                                                read_back(device, scene.draw_args[1]),
                                                read_back(device, scene.sw_args)};
  const std::vector<u8> shadow_args = read_back(device, scene.shadow_args);
  REQUIRE(!visible.empty());
  REQUIRE(!slots.empty());
  REQUIRE(!pool.empty());
  REQUIRE(!motion.empty());
  const bool with_normals = !normals.empty() && scene.frame_normal_pool_address() != 0;
  const std::span<const gfx::DeformDesc> descs = scene.deform_descs();
  const u32 count_index = resolved.vertex_path ? 1u : 0u;
  const u32 capacity = scene.run_capacity();

  // Entry `entry` of the whole list, under `key`: its kind counted, its block kept when placed.
  // Returns whether it was placed.
  const auto take = [&](u32 entry, u64 key, bool camera) {
    const u32 instance = word_at(visible, u64{entry} * 8);
    const u32 cluster = word_at(visible, u64{entry} * 8 + 4);
    const u32 slot = word_at(slots, u64{entry} * 4);
    const gfx::InstanceDesc* record = scene.instance_record(instance);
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
    if (camera) {
      ++out.kinds[kind];
      ++out.entries;
    } else {
      ++out.cascade_entries;
    }
    if (slot == gfx::k_no_pool_slot) return false;
    REQUIRE(kind != 0);  // a rigid entry never takes a block
    REQUIRE(cluster < data.lod.mesh.clusters.size());
    const u32 vertices = data.lod.mesh.clusters[cluster].vertex_count;
    REQUIRE(u64{slot + vertices} * 12 <= pool.size());
    Block block;
    block.key = key | instance;
    block.cluster = cluster;
    block.kind = kind;
    const u8* p = pool.data() + u64{slot} * 12;
    block.bytes.insert(block.bytes.end(), p, p + u64{vertices} * 12);
    bool unwritten = false;
    for (u32 w = 0; w < vertices * 3; ++w)
      unwritten = unwritten || raw_word(pool, u64{slot} * 12 + u64{w} * 4) == k_sentinel;
    if (with_normals) {
      REQUIRE(u64{slot + vertices} * 4 <= normals.size());
      const u8* nrm = normals.data() + u64{slot} * 4;
      block.bytes.insert(block.bytes.end(), nrm, nrm + u64{vertices} * 4);
    }
    if (camera) {  // the motion pool runs over the camera's runs, not the cascades'
      REQUIRE(u64{slot + vertices} * 12 <= motion.size());
      const u8* m = motion.data() + u64{slot} * 12;
      block.bytes.insert(block.bytes.end(), m, m + u64{vertices} * 12);
      for (u32 w = 0; w < vertices * 3; ++w)
        unwritten = unwritten || raw_word(motion, u64{slot} * 12 + u64{w} * 4) == k_sentinel;
    } else {
      ++out.cascade_blocks;
    }
    out.unwritten += unwritten ? 1u : 0u;
    out.blocks.push_back(std::move(block));
    return true;
  };
  // A dense list read back from behind the slots, held to the entries its dispatch placed.
  const auto check_list = [&](u32 dispatch, u32 first, std::vector<u32>& placed) {
    const u64 region = scene.deform_dense_offset(dispatch, first);
    const u32 listed = word_at(slots, region);
    std::vector<u32> list(listed);
    for (u32 i = 0; i < listed; ++i)
      list[i] = word_at(slots, region + gfx::k_deform_dense_header + u64{i} * 4);
    std::sort(list.begin(), list.end());
    std::sort(placed.begin(), placed.end());
    CAPTURE(dispatch);
    CHECK(listed == placed.size());
    CHECK(list == placed);
    ++out.lists;
  };

  for (u32 run = 0; run < k_visible_runs; ++run) {
    std::vector<u32> placed;
    for (u32 v = 0; v < scene.view_count(); ++v) {
      // The count the pool pass reads: the run's count word, as the renderer points at it.
      const u64 at = scene.args_offset(v) + (run == 2 ? 0u : u64{count_index} * 4);
      const u32 count = std::min(word_at(args[run], at), capacity);
      for (u32 e = 0; e < count; ++e) {
        const u32 entry = scene.visible_base(v, run) + e;
        if (take(entry, u64{v * k_visible_runs + run} << 32, true)) placed.push_back(entry);
      }
    }
    if (dense) check_list(run, scene.visible_base(0, run), placed);
  }
  if (out.maps) {
    REQUIRE(!shadow_args.empty());
    std::vector<u32> placed;
    const u32 cascades = renderer.shadow_cascades().count;
    for (u32 c = 0; c < cascades; ++c) {
      const u64 at = scene.shadow_args_offset(c) + u64{count_index} * 4;
      const u32 count = std::min(word_at(shadow_args, at), capacity);
      for (u32 e = 0; e < count; ++e) {
        const u32 entry = scene.cascade_base(c) + e;
        if (take(entry, u64{scene.view_count() * k_visible_runs + c} << 32, false))
          placed.push_back(entry);
      }
    }
    if (dense) check_list(k_visible_runs, scene.cascade_base(0), placed);
  }
  std::sort(out.blocks.begin(), out.blocks.end());
  MESSAGE(std::string(dense ? "dense" : "runs")
          << std::string(out.maps ? ", the maps" : ", no maps") << ": " << out.entries
          << " camera entries, " << out.cascade_entries << " cascade entries, " << out.blocks.size()
          << " blocks (" << out.cascade_blocks << " the cascades'); rigid " << out.kinds[0]
          << ", terrain " << out.kinds[1] << ", sway " << out.kinds[2] << ", skin " << out.kinds[4]
          << ", other " << out.kinds[7] << "; " << out.unwritten << " blocks unwritten, "
          << out.lists << " lists held to their placed entries");
}

}  // namespace

// **The list is the default** (R302, 2026-12-03): a renderer whose caller names no setting
// dispatches both pools over the placed entries. The case below names both states, so this is the
// one that says which a frame gets.
TEST_CASE("renderer: the pools are dispatched over the dense list by default") {
  tunables::Tunable* dense = tunables::find("renderer.deform.dense");
  REQUIRE(dense != nullptr);
  std::string by_default;
  dense->append_default(by_default);
  CHECK(by_default == "true");
}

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

  // The frame's own shadows first (traced where the device traces, the maps where it does not),
  // then the maps where the first did not draw them, so the cascades' list is compared on every
  // tier.
  bool maps_compared = false;
  for (const ShadowMode shadows : {ShadowMode::Auto, ShadowMode::Cascaded}) {
    if (shadows == ShadowMode::Cascaded && maps_compared) break;
    CAPTURE(static_cast<u32>(shadows));
    Side sides[2];
    draw_side(device, desc, shadows, false, sides[0]);
    draw_side(device, desc, shadows, true, sides[1]);
    REQUIRE(sides[0].maps == sides[1].maps);
    maps_compared = maps_compared || sides[0].maps;
    // The scene holds every kind the case is about, on both sides, and every block it reads was
    // written by the compared frame.
    for (const Side& s : sides) {
      CHECK(s.kinds[0] > 0);
      CHECK(s.kinds[1] > 0);
      CHECK(s.kinds[2] > 0);
      CHECK(s.kinds[4] > 0);
      CHECK(s.unwritten == 0);
      if (s.maps) CHECK(s.cascade_blocks > 0);
    }
    CHECK(sides[1].lists == (sides[1].maps ? k_visible_runs + 1 : k_visible_runs));
    REQUIRE(sides[0].blocks.size() == sides[1].blocks.size());
    REQUIRE(!sides[0].blocks.empty());
    u32 differing = 0;
    u64 bytes = 0;
    for (u32 b = 0; b < sides[0].blocks.size(); ++b) {
      const Block& a = sides[0].blocks[b];
      const Block& c = sides[1].blocks[b];
      REQUIRE(a.key == c.key);
      REQUIRE(a.cluster == c.cluster);
      bytes += a.bytes.size();
      if (a.bytes != c.bytes) ++differing;
    }
    MESSAGE(sides[0].blocks.size()
            << " blocks compared, " << bytes << " bytes, " << differing << " differ");
    CHECK(differing == 0);
    // The picture the pools draw: the same ids, pixel for pixel (the fault W147 mended drew a
    // tree torn when a run's pool went unfilled; renderer.md, "The pool's arguments").
    REQUIRE(sides[0].ids.size() == sides[1].ids.size());
    REQUIRE(!sides[0].ids.empty());
    u32 pixels_differing = 0;
    for (usize i = 0; i + 2 < sides[0].ids.size(); i += 3)
      pixels_differing +=
          std::memcmp(sides[0].ids.data() + i, sides[1].ids.data() + i, 3 * sizeof(u32)) != 0 ? 1u
                                                                                              : 0u;
    MESSAGE(pixels_differing << " pixels named differently");
    CHECK(pixels_differing == 0);
  }
}
