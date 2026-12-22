// The water bodies as a placement generator (scene_gen.h; docs/subsystems/water.md, "Why a
// capability"): the renderer's scene reader hands a scene's `water` block to the generator
// named "water" (systems/renderer/src/scene_water.cpp), and `expand` makes one mesh and one
// placement per body, in the block's order, but none of the body named `claimed` (a live domain's
// start body, read and checked as every body is and drawn by the domain; W227). The meshes are GLB
// files written once, each under the hash of its bytes, into the repository's derived-data root
// (`<repo>/ddc/water`, found from the scene's directory as the renderer's cache is), or `water`
// beside a scene outside any checkout; the renderer's derived-data cache clusters each like any
// mesh. Nothing else of the renderer is named here, and the renderer names nothing of this
// capability but the generator's name.
#include <core/schema/json_reflect.h>
#include <domain/geometry/cluster_file.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/io/vfs.h>
#include <systems/water/channel.h>
#include <systems/water/water.h>

#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

namespace engine::water {

namespace {

struct Entry {
  std::string where;
  std::string dir;
  Vector<scene::WaterBody> blocks;
  Vector<Body> bodies;
  u32 claimed = k_no_claimed_body;  // W227: read and checked, and given no mesh
};

std::string schema_errors(const schema::ReadContext& ctx) {
  std::string text;
  for (const schema::Diagnostic& d : ctx.diagnostics) {
    if (!text.empty()) text += "; ";
    text += d.path.empty() ? d.message : d.path + ": " + d.message;
  }
  return text.empty() ? std::string("not a water body") : text;
}

std::string resolve(std::string_view dir, const std::string& path) {
  return io::is_absolute_path(path) || dir.empty() ? path : io::join_path(dir, path);
}

bool open(const JsonValue& params, const scene_gen::Context& context, void** state,
          std::string* error) {
  auto entry = std::make_unique<Entry>();
  entry->where = std::string(context.where);
  entry->dir = std::string(context.dir);
  const JsonValue* bodies = params.find("bodies");
  if (bodies == nullptr || !bodies->is_array()) {
    if (error != nullptr)
      *error = entry->where + ": the water generator's params have no \"bodies\"";
    return false;
  }
  // W227 (water.h, `generator_params`): a body a live domain claims is read like the rest, so its
  // errors and the errors of the bodies after it name each by its place in the scene's block.
  if (const JsonValue* claimed = params.find("claimed"); claimed != nullptr) {
    u64 index = 0;
    if (!claimed->get_u64(index) || index >= bodies->size()) {
      if (error != nullptr)
        *error = entry->where + ": the water generator's \"claimed\" names no body of the block";
      return false;
    }
    entry->claimed = static_cast<u32>(index);
  }
  for (usize i = 0; i < bodies->size(); ++i) {
    scene::WaterBody block;
    schema::ReadContext ctx;
    if (!schema::from_json(block, (*bodies)[i], ctx) || !ctx.ok()) {
      if (error != nullptr)
        *error = entry->where + " " + std::to_string(i) + ": " + schema_errors(ctx);
      return false;
    }
    Body body;
    std::string why;
    if (!read_body(block, body, &why)) {
      if (error != nullptr) *error = entry->where + " " + std::to_string(i) + ": " + why;
      return false;
    }
    // One open body a scene (water.md, "To the horizon"): the resolve draws the sea past its
    // outline as one plane at its level, and a second would be a second sea at another level.
    if (body.open) {
      for (const Body& earlier : entry->bodies) {
        if (!earlier.open) continue;
        if (error != nullptr)
          *error = entry->where + " " + std::to_string(i) + ": water body \"" + body.name +
                   "\" is open, and so is \"" + earlier.name +
                   "\": a scene has at most one open body, whose sea is one plane at its level";
        return false;
      }
    }
    entry->blocks.push_back(std::move(block));
    entry->bodies.push_back(std::move(body));
  }
  *state = entry.release();
  return true;
}

void close(void* state) noexcept { delete static_cast<Entry*>(state); }

bool expand(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
            std::string* error) {
  const Entry& entry = *static_cast<const Entry*>(state);
  // Where the meshes go: the host's derived-data root (`Context::ddc`, `--ddc`), so a scene in a
  // game repository writes them where its host keeps derived data; with none named, rock.cpp's
  // rule — the repository's root found from the scene's directory, else `water` beside the scene,
  // which is where a scene outside any checkout (a test's scratch directory) keeps it.
  std::string ddc(context.ddc);
  if (ddc.empty()) {
    std::error_code ec;
    const std::filesystem::path from = std::filesystem::absolute(
        std::filesystem::path(entry.dir.empty() ? std::string(".") : entry.dir), ec);
    if (!ec) ddc = geometry::find_ddc_root(from.generic_string());
  }
  const std::string mesh_dir =
      !ddc.empty() ? io::join_path(ddc, "water") : resolve(entry.dir, "water");
  // The depth is the surface's as the ground stands now: the moving ground's, when the host's has
  // moved on from the scene's time, and the load's either way — a body over migrating dunes keeps
  // the depths of the read until the scene is read again (water.md, "The mesh").
  const scene_gen::Ground& ground = context.stand.present() ? context.stand : context.ground;
  for (u32 k = 0; k < entry.bodies.size(); ++k) {
    // W227: the claimed body is the live domain's to draw; it was read and checked in `open`.
    if (k == entry.claimed) continue;
    // A body that fills is flooded here, where the ground is known (water.md, "A body that
    // fills"); a flood that spills or a seed above the level refuses the scene with a sentence.
    Body body = entry.bodies[k];
    std::string why;
    // T410: over a ground of several surfaces, what is under this body is the highest one at or
    // under the highest bank it reads (`ground_step_m`); any other ground is asked as it was.
    const f64 step_m = ground.below_fn != nullptr ? ground_step_m(body) : 0.0;
    const scene_gen::GroundUnder under{ground, body.level_m + step_m};
    const scene_gen::Ground bed = under.view();
    if (!fill_body(body, bed, &why)) {
      if (error != nullptr) *error = entry.where + " " + std::to_string(k) + ": " + why;
      return false;
    }
    const scene::WaterBody& block = entry.blocks[k];
    Mesh mesh;
    if (!build_mesh(body, bed, mesh, &why)) {
      if (error != nullptr) *error = entry.where + " " + std::to_string(k) + ": " + why;
      return false;
    }
    const Vec3 shallow = block.shallow.has_value() ? *block.shallow : Vec3{0.30f, 0.55f, 0.50f};
    const Vector<u8> glb = mesh_glb(mesh, shallow, block.roughness);
    // The depth map beside it (water.md, "The depth map"): the same ground at a quarter of the
    // mesh's spacing, under one name with the mesh, so the reader finds it from the mesh's path.
    DepthMap map;
    build_depth_map(body, mesh, bed, map);
    const Vector<u8> map_file = depth_map_bytes(map);
    const std::span<const u8> bytes(glb.data(), glb.size());
    const std::span<const u8> map_bytes(map_file.data(), map_file.size());
    const std::string stem = io::join_path(mesh_dir, body_file_stem(bytes, map_bytes));
    scene_gen::PlacementMesh placed;
    placed.path = stem + ".glb";
    placed.name = "water/" + (body.name.empty() ? std::to_string(k) : body.name);
    // **A grid body draws at its finest level** (W226; water.md, "A body drawn from the live
    // state"): its rest pose is parked flat, so a simplifier sees no error in any collapse and
    // its coarse levels would carry none while the pool lifts their few vertices to the surface.
    placed.finest_only = body.grid;
    // The map first and the mesh last: a mesh under its name means both are there.
    const std::string map_path = stem + ".depth";
    for (const auto& [path, file] :
         {std::pair<const std::string*, std::span<const u8>>{&map_path, map_bytes},
          std::pair<const std::string*, std::span<const u8>>{&placed.path, bytes}}) {
      if (io::exists(*path)) continue;
      if (io::make_directories(mesh_dir) != io::Status::Ok) {
        if (error != nullptr) *error = entry.where + ": cannot create " + mesh_dir;
        return false;
      }
      const io::Status status = io::write_file_atomic(
          *path, std::string_view(reinterpret_cast<const char*>(file.data()), file.size()));
      if (status != io::Status::Ok) {
        if (error != nullptr)
          *error = entry.where + ": cannot write " + *path + ": " + io::status_name(status);
        return false;
      }
    }
    out.meshes.push_back(std::move(placed));
    scene_gen::Placement placement;
    placement.position = body.center;
    placement.mesh = out.meshes.size() - 1;  // body k's own mesh: k less a claimed body before it
    out.instances.push_back(placement);
  }
  return true;
}

constexpr scene_gen::PlacementGeneratorDesc k_water{
    .name = "water", .open = &open, .close = &close, .expand = &expand};
const scene_gen::Registrar k_water_registrar{k_water};

// **Channels** (channel.h; water.md, "Channels"; roadmap S96): the scene's `water_channels`, which
// the renderer's reader hands to the generator "water_channel" after the bodies, as
// `{"channels": [...]}`. One mesh and one placement per channel, in order — mesh k and instance k
// are channel k — the instance at the channel's origin, unrotated. The files are a body's: the GLB
// and the depth map beside it under one hash of both, in the same directory.
struct ChannelEntry {
  std::string where;
  std::string dir;
  Vector<Channel> channels;
  Vector<ChannelLine> lines;  // one a channel
};

bool open_channels(const JsonValue& params, const scene_gen::Context& context, void** state,
                   std::string* error) {
  auto entry = std::make_unique<ChannelEntry>();
  entry->where = std::string(context.where);
  entry->dir = std::string(context.dir);
  const JsonValue* channels = params.find("channels");
  if (channels == nullptr || !channels->is_array()) {
    if (error != nullptr)
      *error = entry->where + ": the water channel generator's params have no \"channels\"";
    return false;
  }
  for (usize i = 0; i < channels->size(); ++i) {
    scene::WaterChannel block;
    schema::ReadContext ctx;
    if (!schema::from_json(block, (*channels)[i], ctx) || !ctx.ok()) {
      if (error != nullptr)
        *error = entry->where + " " + std::to_string(i) + ": " + schema_errors(ctx);
      return false;
    }
    Channel channel;
    std::string why;
    if (!read_channel(block, channel, &why)) {
      if (error != nullptr) *error = entry->where + " " + std::to_string(i) + ": " + why;
      return false;
    }
    entry->channels.push_back(std::move(channel));
  }
  // **Where channels meet** (channel.h, "Where channels meet"; S108): every channel's line once,
  // and which of its two ends stand in another channel's water (round, not cut square), before
  // any sheet is built, since a channel is cut against its neighbours as they will be drawn.
  entry->lines.reserve(entry->channels.size());
  for (const Channel& channel : entry->channels)
    entry->lines.push_back(channel_line(channel));
  Vector<u8> caps(entry->channels.size() * 2);
  for (u32 k = 0; k < entry->channels.size(); ++k) {
    bool head = false;
    bool tail = false;
    (void)channel_joins(entry->channels, entry->lines, k, head, tail);
    caps[2 * k] = head ? 1 : 0;
    caps[2 * k + 1] = tail ? 1 : 0;
  }
  for (u32 k = 0; k < entry->channels.size(); ++k) {
    entry->channels[k].cap_head = caps[2 * k] != 0;
    entry->channels[k].cap_tail = caps[2 * k + 1] != 0;
  }
  *state = entry.release();
  return true;
}

void close_channels(void* state) noexcept { delete static_cast<ChannelEntry*>(state); }

bool expand_channels(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
                     std::string* error) {
  const ChannelEntry& entry = *static_cast<const ChannelEntry*>(state);
  std::string ddc(context.ddc);
  if (ddc.empty()) {
    std::error_code ec;
    const std::filesystem::path from = std::filesystem::absolute(
        std::filesystem::path(entry.dir.empty() ? std::string(".") : entry.dir), ec);
    if (!ec) ddc = geometry::find_ddc_root(from.generic_string());
  }
  const std::string mesh_dir =
      !ddc.empty() ? io::join_path(ddc, "water") : resolve(entry.dir, "water");
  // The depth map is the level less the ground the scene draws, as it stands now (a body's rule).
  const scene_gen::Ground& ground = context.stand.present() ? context.stand : context.ground;
  for (u32 k = 0; k < entry.channels.size(); ++k) {
    const Channel& channel = entry.channels[k];
    ChannelMesh mesh;
    bool head = false;
    bool tail = false;
    const ChannelJoins joins = channel_joins(entry.channels, entry.lines, k, head, tail);
    build_channel_mesh(channel, mesh, &joins);
    if (mesh.mesh.indices.empty()) {
      // A channel with no drawn stretch (every station over its bank: channel.h, `stretch_drawn`)
      // has no sheet. Mesh k is still channel k: an entry with no path, which the reader skips.
      scene_gen::PlacementMesh none;
      none.name = "water/" + (channel.name.empty() ? "channel" + std::to_string(k) : channel.name);
      out.meshes.push_back(std::move(none));
      scene_gen::Placement nowhere;
      nowhere.position = channel.origin;
      nowhere.mesh = k;
      out.instances.push_back(nowhere);
      continue;
    }
    const Vector<u8> glb = mesh_glb(mesh.mesh, Vec3{0.30f, 0.55f, 0.50f}, 0.08f);
    DepthMap map;
    build_channel_depth_map(channel, mesh, ground, map, &joins);
    const Vector<u8> map_file = depth_map_bytes(map);
    const std::span<const u8> bytes(glb.data(), glb.size());
    const std::span<const u8> map_bytes(map_file.data(), map_file.size());
    const std::string stem = io::join_path(mesh_dir, body_file_stem(bytes, map_bytes));
    scene_gen::PlacementMesh placed;
    placed.path = stem + ".glb";
    placed.name = "water/" + (channel.name.empty() ? "channel" + std::to_string(k) : channel.name);
    const std::string map_path = stem + ".depth";
    for (const auto& [path, file] :
         {std::pair<const std::string*, std::span<const u8>>{&map_path, map_bytes},
          std::pair<const std::string*, std::span<const u8>>{&placed.path, bytes}}) {
      if (io::exists(*path)) continue;
      if (io::make_directories(mesh_dir) != io::Status::Ok) {
        if (error != nullptr) *error = entry.where + ": cannot create " + mesh_dir;
        return false;
      }
      const io::Status status = io::write_file_atomic(
          *path, std::string_view(reinterpret_cast<const char*>(file.data()), file.size()));
      if (status != io::Status::Ok) {
        if (error != nullptr)
          *error = entry.where + ": cannot write " + *path + ": " + io::status_name(status);
        return false;
      }
    }
    out.meshes.push_back(std::move(placed));
    scene_gen::Placement placement;
    placement.position = channel.origin;
    placement.mesh = k;
    out.instances.push_back(placement);
  }
  return true;
}

constexpr scene_gen::PlacementGeneratorDesc k_water_channel{.name = "water_channel",
                                                            .open = &open_channels,
                                                            .close = &close_channels,
                                                            .expand = &expand_channels};
const scene_gen::Registrar k_water_channel_registrar{k_water_channel};

}  // namespace

}  // namespace engine::water
