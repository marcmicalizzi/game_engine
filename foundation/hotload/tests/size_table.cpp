// Size table for foundation/hotload (ADR-0019). These are the module ABI's structs: a module built
// against one layout and a host built against another must never meet, so a change here is a
// change of `k_abi_version` (module_abi.h) in the same commit. From ABI 4 a change may only append
// (a module built against `k_abi_oldest` still loads), so every struct below keeps its prefix.
#include <core/base/size_table.h>
#include <foundation/hotload/module_abi.h>

#include <cstddef>

using namespace engine;

ENGINE_EXPECT_SIZE(8, 4, hotload::View);
ENGINE_EXPECT_SIZE(4, 4, hotload::FieldRef);
ENGINE_EXPECT_SIZE(48, 8, hotload::Value);
// ABI 2 added the game runner's five services (136); ABI 3 the ten through which a game acts on the
// world (props, the walker, sound), 80 bytes of function pointers after them (216); ABI 4 the HUD's
// elements and the graphics state, four more (248); ABI 5 the seven actor entries and the ground
// query, eight more (312); ABI 6 the HUD's images and fonts, two more (328); ABI 8 the aligned
// placement and the ground sample, two more (344); ABI 9 an actor's shape — its morph weights, its
// scale and its channels' names — three more (368). A module built against 3 reads the first 216,
// one against 4 the first 248, one against 5 the first 312, one against 6 or 7 the first 328, one
// against 8 the first 344. ABI 10 what a module can ask the world — the two casts, the water at a
// point and the supports near one — four more (400); one against 9 reads the first 368. ABI 11 an
// actor's animation detail and its clips — the tier bias, the clips' names and durations and the
// seek — three more after ABI 10's (424 = 400 + 3 × 8); one against 10 reads the first 400. ABI 13
// the doors — the nearest, one by its key and a toggle — three more (448 = 424 + 3 × 8); one
// against 11 or 12 reads the first 424. ABI 13's second line (W151, before 13 shipped) the wind —
// its state, a set and a gust — three more (472 = 448 + 3 × 8); a module of the doors' 13 reads
// the first 448.
ENGINE_EXPECT_SIZE(472, 8, hotload::HostApi);
// The wind: two words and four f64 (the mean, the direction, the gust's level and the speed) (40).
ENGINE_EXPECT_SIZE(40, 8, hotload::WindState);
// ABI 13's structs, each led by its size. A door: two words, its u64 key, the f64 hinge, four
// words (heading open, the angle, the angle it opens to, a reserved word) (56). The interact's
// question: two words and the door (64).
ENGINE_EXPECT_SIZE(56, 8, hotload::DoorState);
ENGINE_EXPECT_SIZE(64, 8, hotload::DoorRequest);
// ABI 10's structs, each led by its size. A cast's answer: two words, the f64 point, the normal,
// the distance and six words (72). The water at a point: two words, the f64 level, the depth, the
// velocity and three words (40). A support: the f64 point, `up`, the size, the distance and seven
// words (72, `k_support_v10_size`; written at the query's `support_size` stride, as far as it
// reaches). ABI 12 appended the limb's axis, a reserved word and the piece's u64 name (96 = 72 + 12
// + 4 + 8); the prefix may not move. The query: six words, the records' pointer and two words (40).
ENGINE_EXPECT_SIZE(72, 8, hotload::CastHit);
ENGINE_EXPECT_SIZE(40, 8, hotload::WaterSample);
ENGINE_EXPECT_SIZE(96, 8, hotload::Support);
static_assert(offsetof(hotload::Support, along) == hotload::k_support_v10_size);
ENGINE_EXPECT_SIZE(40, 8, hotload::SupportQuery);
// ABI 4's structs, each led by its own size so it can grow the way the table does: an element is
// 56 bytes of fixed fields and the text's pointer and length; the graphics state is six words, five
// 24-byte names (the longest present mode, "fifo-latest-ready", is 17) and four 96-byte reasons; a
// request four words and four names. ABI 6 appended to the element the font, the letter spacing,
// the shadow's offset and colour and a reserved word (96; ABI 4's 72 is `k_hud_element_v4_size`),
// and added the image: four words, the offset, the size, the four borders, the tint, `visible`, the
// path's pointer and length.
ENGINE_EXPECT_SIZE(96, 8, hotload::HudElement);
ENGINE_EXPECT_SIZE(72, 8, hotload::HudImage);
static_assert(offsetof(hotload::HudElement, font) == hotload::k_hud_element_v4_size,
              "ABI 6's fields follow ABI 4's element, which is k_hud_element_v4_size long");
// ABI 14 (R400) appended the white to both: a 24-byte name and its degree, and to the state whether
// a request may move it (528 + 32, 112 + 28). The prefixes are what modules of ABI 4 to 13 pass.
// ABI 15 (R496) appended the accumulation: to the state its 24-byte name, whether a request may
// move it and a 96-byte reason (560 + 124), to the request the name (140 + 24). Modules of ABI 14
// pass the prefixes.
ENGINE_EXPECT_SIZE(684, 4, hotload::GraphicsState);
ENGINE_EXPECT_SIZE(164, 4, hotload::GraphicsRequest);
static_assert(offsetof(hotload::GraphicsState, accumulation) == hotload::k_graphics_state_v14_size,
              "ABI 15's fields follow ABI 14's state, which is k_graphics_state_v14_size long");
static_assert(offsetof(hotload::GraphicsState, accumulation_movable) == 584);
static_assert(offsetof(hotload::GraphicsState, accumulation_reason) == 588);
static_assert(offsetof(hotload::GraphicsRequest, accumulation) ==
                  hotload::k_graphics_request_v14_size,
              "ABI 15's fields follow ABI 14's request, which is k_graphics_request_v14_size long");
static_assert(offsetof(hotload::GraphicsState, white) == hotload::k_graphics_state_v4_size,
              "ABI 14's fields follow ABI 4's state, which is k_graphics_state_v4_size long");
static_assert(offsetof(hotload::GraphicsRequest, white) == hotload::k_graphics_request_v4_size,
              "ABI 14's fields follow ABI 4's request, which is k_graphics_request_v4_size long");
// ABI 5: an actor as the host keeps it, led by its size: two words, the f64 position, eight
// four-byte fields, the pose hash and a 64-byte clip name (136, `k_actor_state_v5_size`, what a
// module built against ABI 5 to 7 passes as its size). ABI 8 appended the orientation: `up`, the
// tilt, the clamp flag and a reserved word (160, `k_actor_state_v8_size`). ABI 9 appended the
// shape: the scale and the morph channel count (168). The prefixes may not move.
ENGINE_EXPECT_SIZE(168, 8, hotload::ActorState);
static_assert(offsetof(hotload::ActorState, up) == hotload::k_actor_state_v5_size,
              "ABI 8's fields follow ABI 5's ActorState, which is k_actor_state_v5_size long");
static_assert(offsetof(hotload::ActorState, scale) == hotload::k_actor_state_v8_size,
              "ABI 9's fields follow ABI 8's ActorState, which is k_actor_state_v8_size long");
// ABI 9: an actor's morph channels, led by its size: four words (size, index in, count out, a
// reserved word) and the borrowed name's pointer and length.
ENGINE_EXPECT_SIZE(32, 8, hotload::MorphInfo);
// ABI 11: one of an actor's clips, led by its size: four words (size, index in, count out, a
// reserved word), the duration and a reserved word, and the borrowed name's pointer and length.
ENGINE_EXPECT_SIZE(40, 8, hotload::ClipInfo);
// ABI 8: the ground under a point, led by its size: two words, the f64 height, the normal and a
// reserved word.
ENGINE_EXPECT_SIZE(32, 8, hotload::GroundSample);
// ABI 7: where a load is, handed to `game_loading`, led by its size: six words, three u64 (bytes,
// items, elapsed) and the stage's and detail's pointers. The table did not grow.
ENGINE_EXPECT_SIZE(64, 8, hotload::GameLoadProgress);
ENGINE_EXPECT_SIZE(16, 8, hotload::ModuleContext);
ENGINE_EXPECT_SIZE(24, 8, hotload::Export);
ENGINE_EXPECT_SIZE(56, 8, hotload::ModuleDesc);
