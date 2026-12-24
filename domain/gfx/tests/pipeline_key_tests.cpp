// Which compile a request asks the driver for (pipeline_batch.h, `PipelineCreation::key`; gfx.md,
// "Which compile it was"; roadmap T417): the key changes with everything the driver is given and
// with nothing else. The key is a pure function of a request, so no device is opened;
// pipeline_log_tests.cpp holds it on real creations.
#include "../src/pipeline_recorder.h"

#include <doctest/doctest.h>

#include <string>
#include <string_view>

using namespace engine;
using gfx::detail::pipeline_request_key;
using gfx::detail::PipelineRequest;

namespace {

constexpr u64 k_spirv[3] = {0x1111, 0x2222, 0x3333};

u64 key_of(const PipelineRequest& request) { return pipeline_request_key(request, k_spirv, 0); }

PipelineRequest compute_request() {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Compute;
  r.module = gfx::ShaderModuleHandle(u64{0x10});
  r.layout = gfx::PipelineLayoutHandle(u64{0x20});
  r.entries[0] = "main";
  r.specialization.set(3, 1).set(7, 0);
  r.layout_hash = 0x4444;
  r.push_constant_bytes = 16;
  r.shader = "resolve";
  r.entry = "main";
  return r;
}

PipelineRequest graphics_request() {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Graphics;
  r.graphics.vertex = gfx::ShaderModuleHandle(u64{0x10});
  r.graphics.fragment = gfx::ShaderModuleHandle(u64{0x11});
  r.graphics.layout = gfx::PipelineLayoutHandle(u64{0x20});
  r.graphics.color_format = gfx::Format::R8G8B8A8Unorm;
  r.graphics.depth_format = gfx::Format::D32Sfloat;
  r.entries[0] = "vs_main";
  r.entries[1] = "fs_main";
  return r;
}

PipelineRequest mesh_request() {
  PipelineRequest r;
  r.kind = gfx::PipelineKind::Mesh;
  r.mesh.task = gfx::ShaderModuleHandle(u64{0x10});
  r.mesh.mesh = gfx::ShaderModuleHandle(u64{0x11});
  r.mesh.fragment = gfx::ShaderModuleHandle(u64{0x12});
  r.mesh.layout = gfx::PipelineLayoutHandle(u64{0x20});
  r.mesh.color_format = gfx::Format::R8G8B8A8Unorm;
  r.mesh.depth_format = gfx::Format::D32Sfloat;
  r.entries[0] = "task_main";
  r.entries[1] = "mesh_main";
  r.entries[2] = "fs_main";
  return r;
}

// Every key of the list apart from every other.
void check_distinct(const Vector<u64>& keys) {
  for (u32 a = 0; a < keys.size(); ++a) {
    for (u32 b = a + 1; b < keys.size(); ++b) {
      CAPTURE(a);
      CAPTURE(b);
      CHECK(keys[a] != keys[b]);
    }
  }
}

}  // namespace

TEST_CASE("pipeline key: one specialization word apart is another compile, the same is the same") {
  const PipelineRequest base = compute_request();
  CHECK(key_of(base) == key_of(compute_request()));

  Vector<u64> keys;
  keys.push_back(key_of(base));
  PipelineRequest changed = compute_request();
  changed.specialization.set(7, 1);  // the value of one constant
  keys.push_back(key_of(changed));
  changed = compute_request();
  changed.specialization.ids[1] = 8;  // the same value under another id
  keys.push_back(key_of(changed));
  changed = compute_request();
  changed.specialization.set(9, 0);  // one constant more
  keys.push_back(key_of(changed));
  changed = compute_request();
  changed.specialization = {};
  keys.push_back(key_of(changed));
  check_distinct(keys);

  // What lies past `count` is given to nobody.
  changed = compute_request();
  changed.specialization.ids[5] = 77;
  changed.specialization.values[5] = 77;
  CHECK(key_of(changed) == key_of(base));
}

// **The room a table has is in no key** (R501): these two were read off the build whose limit was
// 32, the day it went to 64. A limit moved again leaves them; a change to what the key is made of
// moves them, and is then the reason to read them again.
TEST_CASE("pipeline key: the limit on the constants is no part of a creation's key") {
  PipelineRequest compute = compute_request();
  PipelineRequest drawn = graphics_request();
  for (u32 i = 0; i < 23; ++i) {  // as many as the fullest pipeline of the renderer sets
    compute.specialization.set(100 + i, i);
    drawn.graphics.specialization.set(100 + i, i);
  }
  CHECK(gfx::pipeline_key_text(key_of(compute)).view() == "db86ef9fca9aa3cf");
  CHECK(gfx::pipeline_key_text(key_of(drawn)).view() == "25fe9c72c02d4125");
}

TEST_CASE("pipeline key: a name, a handle and a destination are not the driver's to see") {
  const PipelineRequest base = compute_request();
  PipelineRequest other = compute_request();
  other.shader = "a debug name";
  other.entry = "another";
  other.module = gfx::ShaderModuleHandle(u64{0x99});  // the same bytes in another module
  other.layout = gfx::PipelineLayoutHandle(u64{0x98});
  gfx::ComputePipeline out;
  other.compute_out = &out;
  other.spirv_bytes = 5;
  other.begin_ns = 7;
  other.after_first_frame = true;
  other.reloaded = true;
  other.queued = true;
  other.cache_only = true;  // asks the same pipeline of the cache alone
  CHECK(key_of(other) == key_of(base));

  PipelineRequest drawn = graphics_request();
  drawn.graphics.vertex = gfx::ShaderModuleHandle(u64{0x97});
  drawn.graphics.fragment = gfx::ShaderModuleHandle(u64{0x96});
  drawn.graphics.layout = gfx::PipelineLayoutHandle(u64{0x95});
  CHECK(key_of(drawn) == key_of(graphics_request()));
}

TEST_CASE("pipeline key: the module's bytes, the entry, the layout and the device's bits count") {
  const PipelineRequest base = compute_request();
  Vector<u64> keys;
  keys.push_back(key_of(base));
  const u64 edited[3] = {0x1112, 0x2222, 0x3333};
  keys.push_back(pipeline_request_key(base, edited, 0));
  PipelineRequest changed = compute_request();
  changed.entries[0] = "main2";
  keys.push_back(key_of(changed));
  changed = compute_request();
  changed.layout_hash = 0x4445;
  keys.push_back(key_of(changed));
  changed = compute_request();
  changed.push_constant_bytes = 20;
  keys.push_back(key_of(changed));
  keys.push_back(pipeline_request_key(base, k_spirv, gfx::detail::k_key_micromaps));
  keys.push_back(pipeline_request_key(base, k_spirv, gfx::detail::k_key_statistics));
  check_distinct(keys);

  // A compute request has one stage: the other two words are nobody's.
  const u64 one_stage[3] = {k_spirv[0], 0, 0};
  CHECK(pipeline_request_key(base, one_stage, 0) == key_of(base));
}

TEST_CASE("pipeline key: every field of a graphics and a mesh description counts") {
  Vector<u64> keys;
  const auto add_graphics = [&keys](auto&& change) {
    PipelineRequest r = graphics_request();
    change(r);
    keys.push_back(key_of(r));
  };
  add_graphics([](PipelineRequest&) {});
  add_graphics([](PipelineRequest& r) { r.entries[0] = "vs_other"; });
  add_graphics([](PipelineRequest& r) { r.entries[1] = "fs_other"; });
  add_graphics([](PipelineRequest& r) { r.graphics.fragment = {}; });
  add_graphics([](PipelineRequest& r) { r.graphics.color_format = gfx::Format::R8G8B8A8Srgb; });
  add_graphics([](PipelineRequest& r) { r.graphics.depth_format = gfx::Format::D16Unorm; });
  add_graphics([](PipelineRequest& r) { r.graphics.cull = gfx::CullMode::Back; });
  add_graphics([](PipelineRequest& r) { r.graphics.depth_test = true; });
  add_graphics([](PipelineRequest& r) { r.graphics.depth_write = true; });
  add_graphics([](PipelineRequest& r) { r.graphics.depth_compare = gfx::CompareOp::Less; });
  add_graphics([](PipelineRequest& r) { r.graphics.blend = gfx::BlendMode::Alpha; });
  add_graphics([](PipelineRequest& r) { r.graphics.specialization.set(7, 1); });
  add_graphics([](PipelineRequest& r) { r.layout_hash = 0x4445; });

  const auto add_mesh = [&keys](auto&& change) {
    PipelineRequest r = mesh_request();
    change(r);
    keys.push_back(key_of(r));
  };
  add_mesh([](PipelineRequest&) {});
  add_mesh([](PipelineRequest& r) { r.entries[0] = "task_other"; });
  add_mesh([](PipelineRequest& r) { r.entries[1] = "mesh_other"; });
  add_mesh([](PipelineRequest& r) { r.entries[2] = "fs_other"; });
  add_mesh([](PipelineRequest& r) { r.mesh.task = {}; });
  add_mesh([](PipelineRequest& r) { r.mesh.fragment = {}; });
  add_mesh([](PipelineRequest& r) { r.mesh.color_format = gfx::Format::R8G8B8A8Srgb; });
  add_mesh([](PipelineRequest& r) { r.mesh.depth_format = gfx::Format::D16Unorm; });
  add_mesh([](PipelineRequest& r) { r.mesh.cull = gfx::CullMode::Back; });
  add_mesh([](PipelineRequest& r) { r.mesh.depth_test = true; });
  add_mesh([](PipelineRequest& r) { r.mesh.depth_write = true; });
  add_mesh([](PipelineRequest& r) { r.mesh.depth_compare = gfx::CompareOp::Less; });
  add_mesh([](PipelineRequest& r) { r.layout_hash = 0x4445; });
  check_distinct(keys);

  // A depth-only pipeline has no fragment stage, whatever entry its description still names.
  PipelineRequest depth_only = graphics_request();
  depth_only.graphics.fragment = {};
  PipelineRequest renamed = depth_only;
  renamed.entries[1] = "fs_other";
  CHECK(key_of(renamed) == key_of(depth_only));
}

TEST_CASE("pipeline key: written as sixteen hexadecimal digits") {
  CHECK(gfx::pipeline_key_text(0).view() == "0000000000000000");
  CHECK(gfx::pipeline_key_text(0x0123456789abcdefull).view() == "0123456789abcdef");
  CHECK(gfx::pipeline_key_text(~u64{0}).view() == "ffffffffffffffff");
}
