// animation.library, animation.attach and animation.play (roadmap S36; docs/subsystems/
// animation.md, "Through the protocol"): the clips a session's running world plays, over the
// animation capability's `Id128` surface.
//
// `attach` and `play` are writes: they change the session's running world, which every client of
// the session runs, as `session.materialize` does. They change no document, so there is no command
// to commit, nothing to undo and no journal entry, and the dispatcher's role gate is the whole
// check. `library` reads.
//
// A file a client names is admitted against the host's roots like every client path, and is then
// read as bytes: the importer would open a buffer the file names by a path of its own, which the
// roots never saw, so a source that does not hold its own buffers is refused (`self_contained`).

#include "host_state.h"
#include "ops_methods.h"

#include <domain/protocol/rpc.h>
#include <domain/protocol/session.h>

#include <string>
#include <string_view>
#include <utility>

#if defined(ENGINE_HOST_ANIMATION)
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/log/log.h>
#include <domain/protocol/paths.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>
#include <systems/animation/animation.h>
#include <systems/animation/library.h>

#include <cmath>
#include <span>
#endif

namespace engine::host {

namespace {

#if defined(ENGINE_HOST_ANIMATION)

ENGINE_LOG_CATEGORY_DEFINE(log_clips, "host.animation");

using animation::Library;

protocol::RpcError invalid(std::string message) {
  return protocol::make_error(protocol::codes::k_invalid_argument, std::move(message));
}

std::string hex_of(const Id128& id) {
  char hex[Id128::k_hex_length + 1];
  id.to_hex(hex);
  return std::string(hex);
}

// A skeleton or a clip a client named, by its id where the library holds that id and by its name
// otherwise: an id is a function of the name, so the name is looked up through it.
u32 skeleton_named(const Library& library, std::string_view spelled) {
  Id128 id;
  if (Id128::from_hex(spelled, id)) {
    const u32 found = library.skeleton_index(id);
    if (found != Library::k_not_found) return found;
  }
  return library.skeleton_index(Library::skeleton_id(spelled));
}

u32 clip_named(const Library& library, std::string_view spelled) {
  Id128 id;
  if (Id128::from_hex(spelled, id)) {
    const u32 found = library.clip_index(id);
    if (found != Library::k_not_found) return found;
  }
  return library.clip_index(Library::clip_id(spelled));
}

// The name of an id a component holds: empty for the null id, and the id itself for one the
// library does not hold (a record may name a clip nobody loaded).
std::string skeleton_name(const Library& library, const Id128& id) {
  if (id.is_null()) return {};
  const u32 index = library.skeleton_index(id);
  return index != Library::k_not_found ? library.skeleton(index).name : hex_of(id);
}

std::string clip_name(const Library& library, const Id128& id) {
  if (id.is_null()) return {};
  const u32 index = library.clip_index(id);
  return index != Library::k_not_found ? library.clip(index).name : hex_of(id);
}

// The session's running world's animation, or null when the session has no world yet. Never makes
// one: a world is made by the calls that materialize the document into it.
WorldAnimation* animation_of(protocol::Context& ctx, std::string_view session) {
  auto* state = static_cast<HostState*>(ctx.app);
  RuntimeWorld* world =
      state != nullptr ? state->ops.world(session, *ctx.sessions, false) : nullptr;
  if (world == nullptr) return nullptr;
  WorldAnimation& found = world_animation(*world);
  return found.system != nullptr ? &found : nullptr;
}

// The same, with `object` an entity of that world.
WorldAnimation* animation_holding(protocol::Context& ctx, std::string_view session,
                                  const Id128& object, protocol::RpcError& error) {
  if (object.is_null()) {
    error = invalid("object is the null id");
    return nullptr;
  }
  WorldAnimation* found = animation_of(ctx, session);
  if (found == nullptr || !found->system->holds(object)) {
    error = protocol::make_error(
        protocol::codes::k_not_found,
        "object " + hex_of(object) +
            " is not an entity of the session's running world: session.materialize or "
            "session.run_headless makes its record one, and their report says why a record was "
            "skipped");
    return nullptr;
  }
  return found;
}

void fill_state(const WorldAnimation& world, const Id128& object, protocol::AnimationState& out) {
  out.object = object;
  Id128 rides;
  if (world.system->skeleton(object, rides)) out.skeleton = skeleton_name(*world.library, rides);
  animation::AnimationPlayer player;
  if (!world.system->player(object, player)) return;
  out.clip = clip_name(*world.library, player.clip);
  out.time = player.time;
  out.speed = player.speed;
  out.looping = player.looping;
  out.fade_clip = clip_name(*world.library, player.fade_clip);
  out.fade_time = player.fade_time;
  out.fade_elapsed = player.fade_elapsed;
  out.fade_seconds = player.fade_seconds;
}

// ---- a source ----------------------------------------------------------------------------------

u32 little_u32(std::string_view bytes, usize at) {
  u32 v = 0;
  for (u32 i = 0; i < 4; ++i)
    v |= static_cast<u32>(static_cast<u8>(bytes[at + i])) << (8 * i);
  return v;
}

// Whether a glTF or GLB file holds its own buffers, so that importing it opens no other file. A
// GLB may name no buffer by a `uri` at all; a JSON file may only by a `data:` one, and `bytes` is
// then replaced by the canonical text of what was read here, so the importer's own reader sees the
// very strings that were checked (an escaped letter or a key given twice would read as one thing
// here and as another there).
bool self_contained(std::string& bytes, std::string& why) {
  const bool binary = bytes.size() >= 4 && std::string_view(bytes).substr(0, 4) == "glTF";
  std::string_view text = bytes;
  if (binary) {
    // The 12-byte header, then the JSON chunk: its length, its type, its bytes.
    if (bytes.size() < 20 || little_u32(bytes, 12) > bytes.size() - 20) {
      why = "it is a GLB file cut short";
      return false;
    }
    text = std::string_view(bytes).substr(20, little_u32(bytes, 12));
  }
  JsonValue document;
  JsonParseOptions options;
  options.refuse_duplicate_keys = true;
  const JsonParseResult parsed = parse_json(text, document, options);
  if (!parsed.ok || !document.is_object()) {
    why = "it is not a glTF or GLB file" +
          (parsed.ok ? std::string()
                     : std::string(": its JSON does not parse (") + parsed.message + ")");
    return false;
  }
  if (const JsonValue* buffers = document.find("buffers");
      buffers != nullptr && buffers->is_array()) {
    for (usize i = 0; i < buffers->size(); ++i) {
      const JsonValue& buffer = (*buffers)[i];
      const JsonValue* uri = buffer.is_object() ? buffer.find("uri") : nullptr;
      if (uri == nullptr) continue;
      std::string_view named;
      if (!binary && uri->get_string(named) && named.substr(0, 5) == "data:") continue;
      why =
          "its buffer " + std::to_string(i) +
          " is in another file, which this call does not read: export it as one file (GLB, or glTF "
          "with embedded buffers)";
      return false;
    }
  }
  if (!binary) bytes = write_json(document, JsonWriteOptions{.pretty = false});
  return true;
}

// The last component of a client's path without its extension, as `Library::load_gltf` names a
// file's assets: never the directory, which differs between machines where an id must not.
std::string stem_of(std::string_view path) {
  const usize slash = path.find_last_of("/\\");
  std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
  const usize dot = name.rfind('.');
  if (dot != std::string_view::npos && dot != 0) name = name.substr(0, dot);
  return std::string(name);
}

// `params.source` into the world's library under `prefix`. The file is read into a library of its
// own first, and only one whose every name is new is read into the world's: a name already there
// would be replaced in place, under the entities that ride that skeleton. The second read costs a
// file's first load twice, which a call that is not in a frame can pay for not needing a way to
// move assets between libraries.
bool load_source(protocol::Context& ctx, const protocol::AnimationAttachParams& params,
                 const std::string& prefix, WorldAnimation& world,
                 protocol::AnimationAttachResult& out, protocol::RpcError& error) {
  io::Admitted source;
  if (!protocol::admit_existing_path(ctx, "source", params.source,
                                     protocol::client_base(ctx, params.session), source, error))
    return false;
  std::string bytes;
  if (io::read_file(source.native, bytes) != io::Status::Ok) {
    error = protocol::path_not_found("source", params.source, io::Access::read);
    return false;
  }
  const u64 hash = hash_bytes(bytes.data(), bytes.size());
  for (const WorldAnimation::Source& held : world.sources) {
    if (held.hash == hash && held.prefix == prefix) return true;
  }
  std::string why;
  if (!self_contained(bytes, why)) {
    error = invalid("source '" + params.source + "' was not loaded: " + why);
    return false;
  }
  const std::span<const u8> data(reinterpret_cast<const u8*>(bytes.data()), bytes.size());
  Library probe;
  animation::LoadStats stats;
  if (!probe.load_gltf_memory(data, {}, prefix, &stats, &why)) {
    error = invalid("source '" + params.source + "' was not loaded: " + why);
    return false;
  }
  if (probe.skeleton_count() == 0) {
    error = invalid("source '" + params.source +
                    "' was not loaded: it has no skin, so there is no skeleton to attach");
    return false;
  }
  std::string taken;
  for (u32 i = 0; i < probe.skeleton_count() && taken.empty(); ++i) {
    if (world.library->skeleton_index(probe.skeleton(i).id) != Library::k_not_found)
      taken = probe.skeleton(i).name;
  }
  for (u32 i = 0; i < probe.clip_count() && taken.empty(); ++i) {
    if (world.library->clip_index(probe.clip(i).id) != Library::k_not_found)
      taken = probe.clip(i).name;
  }
  if (!taken.empty()) {
    error = invalid("source '" + params.source + "' was not loaded: the session's library holds '" +
                    taken + "' from other content; pass another prefix");
    return false;
  }
  if (!world.library->load_gltf_memory(data, {}, prefix, &stats, &why)) {
    error = invalid("source '" + params.source + "' was not loaded: " + why);
    return false;
  }
  world.sources.push_back(WorldAnimation::Source{prefix, hash});
  out.loaded = true;
  out.skeletons = stats.skeletons;
  out.clips = stats.clips;
  out.skipped_channels = stats.skipped_channels;
  return true;
}

// ---- the methods -------------------------------------------------------------------------------

bool animation_library(protocol::Context& ctx, const protocol::AnimationLibraryParams& params,
                       protocol::AnimationLibraryResult& out, protocol::RpcError& error) {
  if (ctx.sessions->require(params.session, error) == nullptr) return false;
  const WorldAnimation* world = animation_of(ctx, params.session);
  if (world == nullptr) return true;
  const Library& library = *world->library;
  for (u32 i = 0; i < library.skeleton_count(); ++i) {
    const animation::SkeletonAsset& asset = library.skeleton(i);
    protocol::AnimationSkeletonInfo row;
    row.id = asset.id;
    row.name = asset.name;
    row.joints = asset.skeleton.joint_count();
    row.mapped_roles = asset.mapped_roles;
    out.skeletons.push_back(std::move(row));
  }
  for (u32 i = 0; i < library.clip_count(); ++i) {
    const animation::ClipAsset& asset = library.clip(i);
    protocol::AnimationClipInfo row;
    row.id = asset.id;
    row.name = asset.name;
    if (asset.skeleton != Library::k_not_found) {
      row.skeleton = library.skeleton(asset.skeleton).name;
    }
    row.duration = asset.clip.duration;
    out.clips.push_back(std::move(row));
  }
  return true;
}

// The clip `spelled` names, one that moves `skeleton` (any skeleton when it is `k_not_found`).
bool find_clip(const Library& library, std::string_view spelled, u32 skeleton, u32& out,
               protocol::RpcError& error) {
  out = clip_named(library, spelled);
  if (out == Library::k_not_found) {
    error = invalid("clip '" + std::string(spelled) +
                    "' is not in the session's library: animation.library lists what is, and "
                    "animation.attach with source loads a file");
    return false;
  }
  const animation::ClipAsset& clip = library.clip(out);
  if (clip.skeleton == Library::k_not_found) {
    error = invalid("clip '" + clip.name + "' moves morph weights alone and no skeleton");
    return false;
  }
  if (skeleton != Library::k_not_found && clip.skeleton != skeleton) {
    error = invalid("clip '" + clip.name + "' moves skeleton '" +
                    library.skeleton(clip.skeleton).name + "', not '" +
                    library.skeleton(skeleton).name + "'");
    return false;
  }
  return true;
}

bool animation_attach(protocol::Context& ctx, const protocol::AnimationAttachParams& params,
                      protocol::AnimationAttachResult& out, protocol::RpcError& error) {
  if (ctx.sessions->require(params.session, error) == nullptr) return false;
  WorldAnimation* world = animation_holding(ctx, params.session, params.object, error);
  if (world == nullptr) return false;
  if (world->system->has_graph(params.object)) {
    error = invalid("object " + hex_of(params.object) + " is driven by an animation graph");
    return false;
  }
  Id128 rides;
  if (world->system->skeleton(params.object, rides)) {
    error = invalid("object " + hex_of(params.object) + " already rides skeleton '" +
                    skeleton_name(*world->library, rides) + "'; animation.play changes its clip");
    return false;
  }
  std::string prefix;
  if (!params.source.empty()) {
    prefix = params.prefix.empty() ? stem_of(params.source) : params.prefix;
    if (!load_source(ctx, params, prefix, *world, out, error)) return false;
  } else if (!params.prefix.empty()) {
    error = invalid("prefix names what source loads, and there is no source");
    return false;
  }

  const Library& library = *world->library;
  u32 skeleton = Library::k_not_found;
  if (!params.skeleton.empty()) {
    skeleton = skeleton_named(library, params.skeleton);
    if (skeleton == Library::k_not_found) {
      error = invalid("skeleton '" + params.skeleton +
                      "' is not in the session's library: animation.library lists what is, and "
                      "source loads a file");
      return false;
    }
  }
  u32 clip = Library::k_not_found;
  if (!params.clip.empty()) {
    if (!find_clip(library, params.clip, skeleton, clip, error)) return false;
    skeleton = library.clip(clip).skeleton;
  }
  if (skeleton == Library::k_not_found) {
    // Neither was named: the only one there is, of the source's when there is a source.
    const std::string under = prefix.empty() ? std::string() : prefix + "/";
    std::string names;
    u32 candidates = 0;
    for (u32 i = 0; i < library.skeleton_count(); ++i) {
      const std::string& name = library.skeleton(i).name;
      if (name.compare(0, under.size(), under) != 0) continue;
      skeleton = i;
      names += (candidates++ == 0 ? "'" : ", '") + name + "'";
    }
    if (candidates != 1) {
      error = invalid(candidates == 0
                          ? std::string("the session's library holds no skeleton: name a source")
                          : "skeleton is one of " + names);
      return false;
    }
  }

  const Id128 skeleton_id = library.skeleton(skeleton).id;
  const Id128 clip_id = clip != Library::k_not_found ? library.clip(clip).id : Id128{};
  bool done = world->system->attach(params.object, skeleton_id, clip_id);
  // From the clip's beginning, whatever player the entity already carried (a component a record
  // gave it): a cut resets the playhead and ends any fade.
  if (done && !clip_id.is_null()) done = world->system->play(params.object, clip_id, 0.0f, true);
  if (!done) {
    error = protocol::make_error(protocol::codes::k_internal_error,
                                 "the skeleton could not be attached to object " +
                                     hex_of(params.object));
    return false;
  }
  fill_state(*world, params.object, out.state);
  ENGINE_LOG_INFO(log_clips, "attach", log::field("session", params.session),
                  log::field("skeleton", out.state.skeleton), log::field("clip", out.state.clip),
                  log::field("loaded", out.loaded));
  return true;
}

bool animation_play(protocol::Context& ctx, const protocol::AnimationPlayParams& params,
                    protocol::AnimationState& out, protocol::RpcError& error) {
  if (ctx.sessions->require(params.session, error) == nullptr) return false;
  WorldAnimation* world = animation_holding(ctx, params.session, params.object, error);
  if (world == nullptr) return false;
  if (world->system->has_graph(params.object)) {
    error = invalid("object " + hex_of(params.object) + " is driven by an animation graph");
    return false;
  }
  Id128 rides;
  if (!world->system->skeleton(params.object, rides)) {
    error = invalid("object " + hex_of(params.object) +
                    " rides no skeleton: animation.attach gives it one");
    return false;
  }
  if (params.clip.empty()) {
    error = invalid("clip is empty: name one of the skeleton's, as animation.library lists them");
    return false;
  }
  const Library& library = *world->library;
  u32 index = Library::k_not_found;
  if (!find_clip(library, params.clip, library.skeleton_index(rides), index, error)) return false;
  const animation::ClipAsset& clip = library.clip(index);
  if (!std::isfinite(params.fade_seconds) || params.fade_seconds < 0.0f) {
    error = invalid("fade_seconds is a time, 0 or more");
    return false;
  }
  if (!std::isfinite(params.speed)) {
    error = invalid("speed is a finite rate");
    return false;
  }
  if (!std::isfinite(params.time) || params.time < 0.0f || params.time > clip.clip.duration) {
    error = invalid("time is 0 to the clip's duration, " + std::to_string(clip.clip.duration) +
                    " seconds");
    return false;
  }
  animation::AnimationPlayer player;
  bool done = world->system->play(params.object, clip.id, params.fade_seconds, params.looping) &&
              world->system->player(params.object, player);
  if (done) {
    // A fade leaves the outgoing clip's playhead where it was and starts the incoming one's; a cut
    // has one playhead. The rate is the player's, so a fade changes both clips' at once.
    done = player.fade_clip.is_null()
               ? world->system->set_playhead(params.object, params.time, params.speed)
               : world->system->set_playhead(params.object, player.time, params.time, params.speed);
  }
  if (!done) {
    error = protocol::make_error(protocol::codes::k_internal_error,
                                 "the clip could not be started on object " +
                                     hex_of(params.object));
    return false;
  }
  fill_state(*world, params.object, out);
  return true;
}

#else

// The three in a build without the capability: the session is checked as every method checks it,
// and the answer names the switches.
template <class P, class R>
bool not_built(protocol::Context& ctx, const P& params, R&, protocol::RpcError& error) {
  if (ctx.sessions->require(params.session, error) == nullptr) return false;
  error = protocol::make_error(
      protocol::codes::k_unavailable,
      "this engine-host was built without the animation capability (ENGINE_WITH_ANIMATION=OFF, "
      "ENGINE_WITH_ECS=OFF or ENGINE_MINIMAL=ON), so its worlds play no clips");
  return false;
}

constexpr auto animation_library =
    &not_built<protocol::AnimationLibraryParams, protocol::AnimationLibraryResult>;
constexpr auto animation_attach =
    &not_built<protocol::AnimationAttachParams, protocol::AnimationAttachResult>;
constexpr auto animation_play =
    &not_built<protocol::AnimationPlayParams, protocol::AnimationState>;

#endif

}  // namespace

void add_animation_methods(protocol::Dispatcher& d) {
  d.add(protocol::read_only(
      protocol::method<protocol::AnimationLibraryParams, protocol::AnimationLibraryResult,
                       animation_library>(
          "animation.library",
          "The skeletons and clips the session's running world can play: names, ids, joints, "
          "durations and which skeleton a clip moves. Empty until animation.attach loads a file. "
          "Makes no world.")));
  // Writes (protocol.md, "What a read may do"): both change the session's running world, which
  // every other client of the session runs and reads.
  d.add(protocol::method<protocol::AnimationAttachParams, protocol::AnimationAttachResult,
                         animation_attach>(
      "animation.attach",
      "Give an entity of the session's running world a skeleton and, with clip, start a clip on "
      "it, loading a glTF or GLB file into the session's library first when source names one. The "
      "object must be materialized already (session.materialize, session.run_headless). Changes "
      "the running world only: not the document, a save or the state hash."));
  d.add(protocol::method<protocol::AnimationPlayParams, protocol::AnimationState, animation_play>(
      "animation.play",
      "Start a clip on an entity animation.attach gave a skeleton, cut or cross-faded, at a time "
      "and a rate; returns the player as it stands. session.run_headless advances it, and its "
      "until reads it as the component engine.animation.AnimationPlayer. Changes the running "
      "world only."));
}

}  // namespace engine::host
