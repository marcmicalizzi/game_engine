// A clip's footfalls (docs/subsystems/contacts.md, "A footfall"): what a playhead passes, and the
// marks an author states.
#include <core/containers/vector.h>
#include <domain/contacts/footfall.h>

#include <doctest/doctest.h>

#include <limits>
#include <string>

using namespace engine;
using namespace engine::contacts;

namespace {

anim::Skeleton two_feet() {
  anim::Skeleton skeleton;
  skeleton.resize(3);
  skeleton.names[0] = "hips";
  skeleton.names[1] = "foot_r";
  skeleton.names[2] = "foot_l";
  skeleton.parents[1] = 0;
  skeleton.parents[2] = 0;
  return skeleton;
}

// A one-second cycle, the right foot at its start and the left at its middle.
anim::Clip walk() {
  anim::Clip clip;
  clip.name = "walk";
  clip.duration = 1.0f;
  clip.joint_count = 3;
  REQUIRE(clip.add_mark(1, 0.0f));
  REQUIRE(clip.add_mark(2, 0.5f));
  return clip;
}

}  // namespace

TEST_CASE("contacts: ticks that follow one another pass every mark once") {
  const anim::Clip clip = walk();
  // Tick lengths that divide the cycle and that do not, so a mark lies on a tick's edge and off it.
  for (const f64 tick : {1.0 / 60.0, 0.125, 0.1, 0.3, 0.7}) {
    Vector<u32> feet;
    f64 from = 0.0;
    while (from < 10.0) {
      const f64 to = from + tick;
      u32 out[4] = {};
      const u32 passed = marks_passed(clip, from, to, true, out);
      REQUIRE(passed <= 4u);
      for (u32 i = 0; i < passed; ++i)
        feet.push_back(clip.marks[out[i]].joint);
      from = to;
    }
    // Two a second, and the last tick may reach one or two past the tenth.
    CHECK(feet.size() >= 20u);
    CHECK(feet.size() <= 22u);
    for (u32 i = 0; i < feet.size(); ++i)
      CHECK(feet[i] == (i % 2u == 0u ? 1u : 2u));
  }
}

TEST_CASE("contacts: a playhead that stands - goes back or jumps") {
  const anim::Clip clip = walk();
  u32 out[4] = {};
  CHECK(marks_passed(clip, 0.0, 0.0, true, out) == 0u);
  CHECK(marks_passed(clip, 2.0, 1.0, true, out) == 0u);
  // A seek over a hundred cycles is one cycle's steps.
  CHECK(marks_passed(clip, 0.25, 100.25, true, out) == 2u);
  // Without the loop a mark is passed at its own time alone.
  CHECK(marks_passed(clip, 0.25, 100.25, false, out) == 1u);
  CHECK(out[0] == 1u);
  CHECK(marks_passed(clip, 1.0, 2.0, false, out) == 0u);
  // More marks than room: all counted, and none written past the end.
  u32 one[1] = {7u};
  CHECK(marks_passed(clip, 0.0, 1.0, true, one) == 2u);
  CHECK(one[0] == 0u);
  // A clip nobody marked.
  anim::Clip bare;
  bare.duration = 1.0f;
  CHECK(marks_passed(bare, 0.0, 10.0, true, out) == 0u);
  // More cycles than can be counted one by one: nothing, and an answer.
  CHECK(marks_passed(clip, 1.0e17, 1.0e17 + 64.0, true, out) == 0u);
  anim::Clip instant;
  instant.duration = 1.0e-30f;
  REQUIRE(instant.add_mark(0, 0.0f));
  CHECK(marks_passed(instant, 0.0, 1.0, true, out) == 0u);
  // A cycle with no end, or no length at all.
  instant.duration = std::numeric_limits<f32>::infinity();
  CHECK(marks_passed(instant, 0.0, 1.0, true, out) == 0u);
  instant.duration = std::numeric_limits<f32>::quiet_NaN();
  CHECK(marks_passed(instant, 0.0, 1.0, false, out) == 0u);
}

TEST_CASE("contacts: an author's marks go on the clip by the joint's name - or are refused") {
  const anim::Skeleton skeleton = two_feet();
  anim::Clip clip = walk();
  ClipFootfalls record;
  record.clip = "walk";
  FootfallMark mark;
  mark.time_s = 0.2f;
  mark.joint = "foot_l";
  record.marks.push_back(mark);
  mark.time_s = 0.7f;
  mark.joint = "foot_r";
  record.marks.push_back(mark);
  std::string error;
  REQUIRE_MESSAGE(mark_clip(record, skeleton, clip, &error), error);
  REQUIRE(clip.marks.size() == 2u);
  CHECK(clip.marks[0].joint == 2u);
  CHECK(clip.marks[0].time == 0.2f);
  CHECK(clip.marks[1].joint == 1u);

  const auto refused = [&](const ClipFootfalls& bad, std::string_view field) {
    anim::Clip kept = clip;
    CHECK_FALSE(mark_clip(bad, skeleton, kept, &error));
    CHECK(std::string_view(error).substr(0, field.size()) == field);
    CHECK(kept.marks.size() == 2u);
  };
  ClipFootfalls bad = record;
  bad.clip = "run";
  refused(bad, "clip:");
  bad = record;
  bad.marks[1].joint = "foot_x";
  refused(bad, "marks[1].joint:");
  bad = record;
  bad.marks[1].time_s = 0.1f;
  refused(bad, "marks[1].time_s:");
  bad = record;
  bad.marks[1].time_s = 1.5f;
  refused(bad, "marks[1].time_s:");
}
