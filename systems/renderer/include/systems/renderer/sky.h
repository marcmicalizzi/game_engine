#pragma once

// The sky in the renderer (docs/subsystems/renderer.md, "The sky"; ADR-0048). A scene that names a
// sky (`engine.scene.Sky`) is drawn under a physical atmosphere — the sky from the eye, the air
// between the eye and every surface, the sun's and the moon's light through it, an ambient term
// from the sky's own hemisphere, twilight, a moon with its phase and its light, stars — and exposed
// by a declared rule; a scene that names none draws exactly what it drew before, the stand-in sky
// and sun (lighting.h).
//
// **The split.** The *model* — the air's numbers, where the sun and the moon are, which stars there
// are — is a sky provider's (scene_gen/sky.h), a capability's content the renderer names nowhere:
// `SkyPass::create` looks the scene's provider up in the registry by name. What is here is drawing:
// the tables' buffers and passes (domain/gfx/shaders/sky_luts.slang), the frame's block
// (`gfx::SkyParams`), the star table's cells, and the exposure's tunables.
//
// **The sky's clock** (clocks.h; renderer.md, "One world clock, and the day's length"): the sky is
// evaluated at the frame's `FrameDesc::sky_time_s` — the scene's epoch (its `Terrain.time`) plus
// the host's offset (`--time-of-day`) plus the day's game seconds at the day's length
// (`--sun-rate`,
// `--day-length`, in real seconds) — and never at a moving terrain's surface time, so a dune
// time-lapse leaves the sun alone. The weather's wind record is read at the same hour, and the
// moon's month runs on it, so the sun's hour, the wind's day and the moon's phase are one clock's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/sky.h>
#include <domain/scene_gen/sky.h>

#include <cstddef>
#include <span>
#include <string>

namespace engine::renderer {

struct SceneData;
struct Camera;
class ViewSet;

// What a frame asks of the exposure beyond the scene's own rule (engine-view's `-`, `=` and `0`):
// stops added to the rule's, or a fixed exposure value that overrides it.
struct ExposureRequest {
  f32 compensation_ev = 0.0f;
  bool fixed = false;
  f32 ev100 = 15.0f;
};

// The frame's sky on the CPU: what the provider says at the frame's game time, and what the
// renderer decided from it.
struct FrameSky {
  bool active = false;
  f64 time_s = 0.0;  // the game time it was evaluated at
  scene_gen::SkyState state;
  bool moon = false;   // the scene's moon is on
  bool stars = false;  // and its stars
  // The directional light the cascaded shadow maps follow: the moon when the sun is below the
  // horizon and the moon above it, the sun otherwise.
  bool moon_key = false;
};

// The exposure's tunables (renderer.md, "Exposure"): stops added to every sky's exposure, and the
// rule's knee and slope below it. Read once a frame.
f64 sky_exposure_compensation_tunable();
f64 sky_exposure_knee_tunable();
f64 sky_exposure_slope_tunable();

// The star table's cell of a celestial direction: sky.slang's `sky_star_cell`, the same arithmetic.
u32 sky_star_cell(Vec3 celestial) noexcept;
// Each cell's list of the stars whose spot, out to `gfx::k_sky_star_reach`, can reach it:
// `cells` is `gfx::k_sky_star_cells + 1` offsets into `index`.
void build_star_cells(std::span<const scene_gen::Star> stars, Vector<u32>& cells,
                      Vector<u32>& index);
// A star's rgb irradiance in sun units: its magnitude's (the sun's is -26.74) times its colour.
Vec3 star_irradiance(const scene_gen::Star& star) noexcept;

class SkyPass {
 public:
  SkyPass() noexcept = default;
  ~SkyPass() { destroy(); }
  SkyPass(const SkyPass&) = delete;
  SkyPass& operator=(const SkyPass&) = delete;

  // Makes the scene's sky provider and the tables' buffers and pipelines, and uploads the star
  // table. Nothing for a scene with no sky (`active()` stays false). False, with `error`, when the
  // provider is not in this executable or refuses the entry.
  bool create(const gfx::Device& device, const SceneData& scene, gfx::ShaderLibrary& shaders,
              std::string* error);
  void destroy() noexcept;
  bool active() const noexcept { return device_ != nullptr; }

  // The provider at game time `time_s`.
  void evaluate(f64 time_s, FrameSky& out) const noexcept;
  // The provider's air, the same at every time; only while `active()` (light_reach.h, R450).
  const scene_gen::Atmosphere& air() const noexcept { return provider_.atmosphere(); }
  // The frame's block: the air, the lights, the eye, the views, the exposure and the tables'
  // addresses.
  void fill(const FrameSky& sky, const ViewSet& views, const Camera& camera,
            const ExposureRequest& exposure, gfx::SkyParams& out) const noexcept;
  // The frame's glow (W350; renderer.md, "A city's glow"): the provider's declared glow at the
  // frame's on-share, with the glow table's address; zeros, which every table reads as no glow, for
  // a sky with none and a frame whose lamps are off.
  void fill_glow(const FrameSky& sky, gfx::SkyGlow& out) const noexcept;
  // Whether the scene's sky declares a glow, so has the glow's table and two pipelines.
  bool has_glow() const noexcept { return provider_.glow() != nullptr; }

  // Whether the scene's two tables (transmittance, Psi_ms) have been built; the frame that builds
  // them says so, and `forget_frame_tables` takes it back if that frame never runs.
  bool tables_built() const noexcept { return tables_built_; }
  void set_tables_built() noexcept { tables_built_ = true; }

  // **The view, aerial and frame tables follow their inputs** (R284; renderer.md, "The sky's tables
  // follow their inputs"): whether this frame records them. They read nothing of the frame but its
  // block in front of the views — the air, the lights, the eye's height, the exposure, the flags,
  // the tables' addresses — and the scene's two tables, so a frame whose block is, byte for byte,
  // the one the last recording read would write the same bytes, and records none. The first frame
  // after `create` (a scene's sky made, or made again on a new device) and a frame that builds the
  // scene's two tables always record. True remembers `block` as what the tables hold from this
  // frame on, as `set_tables_built` does for the two: the caller records them in the same frame.
  // The frame's glow is one more input (W350): the same rule over its bytes.
  bool take_frame_tables(const gfx::SkyParams& block, const gfx::SkyGlow& frame_glow) noexcept;
  // A frame that took the tables and then never ran (its recording failed, or the queue refused
  // it) wrote none of them: the next frame records them whatever its block. The scene's two tables
  // are forgotten too (R394), since that frame may be the one that built them: nothing says which
  // frame did, a failed frame is rare, and building the two again writes the same bytes.
  void forget_frame_tables() noexcept {
    frame_tables_ = false;
    tables_built_ = false;
  }

  // The buffers the passes write and the resolve and the reference read.
  gfx::BufferResource transmittance;
  gfx::BufferResource multiscatter;
  gfx::BufferResource sky_view;
  gfx::BufferResource aerial;
  gfx::BufferResource frame;  // gfx::SkyFrame
  gfx::BufferResource star_list;
  gfx::BufferResource star_cells;
  gfx::BufferResource star_index;
  // The glow's table, `gfx::k_sky_glow_texels` float4s; made only for a sky that declares a glow.
  gfx::BufferResource glow;
  // sky_luts.slang's seven entry points; the two glow pipelines only for a sky with a glow.
  gfx::ComputePipeline transmittance_pipeline;
  gfx::ComputePipeline multiscatter_pipeline;
  gfx::ComputePipeline view_pipeline;
  gfx::ComputePipeline aerial_pipeline;
  gfx::ComputePipeline frame_pipeline;
  gfx::ComputePipeline glow_transfer_pipeline;
  gfx::ComputePipeline glow_pipeline;

  u32 star_count() const noexcept { return star_count_; }
  const scene::Sky& entry() const noexcept { return entry_; }

 private:
  const gfx::Device* device_ = nullptr;
  scene_gen::SkyProvider provider_;
  scene::Sky entry_;
  Vec3 ground_albedo_{};
  u32 star_count_ = 0;
  bool tables_built_ = false;
  // The bytes of the block in front of its views, which no table reads (sky_luts.slang), as the
  // last frame that recorded the three tables wrote them; valid once `frame_tables_` is set.
  static constexpr std::size_t k_table_inputs = offsetof(gfx::SkyParams, views);
  u8 table_inputs_[k_table_inputs] = {};
  gfx::SkyGlow glow_inputs_{};
  bool frame_tables_ = false;
};

}  // namespace engine::renderer
