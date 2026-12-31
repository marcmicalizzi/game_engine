#include <accumulation_pass.h>
#include <domain/gfx/sun_disc.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <motion_pass.h>
#include <renderer_log.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/sun_disc.h>

namespace engine::renderer {

namespace {

constexpr const char* k_sun_disc_choices[] = {"off", "on", "forced"};
tunables::Enum<SunDisc> sun_disc{
    "renderer.shadow.sun_disc", SunDisc::Off, k_sun_disc_choices,
    "A look, off until the owner has judged it: under a sky and traced shadows, the sun's and the "
    "moon's shadow rays go to a point of the disc that changes with the pixel and the frame, one "
    "ray as before, so a shadow softens with its caster's distance once the accumulation has "
    "settled it. on needs renderer.reconstruction.accumulation; forced samples without it, which "
    "is grain and a measurement's (renderer.md, A shadow that softens with distance; read at the "
    "load, so turning it on needs one; R455)"};

}  // namespace

SunDisc sun_disc_tunable() noexcept { return sun_disc.get(); }

void sun_disc_specialize(gfx::Specialization& spec, bool on) noexcept {
  if (on) spec.set(gfx::k_spec_sun_disc, 1u);
}

bool sun_disc_settles(const ResolvedSettings& resolved, bool resampled) noexcept {
  if (resolved.accumulation == Accumulation::Off || resolved.reconstruction_provider[0] != '\0' ||
      resolved.reconstruction_phases < 4u || resolved.accumulation_light_follow != 0u ||
      resolved.accumulation_light_moments > 0.0f) {
    return false;
  }
  if (resolved.accumulation == Accumulation::Mean) return true;
  return !resampled && resolved.accumulation_weight <= k_sun_disc_most_weight;
}

u32 sun_disc_whole_word(f32 offset_x, f32 offset_y) noexcept {
  return gfx::pack_sun_disc(offset_x + 0.5f, offset_y + 0.5f, gfx::k_sun_disc_whole_share);
}

u32 sun_disc_word(const SunDiscFrame& frame, SunDiscState& state) noexcept {
  if (frame.frames_since_reset == 0) {
    state.followed = 0;
    return 0u;
  }
  ++state.followed;
  const u64 cycle = frame.phases > 0 ? frame.phases : 1;
  const u64 grown = state.followed < cycle ? state.followed : cycle;
  const f32 opened = static_cast<f32>(grown) / static_cast<f32>(cycle);
  const f32 left = (k_sun_disc_closed_turn_px - frame.turn_px) /
                   (k_sun_disc_closed_turn_px - k_sun_disc_open_turn_px);
  const f32 calm = left >= 1.0f ? 1.0f : (left > 0.0f ? left : 0.0f);
  const f32 share = opened * calm * static_cast<f32>(gfx::k_sun_disc_whole_share) + 0.5f;
  return gfx::pack_sun_disc(frame.offset_x + 0.5f, frame.offset_y + 0.5f, static_cast<u32>(share));
}

f32 sun_disc_turn_px(const Camera& from, const Camera& to, u32 rows) noexcept {
  // The chord between the two directions: the angle to a part in 2000 at a tenth of a radian, and
  // exact at none, where an arc cosine in f32 is not.
  const f32 angle = length(camera_forward(to) - camera_forward(from));
  return to.fov_y > 0.0f ? angle * static_cast<f32>(rows) / to.fov_y : 0.0f;
}

// Once a view, from the frame's fill of the resolve's blocks (scene_renderer.cpp), where
// `resolve.mode` is set; the word is the frame's, chosen at its first view.
void SceneRenderer::fill_sun_disc(gfx::ResolveParams& resolve, const FrameDesc& frame, u32 view,
                                  f32 offset_x, f32 offset_y) {
  if (view == 0) {
    sun_disc_word_ = 0;
    // Turned on after the load it stays off: no pipeline of this renderer reads the word.
    const SunDisc mode = resolved_.shadows && sun_disc_on_ ? sun_disc_tunable() : SunDisc::Off;
    if (mode == SunDisc::Forced) {
      // With no accumulation there is no phase to follow: its own sequence by the frame's index.
      if (motion_ == nullptr)
        sample_offset(static_cast<u32>(frame.frame_index % 16u), offset_x, offset_y);
      sun_disc_word_ = sun_disc_whole_word(offset_x, offset_y);
      if (!sun_disc_state_.warned) {
        ENGINE_LOG_WARN(log_renderer, "the sun's disc is sampled with nothing to settle it",
                        log::field("setting", "renderer.shadow.sun_disc=forced, a measurement's"));
      }
      sun_disc_state_.warned = true;
    } else if (mode == SunDisc::On) {
      if (motion_ == nullptr || accumulation_ == nullptr ||
          !sun_disc_settles(resolved_, views_.resample())) {
        if (!sun_disc_state_.warned) {
          ENGINE_LOG_WARN(log_renderer, "the sun's disc is not sampled: nothing settles it",
                          log::field("needs", "renderer.reconstruction.accumulation on a view that "
                                              "is not resampled, with weight at most 0.25, "
                                              "light_follow off and light_moments 0"));
        }
        sun_disc_state_.warned = true;
      } else if (resolve.mode != static_cast<u32>(gfx::ResolveMode::Shaded)) {
        // A debug view: the accumulation does not draw it, so nothing would settle the sample.
      } else if (resolved_.accumulation == Accumulation::Mean) {
        sun_disc_word_ = sun_disc_whole_word(offset_x, offset_y);
      } else {
        SunDiscFrame at;
        at.frames_since_reset = accumulation_->followed() ? motion_->frames_since_reset() : 0;
        at.phases = motion_->phases();
        at.offset_x = offset_x;
        at.offset_y = offset_y;
        at.turn_px = sun_disc_state_.seen
                         ? sun_disc_turn_px(sun_disc_state_.last, frame.camera, height_)
                         : 0.0f;
        sun_disc_word_ = sun_disc_word(at, sun_disc_state_);
        sun_disc_state_.last = frame.camera;
        sun_disc_state_.seen = true;
      }
    }
  }
  resolve.sun_disc_word = sun_disc_word_;
}

}  // namespace engine::renderer
