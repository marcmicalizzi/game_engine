// What a frame writes for the card and copies back, by path (roadmap R227;
// docs/subsystems/renderer.md, "What a frame writes for the card and copies back"): the counter,
// the record's block and the summary's arithmetic, with no device. The device's side, a frame's
// count against what it wrote, is in motion_tests.cpp beside the fixtures that deform and move.
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/scene_renderer.h>

#include <doctest/doctest.h>

#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// The record as its file's line, read back strictly as a reader of the file would.
scene::FrameRecord through_json(const scene::FrameRecord& record) {
  const std::string text = write_json(schema::to_json(record), JsonWriteOptions{.pretty = false});
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord back;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(back, json, ctx));
  REQUIRE(ctx.ok());
  return back;
}

// A frame with a GPU span whose paths counted 1, 2, 4, ... times `unit` bytes in the enum's order,
// so a figure that summed a wrong path, or landed under a wrong name, is another number.
FrameStats counted(u64 unit) {
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 1.0;
  stats.gpu.transfer.counted = true;
  for (u32 p = 0; p < k_transfer_paths; ++p)
    stats.gpu.transfer.bytes[p] = unit << p;
  return stats;
}

}  // namespace

TEST_CASE("frame transfer: the switch is off by default, and off counts nothing") {
  tunables::Tunable* tunable = tunables::find("renderer.frame.transfer");
  REQUIRE(tunable != nullptr);
  CHECK_FALSE(frame_transfer_tunable());
  TransferCounter counter;
  counter.arm(false);
  counter.add(TransferPath::Poses, 100);
  const FrameTransferCounts taken = counter.take();
  CHECK_FALSE(counter.on());
  CHECK_FALSE(taken.counted);
  CHECK(taken.written() == 0u);
}

TEST_CASE("frame transfer: a take is the bytes since the take before it, each under its path") {
  TransferCounter counter;
  counter.arm(true);
  counter.add(TransferPath::Poses, 100);
  counter.add(TransferPath::Poses, 20);
  counter.add(TransferPath::Streamed, 7);
  counter.add(TransferPath::Statistics, 3);
  const FrameTransferCounts first = counter.take();
  CHECK(first.counted);
  CHECK(first.at(TransferPath::Poses) == 120u);
  CHECK(first.written() == 120u);  // the staged bytes are a sum of their own
  CHECK(first.staged() == 7u);
  CHECK(first.copied_back() == 3u);
  counter.add(TransferPath::Lights, 5);
  const FrameTransferCounts second = counter.take();
  CHECK(second.counted);  // still on
  CHECK(second.written() == 5u);
  CHECK(second.staged() == 0u);
  CHECK(second.copied_back() == 0u);
  counter.add(TransferPath::Lights, 5);
  counter.arm(true);  // a renderer made again starts over
  CHECK(counter.take().written() == 0u);
}

TEST_CASE("frame transfer: the record carries the block through its file, and none when off") {
  const scene::FrameRecord record = through_json(frame_record(counted(1), 0, 0, 0.0));
  REQUIRE(record.gpu_frame.has_value());
  REQUIRE(record.gpu_frame->transfer.has_value());
  const scene::FrameTransfer& t = *record.gpu_frame->transfer;
  CHECK(t.poses == 1u);
  CHECK(t.deform == 2u);
  CHECK(t.motion == 4u);
  CHECK(t.instances == 8u);
  CHECK(t.params == 16u);
  CHECK(t.lights == 32u);
  CHECK(t.streamed == 64u);
  CHECK(t.fields == 128u);
  CHECK(t.statistics == 256u);
  CHECK(t.pages == 512u);
  CHECK(t.textures == 1024u);
  CHECK(t.captures == 2048u);
  CHECK(t.written == 63u);
  CHECK(t.staged == 192u);
  CHECK(t.copied_back == 3840u);

  // Counted and nothing written is a block of zeros; not counted is a null field.
  const scene::FrameRecord still = through_json(frame_record(counted(0), 0, 0, 0.0));
  REQUIRE(still.gpu_frame.has_value());
  REQUIRE(still.gpu_frame->transfer.has_value());
  CHECK(still.gpu_frame->transfer->written == 0u);
  FrameStats off = counted(1);
  off.gpu.transfer = FrameTransferCounts{};
  const scene::FrameRecord plain = through_json(frame_record(off, 0, 0, 0.0));
  REQUIRE(plain.gpu_frame.has_value());
  CHECK_FALSE(plain.gpu_frame->transfer.has_value());
  // A frame whose span did not come back has no `gpu_frame` to carry it.
  FrameStats lost = counted(1);
  lost.gpu.valid = false;
  CHECK_FALSE(frame_record(lost, 0, 0, 0.0).gpu_frame.has_value());
}

TEST_CASE("frame transfer: a record written before the block still reads") {
  // A FrameGpu version 5 record's `gpu_frame`: every field it wrote, no `transfer`.
  const std::string text =
      R"({"repeat":0,"frame":3,"gpu_frame":{"span_ms":20.4,"untimed_ms":0.1,"calibrated":true,)"
      R"("queued_ms":0.2,"elsewhere_ms":0,"wait_split":true,"wait_gpu_ms":1,"wait_before_ms":0,)"
      R"("wait_late_ms":0,"idle_ms":0.3,"starved_ms":0,"first_ns":12345,)"
      R"("zones_ns":{"added":["cull"],"name":[0],"gap_ns":[10],"ns":[1000],"dropped":0}}})";
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord record;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(record, json, ctx));
  REQUIRE(ctx.ok());
  REQUIRE(record.gpu_frame.has_value());
  CHECK(record.gpu_frame->first_ns == 12345);
  CHECK_FALSE(record.gpu_frame->transfer.has_value());
}

TEST_CASE("frame transfer: the summary is each frame's median across its repeats, by figure") {
  // Four frames of three repeats. Frame f counts f + 1 times the unit; the repeats differ by one
  // unit either side, so each frame's median is its middle repeat's. In no order of the file's.
  Vector<scene::FrameRecord> records;
  const u64 offset[3] = {11, 9, 10};
  for (u32 r = 0; r < 3; ++r) {
    for (u32 f = 4; f-- > 0;)
      records.push_back(frame_record(counted((f + 1) * offset[r]), r, f, 0.0));
  }
  CameraPath path;
  scene::FlythroughSummary summary;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 4, 3, path,
                   summary);
  REQUIRE(summary.transfer.has_value());
  CHECK(summary.transfer->records == 12u);
  // The frames' medians are 10, 20, 30 and 40 units, whose median is 25: every figure's, times its
  // path's weight, so a figure missing from the summary's table or crossed with another fails here
  // by its name.
  struct Weighed {
    const char* name;
    scene::Percentiles scene::FlythroughTransfer::*figure;
    f64 weight;
  };
  using Block = scene::FlythroughTransfer;
  const Weighed figures[] = {
      {"written", &Block::written, 63.0},       {"poses", &Block::poses, 1.0},
      {"deform", &Block::deform, 2.0},          {"motion", &Block::motion, 4.0},
      {"instances", &Block::instances, 8.0},    {"params", &Block::params, 16.0},
      {"lights", &Block::lights, 32.0},         {"staged", &Block::staged, 192.0},
      {"streamed", &Block::streamed, 64.0},     {"fields", &Block::fields, 128.0},
      {"copied_back", &Block::copied_back, 3840.0},
      {"statistics", &Block::statistics, 256.0}, {"pages", &Block::pages, 512.0},
      {"textures", &Block::textures, 1024.0},   {"captures", &Block::captures, 2048.0},
  };
  for (const Weighed& figure : figures) {
    CAPTURE(figure.name);
    const scene::Percentiles& found = (*summary.transfer).*figure.figure;
    CHECK(found.median == doctest::Approx(25.0 * figure.weight));
    CHECK(found.max == doctest::Approx(40.0 * figure.weight));
  }

  // A path written on one frame alone: its median is zero and its most is not.
  for (scene::FrameRecord& record : records)
    record.gpu_frame->transfer->streamed = record.frame == 2 ? 5000u : 0u;
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 4, 3, path,
                   summary);
  REQUIRE(summary.transfer.has_value());
  CHECK(summary.transfer->streamed.median == doctest::Approx(0.0));
  CHECK(summary.transfer->streamed.max == doctest::Approx(5000.0));

  // One record without the block is left out of its frame's median; none with it is no block.
  records[0].gpu_frame->transfer.reset();
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 4, 3, path,
                   summary);
  REQUIRE(summary.transfer.has_value());
  CHECK(summary.transfer->records == 11u);
  for (scene::FrameRecord& record : records)
    record.gpu_frame.reset();
  summarize_frames(std::span<const scene::FrameRecord>(records.data(), records.size()), 4, 3, path,
                   summary);
  CHECK_FALSE(summary.transfer.has_value());
}
