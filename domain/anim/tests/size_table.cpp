// Size table for domain/anim (ADR-0019). A pose's channels are plain math types the math module
// already pins; what is pinned here is what crosses a boundary.
#include <core/base/size_table.h>
#include <domain/anim/clip.h>
#include <domain/anim/skeleton.h>
#include <domain/anim/standard_skeleton.h>

using namespace engine;

// The skinning matrix is a GPU record: `deform.slang` reads an array of these through a device
// address, so its layout is the shader contract. Three float4 rows, 48 bytes, no fourth row —
// a skinning matrix is affine for every joint of every pose, and the row that is always
// (0, 0, 0, 1) would be a quarter of an array uploaded per instance per frame.
ENGINE_EXPECT_SIZE(48, 4, anim::JointMatrix);

// One record per keyframe track; a clip of a hundred joints has three hundred of them, and they
// are walked in order while sampling.
ENGINE_EXPECT_SIZE(20, 4, anim::Track);

// One record per morph weight track. It is its own record rather than a fourth `Track` channel
// because a weight key is `channel_count` floats wide — as wide as the rig — and neither the
// `joint` field nor the one-byte `components` field could carry that; sharing `Clip::times` and
// `Clip::values` is what keeps a clip two arrays either way. A face rig has a handful of these
// against hundreds of `Track`s, so 24 bytes buys clarity at no measurable footprint.
ENGINE_EXPECT_SIZE(24, 4, anim::WeightTrack);

// One per footfall of a clip (S176), two for a walk's cycle: a time and a joint. Walked once a
// tick for each clip that is playing and has any.
ENGINE_EXPECT_SIZE(8, 4, anim::ClipMark);

// The per-joint offsets of a retarget, one per target joint: a source index, the source's bind
// rotation inverse and translation, and the target's own bind transform.
ENGINE_EXPECT_SIZE(72, 4, anim::RetargetJoint);
