#pragma once

// **A built wind tile, kept and read back** (roadmap W216; docs/subsystems/wind_field.md, "A built
// tile kept and read back"): a tile of a scene's wind field is a function of its build desc alone
// and its solve is seconds to minutes, so the runner that builds one keeps it under the
// derived-data root as `<ddc>/wind/<key>.wind`, and the runner that next wants the same key reads
// it instead. Of the shape of the other content-addressed caches (the built meshes, the built
// textures, the baked micromaps): the key is the content's, the file says what it was built from,
// and a file that is not exactly what its key and its desc ask for is built again and never
// trusted.
//
// The key is the builder's (`gfx::WindFieldBuilder::tile_key`: everything its build reads, and its
// version); this file knows the format and the place. It names no compiler, instruction set or C
// library, because the builder's bytes do not depend on one.
//
// **The file**, every number little-endian:
//
//   0   u32  `k_wind_tile_magic`
//   4   u32  `k_wind_tile_layout`
//   8   u64  the key
//   16  u64  the whole file's bytes
//   24  u64  the content hash: every byte from 32 on, seeded by the key
//   32  u32  the builder's version (`gfx::WindFieldTileKey::version`)
//   36  u32  how many sections follow
//   40       the section table, 24 bytes a section: u32 kind, u32 element bytes, u64 offset,
//            u64 count; then each section's bytes, on 8-byte offsets, zeros between
//
// **Append-only**: a kind is never renumbered, reused or given another element, and a reader passes
// over a kind it does not know, so a later build may add one and this one still reads the file. A
// change to the fixed 40 bytes or to the table's record is a new `k_wind_tile_layout`, and a file
// of another layout is built again.

#include <core/base/types.h>
#include <domain/gfx/wind_place.h>
#include <foundation/io/vfs.h>

#include <string>
#include <string_view>

namespace engine::renderer {

inline constexpr u32 k_wind_tile_magic = 0x46544E57u;  // "WNTF" as the bytes read
inline constexpr u32 k_wind_tile_layout = 1;
inline constexpr u32 k_wind_tile_header_bytes = 40;
inline constexpr u32 k_wind_tile_section_bytes = 24;
// A table longer than this is not one this format has: refused before it is walked.
inline constexpr u32 k_wind_tile_max_sections = 64;

enum class WindTileSection : u32 {
  // One 32-byte element: i64 corner x and z in millimetres, u32 cells along x and z, and the bits
  // of the f32 cell and of the f32 ground.
  Place = 1,
  Layers = 2,   // the slices' heights, f32 bits
  Cells = 3,    // `gfx::WindCell`, four bytes, in the tile's own order
  Heights = 4,  // the blending heights, one byte a cell
  // One 16-byte element: what the build said of the tile it made (`WindTileAccount`): u64 clamped,
  // u32 capped, u32 zero. So a tile read back still says that its encoding was clamped or that a
  // sector stopped at its sweep ceiling.
  Account = 5,
};

struct WindTileAccount {
  u64 clamped = 0;
  u32 capped = 0;
};

// `<ddc_root>/wind/<key as 16 lower-case hex digits>.wind`.
std::string wind_tile_dir(std::string_view ddc_root);
std::string wind_tile_path(std::string_view ddc_root, u64 key);

// A tile is what its desc asked for: its corner, its cells, its slices and its ground, and arrays
// of exactly the sizes those give. Checked before a tile is written and after one is read, so
// neither a builder of something else nor a second desc that hashed alike puts a wrong tile in the
// view. A desc that names no slices takes whichever the builder's own are.
bool wind_tile_is(const gfx::WindFieldTile& tile, const gfx::WindFieldBuildDesc& desc) noexcept;

// The file's bytes for a tile: a function of the arguments alone.
void encode_wind_tile(const gfx::WindFieldTile& tile, const WindTileAccount& account,
                      const gfx::WindFieldTileKey& key, std::string& out);
// The content hash of a file's bytes, as its header should hold it: 0 where there is no header.
u64 wind_tile_content_hash(std::string_view bytes) noexcept;
// The tile of a file's bytes, or false and one sentence saying what was wrong. The bytes are
// evidence: every count is held to the bytes there before anything is made of its size, and the
// content hash is read before any section is.
bool decode_wind_tile(std::string_view bytes, const gfx::WindFieldTileKey& key,
                      const gfx::WindFieldBuildDesc& desc, gfx::WindFieldTile& out,
                      WindTileAccount& account, std::string& why);

enum class WindTileRead : u8 {
  hit,     // `out` is the tile
  absent,  // no file of this key
  refused  // one that is not this key's answer, or cannot be read: `why` says it; build the tile
};
WindTileRead read_wind_tile(std::string_view ddc_root, const gfx::WindFieldTileKey& key,
                            const gfx::WindFieldBuildDesc& desc, gfx::WindFieldTile& out,
                            WindTileAccount& account, std::string& why);
// Keeps a tile: the directory made, a temporary beside the entry, a rename over it
// (`io::publish_file`), so a reader sees a whole file or none and two writers of one key leave one.
// It may sleep between tries: never on a frame's thread. Anything but `Ok` leaves the entry as it
// was, and the tile in hand is as good as before.
io::Status write_wind_tile(std::string_view ddc_root, const gfx::WindFieldTileKey& key,
                           const gfx::WindFieldTile& tile, const WindTileAccount& account);
// The temporaries a killed writer left beside the entries, removed by their age
// (`io::sweep_publish_temps`); how many.
u32 sweep_wind_tiles(std::string_view ddc_root);

}  // namespace engine::renderer
