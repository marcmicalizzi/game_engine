// A built wind tile's file (wind_tile_cache.h; roadmap W216; docs/subsystems/wind_field.md, "A built
// tile kept and read back").
#include <core/hash/hash.h>
#include <core/time/time.h>
#include <systems/renderer/wind_places.h>
#include <systems/renderer/wind_tile_cache.h>

#include <bit>
#include <cstring>
#include <type_traits>

namespace engine::renderer {

namespace {

static_assert(sizeof(gfx::WindCell) == 4 && std::is_trivially_copyable_v<gfx::WindCell>,
              "a kept tile's cells are laid over WindCell: a change of it is a new section kind");

constexpr u32 k_hash_offset = 24;
constexpr u32 k_hashed_from = 32;
constexpr u32 k_place_bytes = 32;
constexpr u32 k_account_bytes = 16;
constexpr u32 k_written_sections = 5;

// The most bytes a file of this format has any use for: the largest tile a scene may ask for
// (`k_wind_place_max_cells` a side, `k_wind_place_max_layers` slices), its heights, and a mebibyte
// for the header, the table and a kind added later. A file past it is refused unread.
constexpr u64 k_most_bytes = u64{k_wind_place_max_cells} * k_wind_place_max_cells *
                                 (u64{k_wind_place_max_layers} * gfx::k_wind_place_sectors *
                                      sizeof(gfx::WindCell) +
                                  1u) +
                             (u64{1} << 20);

void put_u32(std::string& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}
void put_u64(std::string& out, u64 v) {
  put_u32(out, static_cast<u32>(v & 0xffffffffu));
  put_u32(out, static_cast<u32>(v >> 32));
}
void set_u64(std::string& out, usize at, u64 v) {
  for (u32 i = 0; i < 8; ++i)
    out[at + i] = static_cast<char>((v >> (8 * i)) & 0xffu);
}
u32 get_u32(std::string_view bytes, u64 at) noexcept {
  u32 v = 0;
  for (u32 i = 0; i < 4; ++i)
    v |= u32{static_cast<u8>(bytes[static_cast<usize>(at) + i])} << (8 * i);
  return v;
}
u64 get_u64(std::string_view bytes, u64 at) noexcept {
  return u64{get_u32(bytes, at)} | (u64{get_u32(bytes, at + 4)} << 32);
}
constexpr u64 on_eight(u64 n) noexcept { return (n + 7u) & ~u64{7}; }

struct Written {
  WindTileSection kind;
  u32 element_bytes;
  u64 count;
};

// One section of a file as its table places it; `there` false for a kind the file does not have.
struct Found {
  u64 offset = 0;
  u64 count = 0;
  bool there = false;
};

bool refuse(std::string& why, const char* sentence) {
  why = sentence;
  return false;
}

}  // namespace

std::string wind_tile_dir(std::string_view ddc_root) { return io::join_path(ddc_root, "wind"); }

std::string wind_tile_path(std::string_view ddc_root, u64 key) {
  constexpr const char* k_digits = "0123456789abcdef";
  std::string name(16, '0');
  for (u32 i = 0; i < 16; ++i)
    name[15u - i] = k_digits[(key >> (4 * i)) & 0xfu];
  name += ".wind";
  return io::join_path(wind_tile_dir(ddc_root), name);
}

bool wind_tile_is(const gfx::WindFieldTile& tile, const gfx::WindFieldBuildDesc& desc) noexcept {
  if (tile.corner_x_mm != desc.corner_x_mm || tile.corner_z_mm != desc.corner_z_mm ||
      tile.nx != desc.nx || tile.nz != desc.nz || tile.cell_m != static_cast<f32>(desc.cell_m) ||
      tile.ground_y != static_cast<f32>(desc.ground_y) || tile.layers_m.empty())
    return false;
  if (!desc.layers_m.empty()) {
    if (tile.layers_m.size() != desc.layers_m.size()) return false;
    for (u32 l = 0; l < tile.layers_m.size(); ++l)
      if (tile.layers_m[l] != static_cast<f32>(desc.layers_m[l])) return false;
  }
  const u64 cells = u64{tile.nx} * tile.nz;
  return tile.blend_m.size() == cells &&
         tile.cells.size() == cells * tile.layers_m.size() * gfx::k_wind_place_sectors;
}

u64 wind_tile_content_hash(std::string_view bytes) noexcept {
  if (bytes.size() < k_wind_tile_header_bytes) return 0;
  return hash_bytes(bytes.data() + k_hashed_from, bytes.size() - k_hashed_from,
                    hash_combine(k_hash_seed, get_u64(bytes, 8)));
}

void encode_wind_tile(const gfx::WindFieldTile& tile, const WindTileAccount& account,
                      const gfx::WindFieldTileKey& key, std::string& out) {
  const Written sections[k_written_sections] = {
      {WindTileSection::Place, k_place_bytes, 1},
      {WindTileSection::Layers, 4, tile.layers_m.size()},
      {WindTileSection::Cells, static_cast<u32>(sizeof(gfx::WindCell)), tile.cells.size()},
      {WindTileSection::Heights, 1, tile.blend_m.size()},
      {WindTileSection::Account, k_account_bytes, 1}};
  u64 at = k_wind_tile_header_bytes + u64{k_written_sections} * k_wind_tile_section_bytes;
  u64 offsets[k_written_sections] = {};
  for (u32 s = 0; s < k_written_sections; ++s) {
    offsets[s] = at;
    at = on_eight(at + sections[s].count * sections[s].element_bytes);
  }
  out.clear();
  out.reserve(static_cast<usize>(at));
  put_u32(out, k_wind_tile_magic);
  put_u32(out, k_wind_tile_layout);
  put_u64(out, key.key);
  put_u64(out, at);
  put_u64(out, 0);  // the content hash, set last
  put_u32(out, key.version);
  put_u32(out, k_written_sections);
  for (u32 s = 0; s < k_written_sections; ++s) {
    put_u32(out, static_cast<u32>(sections[s].kind));
    put_u32(out, sections[s].element_bytes);
    put_u64(out, offsets[s]);
    put_u64(out, sections[s].count);
  }
  const auto pad = [&out] { out.resize(static_cast<usize>(on_eight(out.size())), '\0'); };
  put_u64(out, static_cast<u64>(tile.corner_x_mm));
  put_u64(out, static_cast<u64>(tile.corner_z_mm));
  put_u32(out, tile.nx);
  put_u32(out, tile.nz);
  put_u32(out, std::bit_cast<u32>(tile.cell_m));
  put_u32(out, std::bit_cast<u32>(tile.ground_y));
  for (const f32 layer : tile.layers_m)
    put_u32(out, std::bit_cast<u32>(layer));
  pad();
  if (!tile.cells.empty())
    out.append(reinterpret_cast<const char*>(tile.cells.data()),
               usize{tile.cells.size()} * sizeof(gfx::WindCell));
  pad();
  if (!tile.blend_m.empty())
    out.append(reinterpret_cast<const char*>(tile.blend_m.data()), usize{tile.blend_m.size()});
  pad();
  put_u64(out, account.clamped);
  put_u32(out, account.capped);
  put_u32(out, 0);
  set_u64(out, k_hash_offset, wind_tile_content_hash(out));
}

bool decode_wind_tile(std::string_view bytes, const gfx::WindFieldTileKey& key,
                      const gfx::WindFieldBuildDesc& desc, gfx::WindFieldTile& out,
                      WindTileAccount& account, std::string& why) {
  out = gfx::WindFieldTile{};
  account = WindTileAccount{};
  if (bytes.size() < k_wind_tile_header_bytes) return refuse(why, "it is shorter than its header");
  if (get_u32(bytes, 0) != k_wind_tile_magic) return refuse(why, "it is not a wind tile's file");
  if (get_u32(bytes, 4) != k_wind_tile_layout) return refuse(why, "its layout is another version");
  if (get_u64(bytes, 8) != key.key) return refuse(why, "it was built for another key");
  if (get_u32(bytes, 32) != key.version) return refuse(why, "its builder is another version");
  if (get_u64(bytes, 16) != bytes.size()) return refuse(why, "it is not the length it says");
  if (get_u64(bytes, k_hash_offset) != wind_tile_content_hash(bytes))
    return refuse(why, "its bytes are not the ones that were written");
  // Past here the bytes are some writer's own; its counts are still held to them, since a writer
  // may be wrong.
  const u32 sections = get_u32(bytes, 36);
  if (sections > k_wind_tile_max_sections ||
      u64{sections} * k_wind_tile_section_bytes > bytes.size() - k_wind_tile_header_bytes)
    return refuse(why, "its section table does not fit it");
  const Written known[k_written_sections] = {
      {WindTileSection::Place, k_place_bytes, 1},
      {WindTileSection::Layers, 4, 0},
      {WindTileSection::Cells, static_cast<u32>(sizeof(gfx::WindCell)), 0},
      {WindTileSection::Heights, 1, 0},
      {WindTileSection::Account, k_account_bytes, 1}};
  Found found[k_written_sections];
  for (u32 s = 0; s < sections; ++s) {
    const u64 record = k_wind_tile_header_bytes + u64{s} * k_wind_tile_section_bytes;
    const u32 kind = get_u32(bytes, record);
    const u32 element = get_u32(bytes, record + 4);
    const u64 offset = get_u64(bytes, record + 8);
    const u64 count = get_u64(bytes, record + 16);
    for (u32 k = 0; k < k_written_sections; ++k) {
      if (kind != static_cast<u32>(known[k].kind)) continue;
      if (found[k].there) return refuse(why, "it has one section twice");
      if (element != known[k].element_bytes)
        return refuse(why, "a section's element is another size");
      if (offset > bytes.size() || count > (bytes.size() - offset) / element)
        return refuse(why, "a section runs past its end");
      found[k] = Found{offset, count, true};
    }
  }
  for (const Found& f : found)
    if (!f.there) return refuse(why, "a section is missing");
  const Found& place = found[0];
  const Found& layers = found[1];
  const Found& cells = found[2];
  const Found& heights = found[3];
  const Found& said = found[4];
  if (place.count != 1 || said.count != 1)
    return refuse(why, "a section of one element has another count");
  // The sizes the desc asks for, before anything is made of the file's own.
  const u64 ground_cells = u64{desc.nx} * desc.nz;
  if (layers.count == 0 || layers.count > k_wind_place_max_layers ||
      heights.count != ground_cells ||
      cells.count != ground_cells * layers.count * gfx::k_wind_place_sectors)
    return refuse(why, "it is a tile of another size");
  out.corner_x_mm = static_cast<i64>(get_u64(bytes, place.offset));
  out.corner_z_mm = static_cast<i64>(get_u64(bytes, place.offset + 8));
  out.nx = get_u32(bytes, place.offset + 16);
  out.nz = get_u32(bytes, place.offset + 20);
  out.cell_m = std::bit_cast<f32>(get_u32(bytes, place.offset + 24));
  out.ground_y = std::bit_cast<f32>(get_u32(bytes, place.offset + 28));
  for (u64 l = 0; l < layers.count; ++l)
    out.layers_m.push_back(std::bit_cast<f32>(get_u32(bytes, layers.offset + 4 * l)));
  out.cells.resize(static_cast<u32>(cells.count));
  if (cells.count != 0)
    std::memcpy(static_cast<void*>(out.cells.data()), bytes.data() + cells.offset,
                static_cast<usize>(cells.count) * sizeof(gfx::WindCell));
  out.blend_m.resize(static_cast<u32>(heights.count));
  if (heights.count != 0)
    std::memcpy(out.blend_m.data(), bytes.data() + heights.offset,
                static_cast<usize>(heights.count));
  account.clamped = get_u64(bytes, said.offset);
  account.capped = get_u32(bytes, said.offset + 8);
  if (!wind_tile_is(out, desc)) {
    out = gfx::WindFieldTile{};
    account = WindTileAccount{};
    return refuse(why, "it is a tile of another place");
  }
  return true;
}

WindTileRead read_wind_tile(std::string_view ddc_root, const gfx::WindFieldTileKey& key,
                            const gfx::WindFieldBuildDesc& desc, gfx::WindFieldTile& out,
                            WindTileAccount& account, std::string& why) {
  const std::string path = wind_tile_path(ddc_root, key.key);
  io::FileInfo info;
  io::Status status = io::stat_file(path, info);
  // `NotDirectory`: a file stands where one of the root's directories would, so nothing is kept.
  if (status == io::Status::NotFound || status == io::Status::NotDirectory)
    return WindTileRead::absent;
  if (status == io::Status::Ok && info.is_directory) status = io::Status::IsDirectory;
  if (status == io::Status::Ok && info.size > k_most_bytes) {
    why = "it is larger than any wind tile";
    return WindTileRead::refused;
  }
  std::string bytes;
  if (status == io::Status::Ok) status = io::read_file(path, bytes);
  // Taken away between the look and the read: no file, as if it had never been there.
  if (status == io::Status::NotFound) return WindTileRead::absent;
  if (status != io::Status::Ok) {
    why = std::string("it cannot be read: ") + io::status_name(status);
    return WindTileRead::refused;
  }
  return decode_wind_tile(bytes, key, desc, out, account, why) ? WindTileRead::hit
                                                               : WindTileRead::refused;
}

io::Status write_wind_tile(std::string_view ddc_root, const gfx::WindFieldTileKey& key,
                           const gfx::WindFieldTile& tile, const WindTileAccount& account) {
  if (const io::Status made = io::make_directories(wind_tile_dir(ddc_root)); made != io::Status::Ok)
    return made;
  std::string bytes;
  encode_wind_tile(tile, account, key, bytes);
  return io::publish_file(wind_tile_path(ddc_root, key.key), bytes);
}

u32 sweep_wind_tiles(std::string_view ddc_root) {
  return io::sweep_publish_temps(wind_tile_dir(ddc_root), ".wind", time::wall_unix_ms());
}

}  // namespace engine::renderer
