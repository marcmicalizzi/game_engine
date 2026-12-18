#pragma once

// Building a `.tex` from a source image (docs/subsystems/texture.md, docs/plan/07-content-
// pipeline.md §7.3): the mip chain, the block compression, and the derived-data cache key that
// addresses the result. A pure function of the source's bytes and the options — **not of the
// compiler, the instruction set, the C library or the thread count** — because the output lives in
// a content-addressed cache that more than one machine reads (ADR-0035, and the same rule the
// cluster build keeps). Every floating-point step here is IEEE arithmetic and `sqrt`; the sRGB
// transfer function is two committed tables rather than `std::pow`; the resampling kernel is a
// polynomial; parallel work writes fixed slots and nothing is merged by completion order.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/texture/texture_file.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::jobs {
class JobSystem;
}

namespace engine::texture {

// Bumped whenever the builder changes in a way that makes an old cache entry wrong — the filter,
// an encoder setting, the level-0 rule for normal maps, the encoders' pin. It is not the file
// format version: a cache miss is cheap, a wrong texture is not.
// 1: the first texture build (2026-09-24).
// 2: optional normal-variance chain (R97, 2026-10-26).
inline constexpr u32 k_texture_cache_version = 2;

// Mixed into the key of a **mask's** build alone (`alpha_cutoff` not zero), so a change to how a
// mask's chain is made rebuilds the masks of a cache and nothing else in it.
// 1 (implicit, never mixed): each level's share of *texels* at the cutoff held to level 0's.
// 2: each level's share of its *bilinearly filtered surface* at the cutoff held to level 0's
//    (G203, 2026-11-14): what a sampler draws, which the texel count overstated on thin masks.
inline constexpr u32 k_alpha_mask_version = 2;

// What a build is asked for. `format` may be `auto`, which `resolve_texture_format` turns into a
// concrete format from the options and what the source stored.
enum class FormatChoice : u8 {
  automatic = 0,
  rgba8 = 1,
  bc1 = 2,
  bc3 = 3,
  bc4 = 4,
  bc5 = 5,
  bc7 = 6
};

// What the mip filter reads past an edge of the image, along one axis: the edge texel again
// (`clamp`, what a clamp-to-edge sampler reads), the opposite edge (`repeat`, what a tiling
// texture is), or the image reflected (`mirror`, a mirrored-repeat sampler's neighbour). It is the
// sampler's wrap mode seen from the build: a level whose edges were filtered as clamped is not the
// level a repeating sampler ought to be reading, because the texels across its seam are the
// other side of the image, not more of the same edge (texture.md, "The mip chain").
enum class EdgeMode : u8 { clamp = 0, repeat = 1, mirror = 2 };

struct TextureBuildOptions {
  FormatChoice format = FormatChoice::automatic;
  ColorSpace color_space = ColorSpace::srgb;  // what the source's bytes are
  bool normal_map = false;  // a tangent-space normal map: renormalized, filtered as vectors
  bool mips = true;         // the full chain to 1x1; false writes level 0 alone
  EdgeMode edge_x = EdgeMode::clamp;  // across the left and right edges (the sampler's wrap s)
  EdgeMode edge_y = EdgeMode::clamp;  // across the top and bottom edges (its wrap t)
  // **An alpha-tested mask** (texture.md, "Alpha-tested masks"): the cutoff of the material that
  // tests this image's alpha, as an 8-bit code (`round(cutoff * 255)`, clamped to 1..255), or 0 for
  // an image no material tests. With a cutoff and a source that has alpha, the build dilates the
  // colour under the mask (`k_alpha_dilation_texels` rings of the texels that pass) so the filtered
  // fringe is the leaf's colour and not the black or white an editor left under the cut, and scales
  // every level's alpha so that the share of the level's **filtered surface** at or above the
  // cutoff stays level 0's (Castaño 2010, "Computing alpha mipmaps", measured as a bilinear sampler
  // reads the level: `alpha_coverage_filtered`): a mask filtered as stored loses coverage down the
  // chain, and a tree's far leaves thin to nothing. The cutoff is part of the options and so of the
  // cache key: one image tested at two cutoffs is two textures.
  u8 alpha_cutoff = 0;
  // **The level 0 an asset's nearest view can use** (texture.md, "Sized by the asset"; roadmap
  // G14): 0, the default, keeps the source's own level 0. Otherwise a power of two, 1 to 16,384:
  // the texels along the image's **shorter** side that the asset's closest view still resolves
  // (`needed_side`, texel_density.h), and the built texture's level 0 is the smallest level of the
  // source's chain whose shorter side is at least this many. The levels kept are **the uncapped
  // chain's own levels, byte for byte** — the chain is filtered from the source as always and the
  // levels above are not stored — so wherever a sampler reads level `k` or coarser the picture is
  // the uncapped texture's exactly. Part of the options and so of the key: a build that states no
  // cap keeps the key it always had.
  u32 needed_side = 0;
  // **An atlas of tiles whose coverage is held tile by tile** (texture.md, "An atlas of tiles";
  // roadmap G248): 0, the default, holds a mask's coverage over the whole image as above. Otherwise
  // the side of the atlas's square tiles in texels, a power of two from 2 to 16,384 that divides
  // both sides of the source, and only for a mask (`alpha_cutoff` not zero): each tile's chain is
  // filtered from that tile alone, its edges clamped, down to the level where it is one texel, and
  // at every level where it is two texels or more each tile's filtered coverage is held to that
  // tile's own at level 0. The levels past one texel a tile are the whole image's again, filtered
  // from that level. A whole-image hold keeps the atlas's sum and lets it move between tiles: a
  // tile whose mask is elastic (soft alpha that a small scale grows) takes the share a thin tile
  // loses, and a card that samples the thin tile is drawn thinner (the sward's cards, x0.55 of the
  // near form on the rasterizer at G236's hand-off). Part of the options and so of the key: a build
  // that states no tile keeps the key it always had.
  u32 coverage_tile = 0;
};

// The largest `needed_side` (2^14, the build's largest side).
inline constexpr u32 k_max_needed_side = 16384;

// Whether `options.coverage_tile` can be built over a `width` x `height` source: zero, or a power
// of two from 2 to 16,384 that divides both sides, with a cutoff named.
bool coverage_tile_fits(const TextureBuildOptions& options, u32 width, u32 height) noexcept;

// How many of the source's levels a build with `needed_side` leaves out: the largest `k` whose
// level, `max(1, width >> k)` by `max(1, height >> k)`, still has a shorter side of at least
// `needed_side` (as the options word keeps it, a power of two), and never past the chain's last
// level. 0 when `needed_side` is 0 or the source is no larger than it. An unmipped build (`mips`
// false) keeps that one level alone.
u32 texture_levels_dropped(u32 width, u32 height, u32 needed_side) noexcept;

// How many rings of texels the colour under a mask is grown into (`alpha_cutoff`): enough that a
// level-4 texel's 2x2 footprint, sixteen source texels on a side, still reads the leaf's colour at
// the edge where the bilinear filter mixes in what is under the cut.
inline constexpr u32 k_alpha_dilation_texels = 8;

// The share of `level`'s texels whose alpha is at or above `cutoff` (8-bit, as the mask test reads
// it): a nearest sampler's coverage. 0 for an empty level.
f64 alpha_coverage(std::span<const u8> rgba, u32 width, u32 height, u8 cutoff) noexcept;

// The share of the level's **bilinearly filtered surface** at or above `cutoff`: what a linear
// sampler draws of the mask, and what the build holds every level of a mask's chain to (texture.md,
// "Alpha-tested masks"). Sixteen samples a texel, four a side at eighths of it, each the blend of
// the texel and its three neighbours on that side that a bilinear tap makes there, read past an
// edge as the sampler's wrap reads it. Integers only (the blend's weights are eighths), so the
// share is the same number on every compiler. A texel that just reaches the cutoff among
// neighbours below it counts once for `alpha_coverage` and for nothing here, which is the
// difference between the two on a thin mask.
f64 alpha_coverage_filtered(std::span<const u8> rgba, u32 width, u32 height, u8 cutoff,
                            EdgeMode edge_x = EdgeMode::clamp,
                            EdgeMode edge_y = EdgeMode::clamp) noexcept;

// The build's two passes over a mask, public because the tests measure them: the colour of every
// texel below `cutoff` replaced, ring by ring for `rings` rings, by the average of its passing (or
// already filled) 8-neighbours; and a level's alpha scaled by `cutoff / t`, rounded down and
// clamped to 255, where `t` is the 8-bit alpha (the largest of the closest) at which the scaled
// level's filtered coverage (`alpha_coverage_filtered`) is closest to `coverage`. The coverage
// falls as `t` rises, so `t` is found by bisection, each trial the scaled level measured whole:
// the clamp at 255 takes coverage back that the scale alone would give, and only the measurement
// knows how much.
void dilate_under_mask(Vector<u8>& rgba, u32 width, u32 height, u8 cutoff, u32 rings);
void preserve_alpha_coverage(Vector<u8>& rgba, u32 width, u32 height, u8 cutoff, f64 coverage,
                             EdgeMode edge_x = EdgeMode::clamp, EdgeMode edge_y = EdgeMode::clamp);

const char* format_choice_name(FormatChoice choice) noexcept;
bool parse_format_choice(std::string_view name, FormatChoice& out) noexcept;
const char* edge_mode_name(EdgeMode mode) noexcept;
bool parse_edge_mode(std::string_view name, EdgeMode& out) noexcept;

// The options as one non-zero word, for the cache key and for the record a `.clusters` container
// keeps per image (geometry::ClusterFileTexture::options): bits 0..3 the format choice, bit 4 sRGB,
// bit 5 normal map, bit 6 mips, bit 7 always set so that no valid packing is zero — zero is the
// record's "no texture wanted" — bits 8..9 `edge_x` and 10..11 `edge_y`, bits 16..23 the mask's
// `alpha_cutoff`, bits 12..15 the cap (`needed_side`: 0 for none, else log2 of it plus one; a
// `needed_side` that is not a power of two packs as the next one up, and one past
// `k_max_needed_side` as no cap), bits 24..27 the coverage tile (`coverage_tile`: 0 for none, else
// log2 of it, 1 to 14; G248). Clamped edges, no cutoff, no cap and no tile pack to zero there, so
// every word written before any of them existed means what it meant (and keys the same texture).
// `unpack` refuses a word with unknown bits, an unknown format or an unknown edge mode.
u32 pack_texture_options(const TextureBuildOptions& options) noexcept;
bool unpack_texture_options(u32 packed, TextureBuildOptions& out) noexcept;

// `auto`: a normal map is BC5; a one-channel linear source is BC4; everything else is BC7 (sRGB or
// linear as asked). An explicit format is checked: BC4 and BC5 have no sRGB form, so asking for
// either with sRGB is refused rather than silently stored linear. `source_channels` is what the
// file stored (1 to 4).
bool resolve_texture_format(const TextureBuildOptions& options, u32 source_channels,
                            TextureFormat& out, std::string* error = nullptr) noexcept;

// The derived-data cache key: the source's content hash (`hash_bytes` over its encoded bytes)
// mixed with the packed options and `k_texture_cache_version`. Nothing about the machine.
u64 texture_cache_key(u64 source_hash, const TextureBuildOptions& options) noexcept;

// "<ddc_root>/textures/<key as 16 lower-case hex digits>.tex".
std::string texture_cache_path(std::string_view ddc_root, u64 key);

// What one build did and what it cost, for the tool's JSON line.
struct TextureBuildReport {
  f64 decode_ms = 0.0;
  f64 mip_ms = 0.0;
  f64 encode_ms = 0.0;
  // Level 0 decoded back and compared with the level the encoder was given, over the channels the
  // format stores: RGB for bc1, RGBA for bc3/bc7/rgba8, R for bc4, RG for bc5. Infinity when
  // identical.
  f64 psnr = 0.0;
  u32 max_error = 0;  // the largest per-channel difference, 0..255
};

// Builds from 8-bit pixels: `rgba` is `width * height * 4` bytes, rows top first. `source_channels`
// is what the file stored (it chooses `auto`'s format and is recorded). `pool` spreads the mip
// filter's rows and the encoder's block rows over the performance pool; null runs on the calling
// thread, and the bytes are the same either way. The identity words are left zero: see the next.
bool build_texture(std::span<const u8> rgba, u32 width, u32 height, u32 source_channels,
                   const TextureBuildOptions& options, TextureData& out, jobs::JobSystem* pool,
                   std::string* error = nullptr, TextureBuildReport* report = nullptr);

// Decodes an encoded image (PNG, JPEG, TGA, BMP through foundation/image) and builds it, recording
// `hash_bytes(encoded)` and `texture_cache_key` over it as the texture's identity — so that what
// this writes is exactly the entry `texture_cache_path` names for those bytes and options.
bool build_texture_from_encoded(std::span<const u8> encoded, const TextureBuildOptions& options,
                                TextureData& out, jobs::JobSystem* pool,
                                std::string* error = nullptr, TextureBuildReport* report = nullptr);

// ---- the pieces, public because the tests and the tool measure them -----------------------------

// sRGB <-> linear without the C library: a 256-entry decode table and the 255 thresholds between
// consecutive codes (the linear value whose sRGB encoding is exactly n + 0.5 over 255), both taken
// once in double precision and committed. `linear_to_srgb8` is a binary search over the thresholds,
// so it is exact rounding of the true transfer function up to the tables' own float rounding, and
// `linear_to_srgb8(srgb8_to_linear(n)) == n` for every n.
f32 srgb8_to_linear(u8 code) noexcept;
u8 linear_to_srgb8(f32 linear) noexcept;
std::span<const f32> srgb_decode_table() noexcept;     // 256 entries
std::span<const f32> srgb_threshold_table() noexcept;  // 255 entries

// How a level's texels are filtered: colour in linear light (the source is sRGB), data as stored
// (linear), or unit vectors (a tangent-space normal map: decoded to -1..1, filtered, renormalized).
enum class MipMode : u8 { srgb, linear, normal };

// The Mitchell-Netravali cubic (B = C = 1/3) the chain is filtered with, at `x` in units of the
// *destination* texel. Support [-2, 2]. A polynomial, so every compiler evaluates it identically.
f32 mip_kernel(f32 x) noexcept;

// One level of a chain in 8-bit RGBA.
struct MipLevel {
  u32 width = 0;
  u32 height = 0;
  Vector<u8> rgba;
};

// The chain from `rgba` down to 1x1 (or level 0 alone without `mips`). Level 0 is the source's
// bytes unchanged for `srgb` and `linear`; for `normal` it is the source renormalized (a vector the
// 8-bit quantization left short of unit is put back on the sphere, because a two-channel format
// reconstructs z from x and y and would otherwise reconstruct the wrong direction). Every further
// level is filtered from the previous level's floats, not from its 8-bit rounding, by a separable
// Mitchell-Netravali kernel at the exact ratio of the two sizes, so an odd side is filtered rather
// than dropped. A tap past an edge reads what the sampler the texture is read through would read
// there: `edge_x` and `edge_y` (clamp by default).
void build_mip_chain(std::span<const u8> rgba, u32 width, u32 height, MipMode mode, bool mips,
                     Vector<MipLevel>& out, jobs::JobSystem* pool = nullptr,
                     EdgeMode edge_x = EdgeMode::clamp, EdgeMode edge_y = EdgeMode::clamp);

// Toksvig shortening, 1 - length(mean(unit source normal)), in R. Positive Mitchell taps,
// renormalized to sum to one: negative weights are not a distribution. Intermediate means are
// never normalized or quantized; level 0 is zero. Edges match the normal map's sampler.
void build_normal_variance_chain(std::span<const u8> rgba, u32 width, u32 height, bool mips,
                                 Vector<MipLevel>& out, jobs::JobSystem* pool = nullptr,
                                 EdgeMode edge_x = EdgeMode::clamp,
                                 EdgeMode edge_y = EdgeMode::clamp);

// Encodes one level of RGBA8 into `format`'s blocks (`texture_level_bytes` of them). Normal maps
// go to BC5 as R and G; BC4 takes R. `perceptual` weights BC7's error in YCbCr, which is right for
// sRGB colour and wrong for data.
void encode_level(TextureFormat format, std::span<const u8> rgba, u32 width, u32 height,
                  bool perceptual, std::span<u8> out, jobs::JobSystem* pool = nullptr);

// Decodes one level back to RGBA8, as a GPU samples it at the texel centers: BC4 fills R and
// leaves G and B zero and A 255, BC5 fills R and G and leaves B zero, which is also what Vulkan
// returns for those formats. For tests and for the tool's error figure.
bool decode_level(TextureFormat format, std::span<const u8> blocks, u32 width, u32 height,
                  Vector<u8>& rgba, std::string* error = nullptr);

}  // namespace engine::texture
