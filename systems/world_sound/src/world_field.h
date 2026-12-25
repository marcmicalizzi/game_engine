#pragma once

// The world's sound inside the stage (S112; world_sound.h, docs/subsystems/world_sound.md, "The
// wind in the trees and at the ears"): the crowns the host's canopy table names, the beds the rest
// merge into by power, and the ears' two voices, each a shaped-noise voice of the mixer
// (domain/audio/noise_voice.h) re-described every tick from the frame's wind. Internal to the
// module: the stage owns one and hands it the listener, the mixer's frame and the tick.

#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <domain/audio/mixer.h>
#include <systems/world_sound/world_sound.h>

#include <atomic>

namespace engine::world_sound {

// The tunables' values, read once when the stage opens.
struct FieldConfig {
  u32 crowns = 6;
  u32 beds = 8;
  u32 max_crowns = 8192;
  f64 reach_m = 2000.0;
  u32 refresh_hz = 8;
  f64 reference_db = 105.0;
  f64 ears_db = -26.0;
  f64 ears_side_db = 4.0;
  f64 calm_m_s = 0.5;
  f64 floor_db = 10.0;
  f64 ceiling_db = -12.0;
  bool turbulence = true;
  // The path (S114; path.h): the air's temperature and humidity, the ground's factor, and whether
  // the path's terms are taken at all (off: S112's spreading alone, for a comparison).
  f64 temperature_c = 20.0;
  f64 humidity_pct = 70.0;
  f64 ground_g = 1.0;
  bool path = true;
  // One kind of voice heard alone (`audio.world.solo`): 0 all, 1 crowns, 2 beds, 3 the ears, and
  // since S113 4 streams, 5 falls, 6 the surf.
  u32 solo = 0;
  // Running water and the surf (S113; water_field.cpp): the voices of each kind and the sources a
  // refresh keeps.
  u32 streams = 4;
  u32 falls = 4;
  u32 surfs = 3;
  u32 max_water = 4096;
  f64 water_reach_m = 800.0;  // a stream or a stretch of surf past this is not summed
  // A surf record whose bound is under the floor less 20 dB is skipped (`audio.world.surf_cull`).
  bool surf_cull = true;
  f64 surf_near_m = 160.0;  // S128: where a joined line of surf takes over from its rows
  // **The water capped at the gather** (S127; `StageConfig::gather_cap`): past `max_water` records
  // sent, the snapshot keeps what `compute` would keep and nothing else. Off: every record copied,
  // S122's snapshot, the reference the case holds the cap to.
  bool gather_cap = true;
};
FieldConfig field_config_from_tunables() noexcept;
// The water's tunables (S113, `audio.world.streams` and its neighbours; water_field.cpp).
void water_config_from_tunables(FieldConfig& config) noexcept;
// The surf's envelope's mean over a period, which the envelope is divided by (water_field.cpp).
f64 surf_envelope_mean() noexcept;

class WorldField {
 public:
  WorldField() = default;
  ~WorldField() { finish(); }
  WorldField(const WorldField&) = delete;
  WorldField& operator=(const WorldField&) = delete;
  // Sizes every array; nothing after allocates. `mixer` outlives the field.
  void open(audio::Mixer* mixer, u32 tick_hz, const FieldConfig& config);
  bool is_open() const noexcept { return mixer_ != nullptr; }
  // **The refresh off the frame's thread** (S122): the job system whose Efficiency pool computes a
  // refresh from its snapshot (null: computed on the tick's own thread when it is taken). The
  // result is the same either way and applied at the same tick. A change waits for a refresh in
  // flight first.
  void set_jobs(jobs::JobSystem* jobs) noexcept;
  // Waits for a refresh in flight and for every job the field has queued, stale ones included (the
  // stage closing, reopening, or a job system let go: nothing may call into the field after).
  void finish() noexcept;
  // **The last session let go** (S127: a stage reopened): `finish`, then the mixer forgotten, the
  // voices and the counts cleared, so a stage reopened without the world (or `Off`) neither ticks a
  // field over the last session's mixer nor reports the last session's voices. `open` sets it up
  // again; the job system is kept.
  void release() noexcept;
  // Settles the refresh in flight only: a queued one is computed here, one a worker runs is waited
  // for; a stale job still queued behind the pool's other work is not waited for, since it finds
  // nothing queued and returns (the stage going silent mid-session; `finish` still waits for it
  // before the field goes).
  void settle() noexcept;
  // No refresh is queued or being computed (S122's cases wait on it before an apply's tick).
  bool refresh_settled() const noexcept {
    const u32 s = state_.load(std::memory_order_acquire);
    return s != 1u && s != 2u;
  }
  void set_canopy(const CanopySource& canopy) noexcept { canopy_ = canopy; }
  void set_shelter(const ShelterSource& shelter) noexcept { shelter_ = shelter; }
  void set_wind(const WorldWind& wind) noexcept { wind_ = wind; }
  void set_flow(const FlowSource& flow) noexcept { flow_ = flow; }
  void set_surf(const SurfSource& surf) noexcept { surf_ = surf; }
  // One tick: a refresh when it is due, then every voice described. `frame` is the mixer's frame
  // (the corner of the listener's cell); `frame_moved` places every world voice again in it.
  void tick(const WorldPos& listener, const Vec3& forward, const WorldPos& frame,
            bool frame_moved) noexcept;
  // Every world voice stopped (the stage goes silent).
  void stop_all() noexcept;

  const WorldStats& stats() const noexcept { return stats_; }
  u32 voice_count() const noexcept { return static_cast<u32>(voices_.size()); }
  WorldVoiceInfo voice(u32 i) const noexcept {
    return i < voices_.size() ? voices_[i].info : WorldVoiceInfo{};
  }

  // The wind 10 m up at a place of the world, by the sway's arguments (S112): the live mean and
  // direction under the scene's turbulence with the forced gust over it, or the scene's own wind.
  f64 wind10_at(f64 x, f64 z, Vec2& to, f64& z0) const noexcept;
  // The mean wind 10 m up at the sky's hour, with no gust (S121: what carries the head's
  // turbulence past the listener).
  f64 wind10_mean() const noexcept;

 private:
  struct Voice {
    WorldVoiceKind kind = WorldVoiceKind::None;
    audio::VoiceHandle voice;
    u64 key = 0;    // a crown's identity (its place, hashed); a bed's sector; an ear's side
    WorldPos at{};  // where it sounds (a bed: a point the listener's direction gives)
    Crown crown{};  // a crown voice's crown, as the last refresh sent it
    f32 spread = 0.0f;
    f32 sent_tone_hz = 0.0f;
    f32 sent_lowpass_hz = 0.0f;  // the ears' low-pass after the bands (S121)
    audio::NoiseParams sent{};
    bool has_sent = false;
    bool needs_place = false;  // a move the ring refused: placed again on the next tick (L3)
    WorldVoiceInfo info;
    // This tick's description before the world's ceiling (`tick`'s two passes).
    f64 bands[9] = {};
    f64 tone_hz = 0.0;
    // An ear's buffeting this tick (S121): a factor on its gains alone, after the ceiling and the
    // floor, which both read the bands' mean. One for every other voice.
    f64 buffet = 1.0;
    // A crown voice's path (S114): what the path leaves of each band, as the last refresh found it.
    f64 path[8] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0};
  };
  // **A bed's share of the crowns** at a refresh, in `k_bed_rings` rings of distance so the bed
  // hears the gust where its power comes from at each (S114: a gust front crosses a wide wood, and
  // a bed that sampled one place stood almost still): each band's power at the listener per (U10 /
  // 5)^3 after the path, the needles' tone, and where the power comes from.
  struct BedRing {
    f64 band[8] = {};
    f64 tone[8] = {};           // the needles' tone power, by the band whose path it takes
    f64 needle_weight = 0.0;    // the needle class's tone power before the path
    f64 needle_weight_d = 0.0;  // ... x 1 / d, for its mean
    f64 needle_loglaw = 0.0;    // ... x its crowns' log law
    f64 px = 0.0, pz = 0.0, total = 0.0;  // power-weighted place, for the gust
    i64 count = 0;                        // crowns in it: what was taken out leaves an exact zero
  };
  static constexpr u32 k_bed_rings = 3;
  struct Bed {
    BedRing ring[k_bed_rings];
    f64 total = 0.0;
    i64 count = 0;
    f64 dx = 0.0, dz = 0.0;  // power-weighted unit directions from the listener
    // Running water and the surf (S113): the band powers at the listener after the path of every
    // stretch, fall and stretch of surf not heard as a voice of its own (the surf at its mean over
    // a period). The wind does not move them.
    f64 water[8] = {};
    f64 water_total = 0.0;
    i64 water_count = 0;
  };
  // **A water source at a refresh** (S113; water_field.cpp): its kind, identity and place, its
  // band powers at the listener after the path (the surf's at its mean), and what its voice needs
  // between refreshes.
  struct WaterSource {
    WorldVoiceKind kind = WorldVoiceKind::Stream;
    u64 key = 0;
    WorldPos at{};  // where its voice sounds: a stretch's nearest point, a fall's foot, the break
    f32 spread = 0.0f;
    f64 band[8] = {};
    f64 total = 0.0;       // the sum of `band`: what choosing ranks by, times `rank`
    f64 rank = 1.0;        // S128: under one for a joined line of surf (`surf_rank`)
    f64 dist = 0.0;        // from the listener, as `take_water` ranks it when the table is full
    f64 trickle = 0.0;     // the share of a stream's power heard as separate bubbles
    f64 bubbles_hz = 0.0;  // their rate
    f64 path[8] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0};  // a bubble takes its own band's
    f64 period_s = 0.0;                                      // the surf's
    f64 arrival_s = 0.0;
    f64 phase_spread = 0.0;  // S128: the share of the period its crests arrive over (0: one crest)
  };
  // A water voice's own between ticks: the bubbles' clock and the next resonator.
  struct WaterVoice {
    WaterSource source{};
    f64 next_bubble_s = 0.0;
    u32 resonator = 0;
    u32 rng = 1;
  };
  // **How much of a path runs under canopy** (S114): leaf area by sector and ring of distance round
  // the listener, a refresh's, each bin's cover the share of a closed canopy its leaf area makes.
  static constexpr u32 k_cover_sectors = 16;
  static constexpr u32 k_cover_rings = 15;

  // **A refresh in three parts** (S122; world_sound.md, "The refresh off the frame's thread"):
  // `gather` on the tick's thread takes what the host's tables send and the shelter into the
  // snapshot and starts `compute` (on a worker, or here with no job system) unless the snapshot is
  // the last one's; `compute` reads the snapshot and nothing else the tick writes, and writes the
  // result; `apply`, on the tick's thread at the gather's tick plus `refresh_lag_`, puts the
  // result on the voices and the beds, waiting (counted) only when the worker is late.
  void gather(const WorldPos& listener) noexcept;
  void compute() noexcept;
  void apply() noexcept;
  static void run_job(void* self) noexcept;
  u64 snapshot_hash() const noexcept;
  // A crown's power at the listener per (U10 / 5)^3, band by band after the path, and its tone's
  // power before the path; the sum of `band` is what choosing ranks by. False past the reach.
  bool crown_power(const Crown& c, const WorldPos& listener, f64 law, f64 (&band)[8],
                   f64 (&path)[8], f64& tone) const noexcept;
  // The same for a point `dx`, `dy`, `dz` from the listener heard no nearer than `least`.
  void point_power(const Crown& c, f64 dx, f64 dy, f64 dz, f64 least, f64 law, f64 (&band)[8],
                   f64 (&path)[8], f64& tone) const noexcept;
  // The share of a path along the ground from the listener to `dx`, `dz` that runs under canopy,
  // in metres, from the refresh's cover.
  f64 canopy_path_m(f64 dx, f64 dz) const noexcept;
  // Into the beds `compute` makes (`beds_next_`), which `apply` makes the tick's.
  void add_to_bed(const Crown& c, const WorldPos& listener, f64 law, const f64 (&band)[8],
                  const f64 (&path)[8], f64 tone, f64 sign) noexcept;
  // A crown sent by the canopy table: kept while there is room, then only in place of a farther
  // one (M1 of S112's review), so the table's order never loses the tree over the listener.
  void take(const Crown& c) noexcept;
  // Placed in `frame` again (a moved frame, a moved bed, or a move the ring refused).
  void place(Voice& v, const WorldPos& frame) noexcept;
  // `lowpass_hz` above 0 passes the voice through the low-pass after its bands (S121: the ears).
  void describe(Voice& v, const f64 (&band_power)[9], f64 tone_hz, f64 extra, bool two_d, f32 pan,
                u64 seed, u8 priority, const WorldPos& frame, f64 lowpass_hz = 0.0) noexcept;
  void silence(Voice& v) noexcept;
  // ---- running water and the surf (S113; water_field.cpp) -----------------------------------
  // At a refresh, after the crowns: the flow and surf tables visited, each source's power at the
  // listener through its path, everything into its sector's bed, then the loudest of each kind
  // chosen (3 dB of hysteresis) and taken out of its bed again by the same arithmetic.
  void refresh_water(const WorldPos& listener) noexcept;
  // The snapshot's stretch and surf record as `refresh_water` costs them (the sinks' bodies).
  void cost_stretch(const Stretch& st, const WorldPos& listener) noexcept;
  void cost_surf(const Surf& su, const WorldPos& listener) noexcept;
  // **What a source is before its path** (S127): everything `cost_stretch` and `cost_surf` decide
  // without the path's terms — whether the source is taken at all, where it sounds, its power
  // before the path, its distance and its key, the very arithmetic the costs run, since they call
  // these. `screen_stretch` answers whether `take_water` would be handed it with a power (a stretch
  // that passes holds at least the cull's power, and the path never takes a band to zero within
  // the reach); `screen_surf` answers 0 not seen (out of reach, or culled: counted in `culled`), 1
  // seen with no power (`surf_seen` counts it, `take_water` refuses it), 2 seen and taken.
  bool screen_stretch(const Stretch& st, const WorldPos& listener, WaterSource& s,
                      f64& power) const noexcept;
  u32 screen_surf(const Surf& su, const WorldPos& listener, WaterSource& s, f64& power,
                  u64& culled) const noexcept;
  // **The gather's water** (S127; world_sound.md, "The water capped at the gather"): a record the
  // flow or surf table sends. Up to `max_water` records sent, copied as S122 copied them; at the
  // next, `cap_snapshot` screens what is held, and from then on each record is screened and kept
  // by `keep_water`, `take_water`'s rule slot for slot, so the snapshot holds what `compute` would
  // keep, in the order it would hold it, and the counts it would make.
  void gather_stretch(const Stretch& st) noexcept;
  void gather_surf(const Surf& su) noexcept;
  void cap_snapshot() noexcept;
  void keep_water(f64 dist, u64 key, const Stretch* st, const Surf* su) noexcept;
  // On the tick's thread at `apply`: the water's voices given the sources `compute` chose.
  void apply_water() noexcept;
  void take_water(const WaterSource& s) noexcept;
  void add_water_to_bed(const WaterSource& s, const WorldPos& listener, f64 sign) noexcept;
  // **The path's eight bands** (S114) from a source `dx`, `dy`, `dz` from the listener at `height`
  // over its ground: the air over the whole path, the forest over its share under canopy, the
  // ground's term; 1 a band with `audio.world.path` off. A crown's and the water's alike.
  void path_terms(f64 dx, f64 dy, f64 dz, f64 height, f64 (&path)[8]) const noexcept;
  // Every tick: each water voice's bands (the surf's envelope at the water's clock), and the
  // bubbles a trickle's voice strikes.
  void tick_water(const WorldPos& frame, bool frame_moved) noexcept;
  void strike_bubbles(Voice& v, WaterVoice& w, f64 now_s, f64 dt) noexcept;
  // Each kind's power at the listener summed over the ticks (after the hold), for the summary's
  // levels by kind: what a listening run reads without soloing each kind in turn.
  void account_levels() noexcept;

 public:
  // The mean level of each kind over the ticks so far, dB SPL (-1000: never heard): crowns,
  // beds (all), beds' water, the ears, streams, falls, surf; and the ticks on which the streams
  // and falls stood over the wind's own (the crowns, the ears and the beds' wind).
  static constexpr u32 k_level_kinds = 7;
  f64 mean_level_db(u32 kind) const noexcept;
  u64 water_over_wind_ticks() const noexcept { return water_over_wind_; }
  u64 level_ticks() const noexcept { return level_ticks_; }

 private:
  bool water_voice(const Voice& v) const noexcept {
    return v.kind == WorldVoiceKind::Stream || v.kind == WorldVoiceKind::Fall ||
           v.kind == WorldVoiceKind::Surf;
  }

  audio::Mixer* mixer_ = nullptr;
  FieldConfig config_{};
  u32 tick_hz_ = 240;
  u64 ticks_ = 0;
  u32 refresh_every_ = 30;
  CanopySource canopy_{};
  ShelterSource shelter_{};
  f64 shelter_share_ = 1.0;    // the ears' share of the open wind, from the last refresh
  f64 ears_lowpass_hz_ = 0.0;  // the ears' low-pass corner this tick (S121)
  f64 ears_ramp_gain_ = 1.0;   // what the mixer's ramp takes of the buffeting, given back
  // The head's turbulence's clock (S121): the world's less the travel down the wind over the head's
  // mean speed, summed from the listener's last place and time.
  f64 ears_tau_s_ = 0.0;
  f64 ears_time_s_ = 0.0;
  WorldPos ears_at_{};
  bool ears_clock_ = false;
  WorldWind wind_{};
  Vector<Crown> crowns_;      // the last refresh's crowns
  Vector<f64> crown_static_;  // each one's power at the listener per (U10 / 5)^3, from the refresh
  Vector<u64> crown_key_;     // each one's identity, its place hashed
  Vector<f64> crown_dist_;    // each one's distance from the listener, as `take` ranks it
  Vector<u32> far_heap_;      // once full: the kept crowns as a heap, the farthest on top
  WorldPos taking_at_{};      // the listener a refresh's `take` measures from
  Vector<Voice> voices_;      // crowns, then beds, then the two ears
  Vector<Bed> beds_;
  Vector<u64> chosen_;  // the crowns chosen as voices of their own, by key
  WorldPos last_listener_{};
  bool has_listener_ = false;
  WorldStats stats_{};
  f64 shape_[3][8] = {};      // each class's band shape, powers summing to one
  f64 class_power_[3] = {};   // each class's anchor as a power
  f64 air_db_m_[8] = {};      // the air's absorption a metre at each band's centre (S114)
  f64 foliage_db_m_[8] = {};  // Hoover's term a metre under canopy at each band's centre
  f64 cover_[k_cover_sectors][k_cover_rings] = {};  // leaf area, then the cover's share
  f64 cover_run_[k_cover_sectors][k_cover_rings + 1] =
      {};  // metres under canopy to each ring's start
  // Running water and the surf (S113): the tables, a refresh's sources, the farthest-first heap
  // once full, and each water voice's own (parallel to the voices from `water_first_`).
  FlowSource flow_{};
  SurfSource surf_{};
  Vector<WaterSource> water_;
  Vector<u32> water_heap_;
  Vector<WaterVoice> water_voices_;
  u32 water_first_ = 0;
  f64 surf_shape_mean_ = 1.0;  // the surf envelope's mean over a period, for its normalisation
  f64 cull_power_ = 0.0;       // a stretch under this before its path is not taken (floor - 20 dB)
  f64 level_sum_[k_level_kinds] = {};
  u64 level_ticks_ = 0;
  u64 water_over_wind_ = 0;

  // ---- the refresh off the frame's thread (S122) ----------------------------------------------
  // **The snapshot**: what `compute` reads besides the crowns `gather` took (`crowns_`,
  // `crown_key_`, `crown_dist_`) and the field's constants. Written only by `gather`, read only by
  // `compute`; `apply` comes before the next `gather`, so the two never meet.
  static constexpr u32 k_max_crown_voices = 32;
  static constexpr u32 k_max_water_voices = 16;  // a kind
  // A water source the capped snapshot keeps (S127): `take_water`'s ranking, and its record.
  struct WaterSlot {
    f64 dist = 0.0;
    u64 key = 0;
    u32 index = 0;  // into the snapshot's `stretches` or `surf`
    bool surf = false;
  };
  struct Snapshot {
    WorldPos listener{};
    f64 z0 = 0.03;
    f64 shelter = 1.0;
    u64 chosen[k_max_crown_voices] = {};    // the crowns chosen now, for the hysteresis
    u64 water[3][k_max_water_voices] = {};  // each water kind's voices' sources now
    Vector<Stretch> stretches;              // as the flow table sent them (capped: kept ones)
    Vector<Surf> surf;                      // as the surf table sent them (capped: kept ones)
    // **Capped** (S127): past `max_water` records sent, `slots` names the sources `take_water`
    // would keep, in the order it would hold them, and the three counts are the ones `compute`
    // would make over everything sent; a record of `stretches` or `surf` no slot names is dead.
    bool capped = false;
    Vector<WaterSlot> slots;
    u64 sent = 0;       // records the two tables sent this gather
    u64 dropped = 0;    // capped: sent past `max_water` (`res_water_dropped_`)
    u64 culled = 0;     // capped: surf culled before costing (`res_surf_culled_`)
    u64 surf_seen = 0;  // capped: surf in reach (`res_surf_seen_`)
    u64 hash = 0;
  };
  Snapshot snap_;
  Vector<u32> gather_heap_;  // `keep_water`'s farthest-first heap once the slots are full
  // **The result**: the crowns and water sources chosen, each picked crown and its path, the beds
  // (`beds_next_`, swapped in at `apply`), and what the refresh counted.
  u64 next_crowns_[k_max_crown_voices] = {};
  Crown next_crown_[k_max_crown_voices] = {};
  f64 next_path_[k_max_crown_voices][8] = {};
  u64 next_water_[3][k_max_water_voices] = {};
  u32 next_water_index_[3][k_max_water_voices] = {};  // into `water_`, kept to the next compute
  Vector<Bed> beds_next_;
  u64 res_water_dropped_ = 0;
  u64 res_surf_culled_ = 0;
  u64 res_surf_seen_ = 0;
  u64 res_work_ns_ = 0;
  bool res_on_worker_ = false;  // computed on one of the pool's workers
  bool res_scheduled_ = false;  // given to the job system (not computed in `gather` with none)
  // The schedule: a gather at `ticks_ % refresh_every_ == 0`, its apply `refresh_lag_` ticks on.
  jobs::JobSystem* jobs_ = nullptr;
  jobs::Counter counter_;
  // 0 nothing in flight, 1 queued, 2 claimed (by the worker, or by `apply` when it was late and
  // the worker had not started), 3 the result written.
  std::atomic<u32> state_{0};
  bool pending_ = false;  // a result waits for its tick
  bool has_result_ = false;
  u32 refresh_lag_ = 1;
  u64 apply_at_ = 0;
  u64 last_hash_ = 0;
};

}  // namespace engine::world_sound
