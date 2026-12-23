#pragma once

// The footfalls a clip's marks give (docs/subsystems/contacts.md, "A footfall"): which of
// `anim::Clip::marks` a playhead passed between two ticks.

#include <core/base/types.h>
#include <domain/anim/clip.h>
#include <domain/anim/skeleton.h>

#include <schemas/contacts.h>
#include <span>
#include <string>

namespace engine::contacts {

/// Writes the indices of the marks the playhead passed in [`from_s`, `to_s`), in the order it
/// passed them, and returns how many (at most `out.size()` are written).
///
/// The times are the **unwrapped** playhead's, in the clip's seconds: with `loop` they keep growing
/// past the duration, and a mark is passed once a cycle. The interval is closed at its start and
/// open at its end, so ticks that follow one another pass every mark once, and a mark at 0 is
/// passed by the first tick and at every wrap. Without `loop` a mark is passed at its own time
/// alone.
///
/// A playhead that stands or goes back passes nothing. One that jumps more than a cycle passes the
/// last cycle's marks: a seek is not a run of steps. One further than 4e15 cycles from zero, where
/// an f64 is near the end of counting them one by one, passes nothing. No mark of a clip
/// whose duration is not finite is passed; one of zero or less is not looped.
u32 marks_passed(const anim::Clip& clip, f64 from_s, f64 to_s, bool loop,
                 std::span<u32> out) noexcept;

/// Puts an authored record's marks on `clip`, in place of any it has. False with `error` naming
/// the field, and the clip as it was: another clip's record, a joint `skeleton` does not have, a
/// time out of order or outside the clip.
bool mark_clip(const ClipFootfalls& record, const anim::Skeleton& skeleton, anim::Clip& clip,
               std::string* error);

}  // namespace engine::contacts
