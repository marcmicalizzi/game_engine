#pragma once

// The bound's state (R172 stage 1; ADR-0065; docs/subsystems/texture.md, "Levels resident by what
// the frame samples"): what `GpuScene` keeps of every built texture it holds by level, the meshes
// that sample each one, the material records that name each one, the images leaving, and the one
// thread that reads a promotion's levels off the frame. gpu_scene_texture_bound.cpp is its code.

#include "texture_bound_arrivals.h"
#include "texture_bound_names.h"
#include "texture_bound_reserve.h"

#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <domain/gfx/image_chunks.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/texture/texture_file.h>
#include <systems/renderer/texture_bound.h>

#include <condition_variable>
#include <mutex>
#include <span>
#include <string>
#include <thread>

namespace engine::renderer {

// Whether a load makes the state: `renderer.textures.bound`, or a residency ceiling
// (`renderer.textures.ceiling_mib`, R172 stage 2), read once per load.
bool texture_bound_enabled();
// Whether the bound is worked out (`renderer.textures.bound`): what a tile's mesh's build measures
// its textures for (W170). A ceiling alone reads no density. From any thread.
bool texture_bound_evaluated();

struct SourceMesh;

// Log2 of the least UV units a metre at which `source` samples its image `image`, or
// `-k_texture_never`, whole wherever it is seen: a mesh that came unmeasured, an alpha-tested
// material's base colour, and any slot of a projected material, which is not sampled by the UVs
// the density was measured on. One rule for a mesh of the load (`texture_bound_plan`, W446) and
// for a tile's (`texture_bound_learn`), with no device in it.
f64 texture_source_density(const SourceMesh& source, u32 image) noexcept;

struct SceneData;
struct TextureBoundState;

// The first half of the load's plan, with no device in it: which of the load's textures the bound
// holds (`textures`, `by_key`) and, per mesh, which it samples and how finely (`mesh_users`,
// `mesh_sphere`), into a state that has none. `instances` are the scene's, for the meshes one of
// them deforms.
void texture_plan_meshes(const SceneData& d, std::span<const gfx::InstanceDesc> instances,
                         TextureBoundState& s);

struct TextureBoundState {
  struct Texture {
    u64 key = 0;
    std::string path;  // the `.tex` a promotion reads its levels from
    u32 width = 0;     // the whole chain's level 0
    u32 height = 0;
    u32 levels = 0;
    u64 chain_bytes = 0;  // the whole chain's and its variance's: the most a swap of it stages
    gfx::Format format = gfx::Format::Undefined;
    bool variance = false;  // a normal map with its variance chain at the pair's second slot
    u32 floor_top = 0;      // the levels from here down are always resident (the floor)
    u32 resident_top = 0;   // the chain's level the resident image's level 0 is
    u32 asked_top = ~0u;    // a read in flight brings this top (~0u: none)
    u32 wanted_top = 0;     // the last evaluation's, at the lead
    u32 now_top = 0;        // the last evaluation's, at the observer's own place
    u32 pair = ~0u;         // its pair in the run
    u32 record = ~0u;       // its entry of `GpuScene::load_texture_records_`
    gfx::ImageResource image;
    gfx::ImageViewHandle view;
    gfx::ImageResource variance_image;
    gfx::ImageViewHandle variance_view;
    bool placed = false;  // the load uploaded it (a key no mesh's built set reached is not)
    bool late = false;    // counted late at the current `now_top`
    bool unread = false;  // a read of its file failed, which is said once and not at each ask
    // Stage 2, the residency (R172; texture.md, "Stage 2: the trim under a ceiling"). On the
    // residency's clock (`now`): the last time level `l` or a finer one was asked by the feedback
    // or made resident, so the levels' times never fall towards the coarse end, and a level is
    // as young as the latest of the two; the load counts as making every level resident at 0.
    f64 asked_at[16] = {};
    u32 asked_level = ~0u;  // the finest level the feedback's folds asked since the last frame
    u32 last_asked = ~0u;   // the frame before's, for the trend
    u32 demote_top = ~0u;   // a demotion's read in flight brings this top (~0u: none)
    // W167: a move's read in flight (its image re-placed at the same top, out of a draining chunk).
    bool moving = false;
    // W170: the top a tile waiting to be drawn needs (~0u: none waits), which the reader is asked
    // for beside `wanted_top`.
    u32 awaited_top = ~0u;
  };
  using User = TextureUser;  // a mesh's managed texture (texture_bound_arrivals.h)
  struct MaterialCopy {
    u32 index = 0;  // in the scene's material table
    gfx::ResolveMaterial record;
    // W169: the staged bytes the copy pending this frame reads the record from, a swap's own or an
    // admitted mesh's block of records', and the recorded frame (`frames`) that copy is made in. A
    // second swap of the frame writes there, since two copies into the same bytes in one pass are
    // not ordered: the pending copy is found by the record it writes, never by a walk of them all.
    u8* staged = nullptr;
    u64 staged_frame = 0;
  };
  struct Leaving {
    gfx::ImageResource image;
    gfx::ImageViewHandle view;
    gfx::ImageResource variance_image;
    gfx::ImageViewHandle variance_view;
    u32 pair = ~0u;
    u32 frames = 0;
  };
  struct Read {
    u32 texture = 0;
    u32 first = 0;
    // The texture's own path (`Texture::path`, fixed after the plan): a pointer, so that asking a
    // read allocates nothing on the frame's thread (W167).
    const std::string* path = nullptr;
    texture::TextureData data;
    bool ok = false;
    bool demote = false;  // a trim's: the levels from a coarser top
    u64 frees = 0;        // the device bytes a demotion was planned to release
    bool move = false;    // W167: the same top again, to empty a draining chunk
  };
  // A level the trim may release: its texture, the level, and when it was last asked.
  struct Candidate {
    f64 asked_at = 0.0;
    u32 texture = 0;
    u32 level = 0;
  };

  Vector<Texture> textures;
  HashMap<u64, u32> by_key;         // a key the bound holds -> its texture
  Vector<Vector<User>> mesh_users;  // per mesh of the load
  Vector<Vec4> mesh_sphere;         // per mesh of the load: mesh-space centre, radius
  TextureArrivals tile_meshes;      // W170: the same of the meshes tiles brought, reserved here
  // What `mesh` samples of the held textures, the load's or a tile's, and its sphere.
  std::span<const User> users_of(u32 mesh) const noexcept {
    if (mesh < mesh_users.size()) return {mesh_users[mesh].data(), mesh_users[mesh].size()};
    return tile_meshes.users(mesh);
  }
  Vec4 sphere_of(u32 mesh) const noexcept {
    return mesh < mesh_sphere.size() ? mesh_sphere[mesh] : tile_meshes.sphere(mesh);
  }

  // ---- the frame's thread's half that needs no device (W170) ----
  //
  // Members, so that a case drives them as a frame does with no scene and no device
  // (texture_arrival_tests.cpp). None allocates, makes a buffer or reads a file: what is wanted
  // finer than it is resident is asked of the reader, which is another thread.

  // Every texture's `wanted_top` and `now_top`, from `eval` with `eval_lead` over every instance,
  // the load's and the tail's.
  void evaluate(std::span<const gfx::InstanceDesc> instances, f64 margin) noexcept;
  // An instance of a tile's mesh placed since the last evaluation, measured against it as if it
  // had stood there: its textures' tops are lowered to what it needs, and it is counted in
  // `arrived` where a level it can read now is not resident. It is drawn from the levels that are.
  void place(const gfx::InstanceDesc& instance, f64 margin) noexcept;
  // Whether every level the instance could need, placed so, is resident; one that is not is asked
  // for with the next frame's promotions (`awaited_top`).
  bool ready_for(const gfx::InstanceDesc& instance, f64 margin) noexcept;
  // Whether a texture is wanted finer at the observer's own place than it is resident, each counted
  // `late` once until it is not; never at a settle, which brings them in.
  bool count_late(bool settle) noexcept;
  // Asks the reader for each texture that wants more than it has or has asked for; whether it asked
  // any. `scene_texture_bytes` is what the scene's textures take, against the ceiling.
  bool ask_promotions(u64 scene_texture_bytes);

  // The mesh room's records of materials, each of which may come to name a held texture and be
  // rewritten by its swaps (W167, W170): every list and ring sized by them is sized with the bound
  // on as under a ceiling, and `room_records` is the one place that says how many. The table an
  // admission writes by entry is made here with it, so no other rule can leave it short, and so is
  // the part of the ring tiles stage in (`ring_bytes`, `renderer.textures.admit_ring`).
  u32 room_records = 0;
  void take_room(u32 slots, u32 records, u64 ring_bytes) {
    room_records = slots != 0 ? records : 0u;
    arrivals = slots != 0 ? ring_bytes : 0u;
    copy_of_entry.assign(room_records, ~0u);
  }

  Vector<MaterialCopy> materials;
  TextureNames names;  // which of `materials` name each texture (W385; texture_bound_names.h)
  // W167: the copies of records an admitted tile mesh wrote, by the entry of the mesh room's
  // material arena (~0u: none kept; empty with no arena), and the copies its retirement freed for
  // the next. An arrival allocates for none of these (W385): each is reserved at the load,
  // `materials` and `names` to the load's records and the arena's.
  Vector<u32> copy_of_entry;
  Vector<u32> free_materials;
  u64 arrivals = 0;  // the ring's bytes a swap leaves for tiles' stagings (W385), 0: none kept
  Vector<Leaving> leaving;
  Vector<u32> free_pairs;
  u32 first_slot = 0;
  u32 pairs = 0;
  u32 frames_leaving = 3;  // k_joint_slots + 1
  gfx::ImageResource placeholder;
  gfx::ImageViewHandle placeholder_view;

  // The observer, between evaluations.
  bool settled = false;  // a first frame has brought its levels in
  bool whole = false;    // `texture_bound_whole`: every texture to level 0
  bool have_eye = false;
  WorldPos last_eye{};  // the last frame's
  TextureView eval{};   // where the last evaluation stood, and how it looked
  f64 eval_f = 0.0;     // its pixels a radian, and the corner's cos^2
  f64 eval_c2 = 0.0;
  f64 eval_lead = 0.0;
  u32 arrived = 0;      // W170: instances `place` found coarse since the last frame
  u64 frames = 0;
  u64 eval_frame = 0;
  Vector<f64> mesh_q;      // per mesh, the room's too: log2 of the least footprint over scale, at
  Vector<f64> mesh_q_now;  // the lead, and the same at the observer's own place
  Vector<u32> order;       // the textures wanting a promotion, this evaluation

  // Stage 2, the residency: the bound evaluated (`renderer.textures.bound`), the ceiling in bytes
  // (`renderer.textures.ceiling_mib`, 0: none), the hold, the clock, and per pair the texture it
  // holds, the top it holds it from and the recorded frame it was given, which the feedback's fold
  // reads (a pair keeps its texture while it leaves, so a fold of a frame that sampled it still
  // finds whose it was; one given after the folded frame is not read).
  bool bound = false;
  u64 ceiling = 0;
  f64 hold_s = 8.0;
  f64 now = 0.0;
  Vector<u32> pair_texture;
  Vector<u32> pair_top;
  Vector<u64> pair_since;
  Vector<Candidate> candidates;  // the trim's, reserved at the plan
  Vector<u32> plan_top;          // per texture: the top the trim's plan takes it to
  u64 releasing = 0;             // the bytes demotions in flight were planned to release

  // W167 (W47's stage 1): the held textures' images in chunks of their own, so that a trimmed
  // level's bytes go back to the device; draining the chunk being emptied by moves (~0u: none);
  // the ceiling, when a device budget named it, worked out again at a cut.
  gfx::ImageChunks chunks;
  u32 draining = ~0u;
  u64 budget = 0;           // `renderer.textures.device_budget_mib` in bytes, 0: none named
  f64 budget_at = -1.0e30;  // the clock when the ceiling was last worked out from it

  // The reader: one thread, a queue in and a list out, started by the load; the three lists are
  // reserved to `reads.bound`, which the frame asks no read past (W169).
  TextureReads reads;
  std::thread worker;
  std::mutex mutex;
  std::condition_variable wake;
  Vector<Read> queue;
  Vector<Read> done;
  Vector<Read> taken;  // the frame's, swapped with `done`
  bool stop = false;
  // W167: the bytes of reads done and not yet admitted or dropped, under `mutex`. The reader takes
  // no new read while they pass `in_hand_bound` (one always goes when nothing is in hand): on
  // the forest staging an unbounded reader read 3,820 demotions ahead of a 4 MiB-a-frame
  // admission and held 30 GB of commit for them (texture.md, "Stage 3").
  u64 in_hand = 0;
  u64 in_hand_bound = 0;
  // T475 (`renderer.textures.read_wait`, read once per load): a frame waits for the reads asked
  // before it, so what it draws is the walk's and not a disk's. `reading` counts the read the
  // reader has popped and not yet handed over, which is in no list; `landed` is signalled as one
  // is, with the setting on alone. All but the setting under `mutex`.
  bool read_wait = false;
  u32 reading = 0;
  std::condition_variable landed;
  // Whether the reader takes a read now: not with none asked, nor while it is stopped at its bound.
  bool may_read() const noexcept {
    return !queue.empty() && (in_hand == 0 || in_hand < in_hand_bound);
  }
  // Whether nothing more lands until the frame goes on: every read asked is done, or the reader is
  // stopped at its bound, which only the frame's own admissions lift.
  bool reads_landed() const noexcept { return reading == 0 && !may_read(); }
  // The reader's two halves of a read, `mutex` held; the file is read between them, without it.
  Read begin_read();
  void finish_read(Read&& read);
  // The frame's: moves what is done to `taken`, with `read_wait` once `reads_landed`.
  void take_done();

  TextureBoundUse use;
};

}  // namespace engine::renderer
