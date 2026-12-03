#include "archive.h"
#include "records.h"

#include <core/containers/hash_map.h>
#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/platform/thread.h>
#include <core/profiling/startup_trace.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <domain/geometry/cluster_file.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/tileset.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

namespace engine::tileset {

namespace {

// ---- small arithmetic ---------------------------------------------------------------------------

i64 floor_div(i64 a, i64 b) noexcept {
  const i64 q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
i64 ceil_div(i64 a, i64 b) noexcept { return -floor_div(-a, b); }
i64 clamp_i64(i64 v, i64 lo, i64 hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

std::string hex16(u64 v) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return std::string(text);
}

bool parse_hex16(std::string_view text, u64& out) noexcept {
  if (text.size() != 16) return false;
  u64 v = 0;
  for (const char c : text) {
    u64 d = 0;
    if (c >= '0' && c <= '9') {
      d = static_cast<u64>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      d = static_cast<u64>(c - 'a' + 10);
    } else {
      return false;
    }
    v = (v << 4) | d;
  }
  out = v;
  return true;
}

u64 f64_bits(f64 v) noexcept {
  u64 bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  return bits;
}

std::string diagnostics(const schema::ReadContext& ctx) {
  std::string out;
  for (const schema::Diagnostic& d : ctx.diagnostics) {
    if (!out.empty()) out += "; ";
    out += d.path + ": " + d.message;
  }
  return out;
}

bool read_json_file(const std::string& path, std::string& bytes, JsonValue& out,
                    std::string& error) {
  if (io::read_file(path, bytes) != io::Status::Ok) {
    error = "'" + path + "' could not be read";
    return false;
  }
  const JsonParseResult parsed = parse_json(bytes, out);
  if (!parsed.ok) {
    error =
        "'" + path + "' is not JSON: line " + std::to_string(parsed.line) + ": " + parsed.message;
    return false;
  }
  return true;
}

// ---- the tile file ------------------------------------------------------------------------------

// A tile's record in its level's archive is `TileHeader` (records.h), then (cells + 3)^2
// little-endian i32 millimetres.

u64 tile_bytes(u32 cells) noexcept {
  const u64 a = u64{cells} + 3;
  return sizeof(TileHeader) + a * a * sizeof(i32);
}

}  // namespace

std::string level_archive(i64 spacing_mm, i64 filter_mm) {
  return (filter_mm == 0 ? std::string() : std::string("far-")) + std::to_string(spacing_mm) +
         ".tiles";
}

// ---- the source ---------------------------------------------------------------------------------

namespace {

std::string stem_of(std::string_view path) {
  const std::string_view name = io::file_name(path);
  const usize dot = name.rfind('.');
  return std::string(dot == std::string_view::npos ? name : name.substr(0, dot));
}

bool check_field(const Heightfield& f, std::string& error) {
  if (f.width < 2 || f.height < 2 || f.width > k_max_heightfield_side ||
      f.height > k_max_heightfield_side) {
    error = "a heightfield is 2 to 65,536 points a side; this one is " + std::to_string(f.width) +
            " by " + std::to_string(f.height);
    return false;
  }
  if (f.spacing_mm < 1 || f.spacing_mm > k_max_spacing_mm) {
    error = "a heightfield's spacing is 1 to 1,000,000 mm; this one's is " +
            std::to_string(f.spacing_mm);
    return false;
  }
  // An origin within 10^9 m (T198), a route's waypoints' and a crossing's bed's bound: unbounded,
  // `origin + (width - 1) * spacing` and the build's level windows wrapped `i64`.
  if (f.origin_x_mm < -k_max_origin_mm || f.origin_x_mm > k_max_origin_mm ||
      f.origin_z_mm < -k_max_origin_mm || f.origin_z_mm > k_max_origin_mm) {
    error = "a heightfield's origin is within 10^9 m of the world's; this one is (" +
            std::to_string(f.origin_x_mm) + ", " + std::to_string(f.origin_z_mm) + ") mm";
    return false;
  }
  if (f.origin_x_mm % f.spacing_mm != 0 || f.origin_z_mm % f.spacing_mm != 0) {
    error =
        "a heightfield's origin is a whole number of its spacings, so its points are the "
        "world's lattice at that spacing; (" +
        std::to_string(f.origin_x_mm) + ", " + std::to_string(f.origin_z_mm) +
        ") mm is not one of " + std::to_string(f.spacing_mm) + " mm";
    return false;
  }
  if (!(f.vertical_mm_per_unit > 0.0) || !std::isfinite(f.vertical_mm_per_unit)) {
    error = "a heightfield's vertical_mm_per_unit is positive and finite";
    return false;
  }
  if (f.data.size() != static_cast<usize>(f.width) * f.height) {
    error = "a heightfield's grid is width times height floats";
    return false;
  }
  return true;
}

}  // namespace

bool write_heightfield(const std::string& json_path, const Heightfield& field, std::string& error) {
  if (!check_field(field, error)) return false;
  const std::string data_name = stem_of(json_path) + ".f32";
  const std::string dir(io::parent_path(json_path));
  const std::string data_path = dir.empty() ? data_name : io::join_path(dir, data_name);
  const std::string_view grid(reinterpret_cast<const char*>(field.data.data()),
                              field.data.size() * sizeof(f32));
  if (!dir.empty()) (void)io::make_directories(dir);
  if (io::write_file_atomic(data_path, grid) != io::Status::Ok) {
    error = "'" + data_path + "' could not be written";
    return false;
  }
  HeightfieldHeader header;
  header.format = std::string(k_heightfield_format);
  header.version = k_heightfield_version;
  header.width = field.width;
  header.height = field.height;
  header.spacing_mm = field.spacing_mm;
  header.origin_mm = {field.origin_x_mm, field.origin_z_mm};
  header.vertical_mm_per_unit = field.vertical_mm_per_unit;
  header.data = data_name;
  header.data_hash = hex16(hash_bytes(grid.data(), grid.size()));
  std::string text = write_json(schema::to_json(header));
  text += "\n";
  if (io::write_file_atomic(json_path, text) != io::Status::Ok) {
    error = "'" + json_path + "' could not be written";
    return false;
  }
  return true;
}

namespace {

// A heightfield's header alone, checked for its format, and `hash_bytes` over its bytes as read:
// the source hash a build's key starts from. The header records its grid's hash (`data_hash`), so
// this hash names the grid's bytes too without reading them (T126).
bool read_heightfield_header(const std::string& json_path, HeightfieldHeader& header,
                             u64& source_hash, std::string& error) {
  std::string bytes;
  JsonValue json;
  if (!read_json_file(json_path, bytes, json, error)) return false;
  schema::ReadContext ctx;
  if (!schema::from_json(header, json, ctx) || !ctx.ok()) {
    error = "'" + json_path + "' is not a heightfield header: " + diagnostics(ctx);
    return false;
  }
  if (header.format != k_heightfield_format || header.version != k_heightfield_version) {
    error = "'" + json_path + "' is format '" + header.format + "' version " +
            std::to_string(header.version) + "; this build reads " +
            std::string(k_heightfield_format) + " version 1";
    return false;
  }
  source_hash = hash_bytes(bytes.data(), bytes.size());
  return true;
}

}  // namespace

bool read_heightfield(const std::string& json_path, Heightfield& out, u64& source_hash,
                      std::string& error) {
  HeightfieldHeader header;
  u64 header_hash = 0;
  if (!read_heightfield_header(json_path, header, header_hash, error)) return false;
  out = Heightfield{};
  out.width = header.width;
  out.height = header.height;
  out.spacing_mm = header.spacing_mm;
  out.origin_x_mm = header.origin_mm[0];
  out.origin_z_mm = header.origin_mm[1];
  out.vertical_mm_per_unit = header.vertical_mm_per_unit;
  if (header.data.empty()) {
    error = "'" + json_path + "' names no data file";
    return false;
  }
  const std::string dir(io::parent_path(json_path));
  const std::string data_path = io::is_absolute_path(header.data) || dir.empty()
                                    ? header.data
                                    : io::join_path(dir, header.data);
  // **The header's size checked before the grid is read or held** (T194, fuzzing-design.md's
  // fourth list): `width * height` was a `u32` product, so a 65,536-point square (both sides at the
  // cap) wrapped to 0 points and the 16 GiB grid was copied into an empty vector; and the whole
  // file was read before its size was compared. The points must fit a `Vector`'s `u32` length, and
  // the file is measured first.
  const u64 points = u64{header.width} * header.height;
  const u64 want = points * sizeof(f32);
  if (header.width > k_max_heightfield_side || header.height > k_max_heightfield_side ||
      points > 0xFFFF'FFFFull) {
    error = "'" + json_path + "': its grid of " + std::to_string(header.width) + " x " +
            std::to_string(header.height) + " points is more than a heightfield holds (" +
            std::to_string(k_max_heightfield_side) + " a side, 2^32 - 1 points)";
    return false;
  }
  io::FileInfo info;
  if (io::stat_file(data_path, info) == io::Status::Ok && !info.is_directory && info.size != want) {
    error = "'" + json_path + "': its grid is " + std::to_string(info.size) + " bytes, not " +
            std::to_string(want) + " (width times height float32)";
    return false;
  }
  std::string grid;
  if (io::read_file(data_path, grid) != io::Status::Ok) {
    error = "'" + json_path + "': its grid '" + data_path + "' could not be read";
    return false;
  }
  if (grid.size() != want) {
    error = "'" + json_path + "': its grid is " + std::to_string(grid.size()) + " bytes, not " +
            std::to_string(want) + " (width times height float32)";
    return false;
  }
  u64 recorded = 0;
  if (!parse_hex16(header.data_hash, recorded) ||
      recorded != hash_bytes(grid.data(), grid.size())) {
    error =
        "'" + json_path + "': its grid's bytes do not hash to data_hash '" + header.data_hash + "'";
    return false;
  }
  out.data.resize(static_cast<u32>(points));
  std::memcpy(out.data.data(), grid.data(), grid.size());
  if (!check_field(out, error)) {
    error = "'" + json_path + "': " + error;
    return false;
  }
  source_hash = header_hash;
  return true;
}

bool parse_synth_kind(std::string_view name, SynthKind& out) noexcept {
  if (name == "ridge") {
    out = SynthKind::ridge;
  } else if (name == "basin") {
    out = SynthKind::basin;
  } else if (name == "steps") {
    out = SynthKind::steps;
  } else if (name == "flat") {
    out = SynthKind::flat;
  } else if (name == "mountain") {
    out = SynthKind::mountain;
  } else if (name == "torrent") {
    out = SynthKind::torrent;
  } else {
    return false;
  }
  return true;
}

namespace {
// **A steep valley with steps and pools** (`SynthKind::torrent`; W130), in metres from the grid's
// centre, x down the valley: a floor falling 42 % along a thalweg that swings 10 m either way every
// 120 m, walls rising 30 % from it, and in a band 8 m either side of the thalweg a step every 15 m
// whose drops cycle through eight heights from 0.3 to 3.5 m (1.35 m on the mean, so the treads
// between fall 33 %), with a scour pit 3 m across at the foot of five of every eight, 0.4 to 1.5 m
// deep (closed hollows of up to 1 m on the tread's fall). Polynomials and floors only.
f64 torrent_height(u32 i, u32 j, f64 half, i64 spacing_mm) {
  const f64 s = static_cast<f64>(spacing_mm) / 1000.0;
  const f64 x = (static_cast<f64>(i) - half) * s;
  const f64 z = (static_cast<f64>(j) - half) * s;
  constexpr f64 k_step_m = 15.0;
  constexpr f64 drops[8] = {0.4, 1.2, 0.3, 2.5, 0.8, 1.6, 0.5, 3.5};  // sum 10.8
  constexpr f64 pits[8] = {0.4, 1.2, 0.0, 0.8, 0.0, 1.5, 0.3, 0.0};
  const f64 w = 2.0 * (x / 120.0 - std::floor(x / 120.0)) - 1.0;
  const f64 c = 26.0 * w * (1.0 - w * w);
  const f64 g = std::fabs(z - c);
  // The step at x_k = 15 k drops `drops[k mod 8]`; the cumulative drop over x_k < x.
  const f64 kf = std::floor(x / k_step_m);
  const i64 k = static_cast<i64>(kf);
  const i64 cycles = k >= 0 ? k / 8 : -((-k + 7) / 8);
  const i64 r = k - 8 * cycles;
  f64 below = static_cast<f64>(cycles) * 10.8;
  for (i64 q = 0; q <= r; ++q)
    below += drops[q];
  const f64 smooth = -0.42 * x;
  const f64 stepped = -0.33 * x - below;
  const f64 band = g < 8.0 ? 1.0 - (g / 8.0) * (g / 8.0) : 0.0;
  f64 h = smooth + band * band * (stepped - smooth + (1.35 * 0.5)) + 0.30 * g;
  // The pit at the foot of step k, 2.5 m below it on the thalweg.
  const f64 px = kf * k_step_m + 2.5;
  const f64 pz = c;
  const f64 q = ((x - px) * (x - px) + (z - pz) * (z - pz)) / (1.5 * 1.5);
  if (q < 1.0) h -= pits[r] * (1.0 - q) * (1.0 - q);
  return h;
}
}  // namespace

Heightfield synth_heightfield(SynthKind kind, u32 size, i64 spacing_mm, u64 seed, i64 origin_x_mm,
                              i64 origin_z_mm) {
  Heightfield f;
  f.width = size;
  f.height = size;
  f.spacing_mm = spacing_mm;
  f.origin_x_mm = origin_x_mm;
  f.origin_z_mm = origin_z_mm;
  f.vertical_mm_per_unit = 1000.0;
  f.data.resize(size * size);
  const f64 half = size > 1 ? static_cast<f64>(size - 1) * 0.5 : 1.0;
  for (u32 j = 0; j < size; ++j) {
    for (u32 i = 0; i < size; ++i) {
      // (u, v) in [-1, 1] over the grid.
      const f64 u = (static_cast<f64>(i) - half) / half;
      const f64 v = (static_cast<f64>(j) - half) / half;
      f64 h = 0.0;
      switch (kind) {
        case SynthKind::ridge: {
          // A ridge 40 m high along a diagonal, falling to nothing 0.4 of the half-side from its
          // line with a smooth polynomial shoulder, on ground that rises 6 m across the grid.
          const f64 d = std::fabs(u + 0.25 * v) / 0.4;
          const f64 t = d < 1.0 ? (1.0 - d * d) : 0.0;
          h = 40.0 * t * t + 3.0 * (v + 1.0);
          break;
        }
        case SynthKind::basin: {
          // A bowl 20 m deep inside a rim at the grid's inscribed circle, 5 m above zero outside.
          const f64 r2 = u * u + v * v;
          const f64 t = r2 < 1.0 ? (1.0 - r2) : 0.0;
          h = 5.0 - 20.0 * t * t;
          break;
        }
        case SynthKind::steps: {
          // Eight terraces 2 m apart across x: cliffs a spacing wide, what a box filter smears.
          h = 2.0 * std::floor((u + 1.0) * 4.0);
          break;
        }
        case SynthKind::flat: h = 0.0; break;
        case SynthKind::mountain: {
          // A mountain 180 m high centred at (0.35, -0.35), its foot 0.55 of the half-side out,
          // with the profile (1 - d^2)^3, whose slope rises from the summit to about 48 degrees
          // two-fifths of the way down on a 1 km grid — soil, scree and bedrock bands — on a plain
          // rising 8 m across the grid, with two pond bowls 2.5 m deep, 0.06 of the half-side
          // across, on it at nearly one height (ground-by-place, content/test-scenes).
          const f64 mu = u - 0.35, mv = v + 0.35;
          const f64 d2 = (mu * mu + mv * mv) / (0.55 * 0.55);
          const f64 m = d2 < 1.0 ? (1.0 - d2) * (1.0 - d2) * (1.0 - d2) : 0.0;
          h = 180.0 * m + 4.0 * (1.0 - v);
          const f64 ponds[2][2] = {{-0.5, 0.45}, {0.1, 0.6}};
          for (const auto& p : ponds) {
            const f64 pu = u - p[0], pv = v - p[1];
            const f64 q = (pu * pu + pv * pv) / (0.06 * 0.06);
            if (q < 1.0) h -= 2.5 * (1.0 - q) * (1.0 - q);
          }
          break;
        }
        case SynthKind::torrent: h = torrent_height(i, j, half, spacing_mm); break;
      }
      if (seed != 0) {
        const u64 r = mix64(hash_combine(seed, (u64{j} << 32) | i));
        h += (static_cast<f64>(r >> 40) / 16777216.0 - 0.5) * 0.25;
      }
      f.data[j * size + i] = static_cast<f32>(h);
    }
  }
  return f;
}

// ---- the build ----------------------------------------------------------------------------------

bool chain_spacings(const BuildOptions& o, Vector<i64>& out, std::string* error) {
  out.clear();
  // Bounded above as well (T198): the chain is `ring_spacing_mm * far_ratio * 2^k`, and a scene's
  // ring spacing and ratio were held only from below, so the product wrapped `i64`. A ring at most
  // a heightfield's own largest spacing (1 km) and a ratio at most 128 (the renderer's own cap on
  // a request's) keep the 16th level under 2^42 mm.
  if (o.ring_spacing_mm < 1 || o.ring_spacing_mm > k_max_spacing_mm || o.far_ratio < 1 ||
      o.far_ratio > 128 || o.far_levels > 16) {
    if (error != nullptr)
      *error =
          "the far levels' parameters are a ring spacing of 1 mm to 1 km, a ratio of 1 to 128 "
          "and at most 16 levels";
    return false;
  }
  i64 s = o.ring_spacing_mm * static_cast<i64>(o.far_ratio);
  for (u32 k = 0; k < o.far_levels; ++k) {
    out.push_back(s);
    s *= 2;
  }
  return true;
}

u64 tileset_key(u64 source_hash, const BuildOptions& o) noexcept {
  u64 key = hash_combine(source_hash, 0x74696c6573657431ull);  // "tileset1"
  key = hash_combine(key, k_tileset_version);
  key = hash_combine(key, o.cells);
  key = hash_combine(key, static_cast<u64>(o.ring_spacing_mm));
  key = hash_combine(key, o.far_ratio);
  key = hash_combine(key, o.far_levels);
  key = hash_combine(key, f64_bits(o.vertical_scale));
  key = hash_combine(key, static_cast<u64>(o.offset_x_mm));
  key = hash_combine(key, static_cast<u64>(o.offset_y_mm));
  key = hash_combine(key, static_cast<u64>(o.offset_z_mm));
  // The edits (W89, W98): only a set with some, so every other keeps its key and its cache entry.
  if (!o.edits.empty()) key = hash_combine(hash_combine(key, 0x4544495453ull), o.edits.hash());
  return key;
}

std::string tileset_cache_dir(std::string_view ddc, u64 key) {
  return io::join_path(io::join_path(ddc, "tilesets"), hex16(key));
}

bool quantize_heights(const Heightfield& field, const BuildOptions& o, Vector<i32>& out,
                      std::string& error) {
  if (!check_field(field, error)) return false;
  if (!(o.vertical_scale > 0.0) || !(o.vertical_scale <= 1000.0)) {
    error = "a vertical scale is in (0, 1000]";
    return false;
  }
  out.resize(field.data.size());
  const f64 per_unit = field.vertical_mm_per_unit * o.vertical_scale;
  const f64 offset = static_cast<f64>(o.offset_y_mm);
  for (u32 p = 0; p < field.data.size(); ++p) {
    const f64 mm = std::floor(static_cast<f64>(field.data[p]) * per_unit + offset + 0.5);
    if (!std::isfinite(mm) || mm < -2147483647.0 || mm > 2147483647.0) {
      error = "the heightfield's point (" + std::to_string(p % field.width) + ", " +
              std::to_string(p / field.width) +
              ") is not a finite height within 2,147 km once scaled";
      return false;
    }
    out[p] = static_cast<i32>(mm);
  }
  return true;
}

namespace {

// One level of the set as the build sees it: the lattice it is on and how a point's millimetres
// are made from the finest's.
struct BuildLevel {
  i64 spacing = 0;
  i64 filter = 0;
  i64 ratio = 0;  // spacing over the finest's: 1 for the finest, an even number for a far level
  i64 imin = 0, imax = 0, jmin = 0, jmax = 0;
};

// The finest heights, clamped (the edge held past them).
struct Finest {
  const Vector<i32>* mm = nullptr;
  i64 w = 0, h = 0;
  i64 ox = 0, oz = 0;  // the first point's world lattice index
  i64 s = 0;
  i32 at(i64 fi, i64 fj) const noexcept {
    return (*mm)[static_cast<u32>(clamp_i64(fj, 0, h - 1) * w + clamp_i64(fi, 0, w - 1))];
  }
};

// The level's millimetres over its whole stored window, rows of x in order of z.
void fill_level(const Finest& f, const BuildLevel& L, Vector<i32>& out) {
  const i64 nx = L.imax - L.imin + 1;
  const i64 nz = L.jmax - L.jmin + 1;
  out.resize(static_cast<u32>(nx * nz));
  if (L.ratio == 1) {
    for (i64 j = 0; j < nz; ++j)
      for (i64 i = 0; i < nx; ++i)
        out[static_cast<u32>(j * nx + i)] = f.at(L.imin + i - f.ox, L.jmin + j - f.oz);
    return;
  }
  // **The box filter over each point's own cell**: the mean of the finest's bilinear surface over
  // the square one level spacing wide round the point, which on the finest's points is the
  // trapezoid rule — weights 1, 2, ..., 2, 1 over the r + 1 points a side the square spans —
  // summed exactly in i64, separably (rows, then the rows' sums), and rounded once, half up.
  const i64 r = L.ratio;
  const i64 half = r / 2;
  Vector<i64> rows(static_cast<u32>(nx * f.h));  // a level column's x-sum on every finest row
  for (i64 fj = 0; fj < f.h; ++fj) {
    for (i64 i = 0; i < nx; ++i) {
      const i64 c = (L.imin + i) * r - f.ox;
      i64 sum = 0;
      for (i64 k = -half; k <= half; ++k)
        sum += (k == -half || k == half ? 1 : 2) * static_cast<i64>(f.at(c + k, fj));
      rows[static_cast<u32>(fj * nx + i)] = sum;
    }
  }
  const i64 den = 4 * r * r;
  for (i64 j = 0; j < nz; ++j) {
    const i64 c = (L.jmin + j) * r - f.oz;
    for (i64 i = 0; i < nx; ++i) {
      i64 sum = 0;
      for (i64 k = -half; k <= half; ++k) {
        const i64 fj = clamp_i64(c + k, 0, f.h - 1);
        sum += (k == -half || k == half ? 1 : 2) * rows[static_cast<u32>(fj * nx + i)];
      }
      out[static_cast<u32>(j * nx + i)] = static_cast<i32>(floor_div(2 * sum + den, 2 * den));
    }
  }
}

bool make_levels(const Finest& f, const BuildOptions& o, Vector<BuildLevel>& out,
                 std::string& error) {
  Vector<i64> chain;
  if (!chain_spacings(o, chain, &error)) return false;
  out.clear();
  BuildLevel finest;
  finest.spacing = f.s;
  finest.filter = 0;
  finest.ratio = 1;
  finest.imin = f.ox;
  finest.imax = f.ox + f.w - 1;
  finest.jmin = f.oz;
  finest.jmax = f.oz + f.h - 1;
  out.push_back(finest);
  const i64 x0 = f.ox * f.s;
  const i64 x1 = (f.ox + f.w - 1) * f.s;
  const i64 z0 = f.oz * f.s;
  const i64 z1 = (f.oz + f.h - 1) * f.s;
  for (const i64 spacing : chain) {
    // **No far level at or below the finest's spacing** (T105; tileset.md, "The far mip chain and
    // its filter"): it would carry nothing the finest does not — its points are the finest's
    // bilinear surface — so the reader answers a filter there from the finest itself, and a coarse
    // ground (a landform's 8 or 16 m) builds its chain from the first spacing above its own.
    if (spacing <= f.s) continue;
    BuildLevel L;
    L.spacing = spacing;
    L.filter = spacing;
    if (spacing % (2 * f.s) == 0) {
      L.ratio = spacing / f.s;
    } else {
      error = "the far level of " + std::to_string(spacing) +
              " mm is not a whole number of twice the heightfield's spacing (" +
              std::to_string(f.s) +
              " mm), so its cell's box filter does not land on the heightfield's points; choose "
              "a ring spacing or ratio whose far levels are";
      return false;
    }
    // Every point whose cell touches the data, and one more a side whose cell is wholly past it:
    // past that a point is that one's, which is what the edge held makes every point there.
    L.imin = floor_div(x0, spacing) - 1;
    L.imax = ceil_div(x1, spacing) + 1;
    L.jmin = floor_div(z0, spacing) - 1;
    L.jmax = ceil_div(z1, spacing) + 1;
    out.push_back(L);
  }
  return true;
}

}  // namespace

bool build_tileset(const Heightfield& field, u64 source_hash, std::string_view source_name,
                   const BuildOptions& options, const std::string& dir, BuildResult& out,
                   std::string& error) {
  out = BuildResult{};
  if (options.cells < 1 || options.cells > 4096) {
    error = "a tile is 1 to 4096 cells a side";
    return false;
  }
  // The field first, so its spacing is not 0 under the `%` below, and the offset within 10^9 m as
  // its origin is (T198), so the origin moved stays an `i64` with room for the grid's extent.
  if (!check_field(field, error)) return false;
  if (options.offset_x_mm < -k_max_origin_mm || options.offset_x_mm > k_max_origin_mm ||
      options.offset_z_mm < -k_max_origin_mm || options.offset_z_mm > k_max_origin_mm) {
    error = "the origin a heightfield is moved by is within 10^9 m of the world's";
    return false;
  }
  if (options.offset_x_mm % field.spacing_mm != 0 || options.offset_z_mm % field.spacing_mm != 0) {
    error = "the origin a heightfield is moved by is a whole number of its spacings (" +
            std::to_string(field.spacing_mm) + " mm), so its points stay the world's lattice";
    return false;
  }
  Vector<i32> mm;
  if (!quantize_heights(field, options, mm, error)) return false;
  Finest f;
  f.mm = &mm;
  f.w = field.width;
  f.h = field.height;
  f.s = field.spacing_mm;
  f.ox = (field.origin_x_mm + options.offset_x_mm) / field.spacing_mm;
  f.oz = (field.origin_z_mm + options.offset_z_mm) / field.spacing_mm;
  Vector<BuildLevel> levels;
  if (!make_levels(f, options, levels, error)) return false;

  TileSetManifest manifest;
  manifest.format = std::string(k_tileset_format);
  manifest.version = k_tileset_version;
  out.key = tileset_key(source_hash, options);
  manifest.key = hex16(out.key);
  manifest.source_hash = hex16(source_hash);
  manifest.source = std::string(source_name);
  manifest.cells = options.cells;
  manifest.spacing_mm = f.s;
  manifest.origin_mm = {f.ox * f.s, f.oz * f.s};
  manifest.width = field.width;
  manifest.height = field.height;
  manifest.vertical_scale = options.vertical_scale;
  manifest.offset_y_mm = options.offset_y_mm;
  manifest.ring_spacing_mm = options.ring_spacing_mm;
  manifest.far_ratio = options.far_ratio;
  manifest.far_levels = options.far_levels;
  for (u32 l = 1; l < levels.size(); ++l)
    manifest.chain.push_back(levels[l].spacing);

  const i64 c = options.cells;
  const i64 a = c + 3;
  Vector<i32> values;
  std::string bytes;
  u64 set_hash = hash_combine(k_hash_seed, out.key);
  if (io::make_directories(dir) != io::Status::Ok && !io::exists(dir)) {
    error = "'" + dir + "' could not be made";
    return false;
  }
  for (const BuildLevel& L : levels) {
    fill_level(f, L, values);
    const i64 nx = L.imax - L.imin + 1;
    // **The edits** (cuts.h, W89, W98): after the level's own heights, so a chain level is the box
    // filter of the ground as it was and only a level finer than an edit holds it. A tile no edit
    // changed is the bytes it was without them.
    if (!options.edits.empty())
      out.edited_points += options.edits.apply(L.spacing, L.imin, L.jmin, nx, L.jmax - L.jmin + 1,
                                               std::span<i32>(values.data(), values.size()));
    archive::Writer writer("ETIL", L.spacing, static_cast<u32>(tile_bytes(options.cells)));
    TileSetLevel record;
    record.spacing_mm = L.spacing;
    record.filter_mm = L.filter;
    record.index_min = {L.imin, L.jmin};
    record.index_max = {L.imax, L.jmax};
    const i32 tx0 = static_cast<i32>(floor_div(L.imin, c));
    const i32 tx1 = static_cast<i32>(floor_div(L.imax, c));
    const i32 tz0 = static_cast<i32>(floor_div(L.jmin, c));
    const i32 tz1 = static_cast<i32>(floor_div(L.jmax, c));
    record.tile_min = {tx0, tz0};
    record.tile_max = {tx1, tz1};
    u64 level_hash = hash_combine(k_hash_seed, static_cast<u64>(L.spacing));
    for (i32 tz = tz0; tz <= tz1; ++tz) {
      for (i32 tx = tx0; tx <= tx1; ++tx) {
        TileHeader header;
        header.cells = options.cells;
        header.spacing_mm = L.spacing;
        header.tx = tx;
        header.tz = tz;
        bytes.assign(tile_bytes(options.cells), '\0');
        std::memcpy(bytes.data(), &header, sizeof(header));
        i32* grid = reinterpret_cast<i32*>(bytes.data() + sizeof(header));
        for (i64 lj = 0; lj < a; ++lj) {
          const i64 j = clamp_i64(i64{tz} * c - 1 + lj, L.jmin, L.jmax) - L.jmin;
          for (i64 li = 0; li < a; ++li) {
            const i64 i = clamp_i64(i64{tx} * c - 1 + li, L.imin, L.imax) - L.imin;
            const i32 v = values[static_cast<u32>(j * nx + i)];
            std::memcpy(grid + lj * a + li, &v, sizeof(v));
          }
        }
        if (!writer.add(tx, tz, bytes)) {
          error = "the tile (" + std::to_string(tx) + ", " + std::to_string(tz) +
                  ") is out of the archive's order";
          return false;
        }
        level_hash = hash_combine(level_hash, hash_bytes(bytes.data(), bytes.size()));
        ++record.tiles;
      }
    }
    // The level as one file: its records in the order written, and the table that finds them. Named
    // by what the level is, not by its spacing alone (tileset.md, "Two levels at one spacing"),
    // though since T105 no far level is built at the finest's spacing.
    record.archive = level_archive(L.spacing, L.filter);
    if (!writer.write(io::join_path(dir, record.archive), record.archive_bytes, error))
      return false;
    out.bytes += record.archive_bytes;
    record.hash = hex16(level_hash);
    set_hash = hash_combine(set_hash, level_hash);
    out.tiles += record.tiles;
    manifest.levels.push_back(std::move(record));
  }
  manifest.hash = hex16(set_hash);
  out.hash = set_hash;
  out.levels = manifest.levels.size();
  // The manifest last: a set whose manifest is there is whole.
  std::string text = write_json(schema::to_json(manifest));
  text += "\n";
  out.manifest = io::join_path(dir, k_manifest_name);
  if (io::write_file_atomic(out.manifest, text) != io::Status::Ok) {
    error = "'" + out.manifest + "' could not be written";
    return false;
  }
  return true;
}

bool ensure_tileset(const std::string& heightfield_json, const BuildOptions& options,
                    const std::string& dir, const std::string& ddc, bool force, BuildResult& out,
                    std::string& error) {
  // **A hit reads the header alone** (T126; tileset.md, "The archive"): the key is the
  // header's bytes and the options, and the header carries its grid's hash, so the grid — the
  // forest's 5.29 GB, read, hashed and copied every time a sampler was made — is read only by a
  // build, which checks it against that hash before it writes a tile.
  HeightfieldHeader header;
  u64 source_hash = 0;
  if (!read_heightfield_header(heightfield_json, header, source_hash, error)) return false;
  const u64 key = tileset_key(source_hash, options);
  std::string target = dir;
  if (target.empty()) {
    if (ddc.empty()) {
      error = "no derived-data root to build '" + heightfield_json +
              "' into: name one, or an output directory";
      return false;
    }
    target = tileset_cache_dir(ddc, key);
  }
  const std::string manifest_path = io::join_path(target, k_manifest_name);
  if (!force && io::exists(manifest_path)) {
    // A hit is a manifest recording this build's key; the tiles beside it were written before it.
    std::string bytes;
    JsonValue json;
    std::string why;
    TileSetManifest manifest;
    schema::ReadContext ctx;
    ctx.options.ignore_unknown_fields = true;
    if (read_json_file(manifest_path, bytes, json, why) && schema::from_json(manifest, json, ctx) &&
        ctx.ok() && manifest.format == k_tileset_format && manifest.version == k_tileset_version &&
        manifest.key == hex16(key)) {
      // **A hit still checks its grid's size** (T128): a stat, not a read, so a grid truncated,
      // grown or gone behind an intact header is refused rather than served from the cache. Its
      // bytes are not hashed here (that is the build's, T126); a grid of the right size whose
      // bytes changed under the same header is still served from the cache.
      const std::string grid_dir(io::parent_path(heightfield_json));
      const std::string grid = io::is_absolute_path(header.data) || grid_dir.empty()
                                   ? header.data
                                   : io::join_path(grid_dir, header.data);
      const u64 want = u64{header.width} * header.height * sizeof(f32);
      io::FileInfo info;
      const bool found =
          !header.data.empty() && io::stat_file(grid, info) == io::Status::Ok && !info.is_directory;
      if (!found || info.size != want) {
        error = "'" + heightfield_json + "': its grid '" + grid + "' is " +
                (found ? std::to_string(info.size) + " bytes" : std::string("missing")) + ", not " +
                std::to_string(want) +
                " (width times height float32), so its tile set is not served from the cache";
        return false;
      }
      out = BuildResult{};
      out.manifest = manifest_path;
      out.key = key;
      out.hit = true;
      out.levels = manifest.levels.size();
      for (const TileSetLevel& level : manifest.levels) {
        out.tiles += level.tiles;
        out.bytes += level.archive_bytes;
      }
      (void)parse_hex16(manifest.hash, out.hash);
      return true;
    }
  }
  Heightfield field;
  u64 read_hash = 0;
  if (!read_heightfield(heightfield_json, field, read_hash, error)) return false;
  // The header changed between the two reads: the key above is not this source's.
  if (read_hash != source_hash) {
    error = "'" + heightfield_json + "' changed while it was read";
    return false;
  }
  return build_tileset(field, source_hash, heightfield_json, options, target, out, error);
}

// ---- the reader ---------------------------------------------------------------------------------

struct TileSet::Level {
  // The level's place in the manifest: what the cache keys its tiles by, since two levels can
  // share a spacing (the finest and a far level at it; tileset.md, "Two levels at one spacing").
  i64 index = 0;
  i64 spacing = 0;
  i64 filter = 0;
  i64 imin = 0, imax = 0, jmin = 0, jmax = 0;
  i32 tx0 = 0, tz0 = 0;
  u32 ntx = 0, ntz = 0;
  // The level's file, opened once at `open` with its table read: every miss after is a read at an
  // offset of it (tileset.md, "The archive").
  archive::Reader archive;
};

namespace {

// A record's words before its payload: the 32-byte header.
constexpr u32 k_record_words = sizeof(TileHeader) / sizeof(i32);

archive::FetchOptions fetch_options(const TileSet::ReadOptions& read) noexcept {
  archive::FetchOptions o;
  o.depth = read.depth;
  o.run_bytes = read.run_bytes;
  return o;
}

}  // namespace

// **The cache: an index under a short lock, payloads read outside it** (tileset.md, "The reader's
// lock"). A bounded FIFO shared by every level. A request **pins** the tiles it reads (`Pins`),
// under the lock and only for the lookup, and then reads their heights with no lock at all; an
// entry is evicted only when no request pins it, so a pinned payload cannot move or go. A tile not
// resident is claimed under the lock (an entry marked `loading`, pinned by its claimant), read from
// disk with the lock released, and published under it again: a second caller asking for the same
// tile waits for that read alone (`ready`), never for the lock across someone else's IO, and never
// reads it twice. Neither the index nor the payloads are sized by the source extent.
//
// **A resident tile is found and pinned with no lock** (T128; tileset.md, "The reader's lock"): a
// small table of hints, hashed by the tile's tag, points at the entry that last held the tile; a
// reader raises that entry's pin count, then checks that the entry's tag names this tile and says
// it is ready, and lets the pin go and takes the lock when it does not. An entry is reclaimed only
// by a compare-and-swap of its pin count from zero to `k_busy`, so a reader that pinned first stops
// the reclaim, and one that pins after sees `k_busy` and lets go before it reads anything. A hint
// is only a shortcut: one that names the wrong entry, or none, costs the locked lookup it always
// was.
struct TileSet::Cache {
  struct Key {
    i64 level;  // the level's index, not its spacing: two levels can share one
    i32 x, z;
    bool operator==(const Key&) const = default;
  };
  struct KeyHash {
    u64 operator()(const Key& key) const noexcept { return hash_bytes(&key, sizeof(key)); }
  };
  // Set in an entry's pin count while it is reclaimed for another tile.
  static constexpr u32 k_busy = 0x8000'0000u;
  // Set in a tag whose entry's payload is published. A tag is (level + 1) << 32 | the tile's place
  // in its level, row-major (under 2^26 by `open`'s check), so no two tiles of a set share one.
  static constexpr u64 k_ready = u64{1} << 63;
  struct Entry {
    // **Read with no lock** by the fast path: the pins, the tag and the payload.
    std::atomic<u32> pins{0};
    std::atomic<u64> tag{0};  // `k_ready` | the tile's tag once published; 0 otherwise
    std::atomic<const i32*> grid{nullptr};
    // **Under the lock**, as before.
    Key key{};
    // The tile's record as the archive holds it, read straight into place: its header, then the
    // payload `grid` points at.
    std::unique_ptr<i32[]> record;
    bool loading = false;  // claimed: its read is in flight, outside the lock
    bool live = false;     // in the index
  };
  HashMap<Key, u32, KeyHash> index;
  // An allocation an entry, never freed until the set is opened again or destroyed, so a hint
  // always points at an entry, whatever that entry holds by then.
  Vector<std::unique_ptr<Entry>> entries;
  // The hints: two a bucket, written under the lock, read with none.
  std::unique_ptr<std::atomic<Entry*>[]> hints;
  u32 hint_mask = 0;  // buckets less one
  u32 capacity = 0;
  u32 next = 0;
  u64 payload_bytes = 0;
  std::condition_variable ready;  // a claimed tile was published or failed
  u32 bucket(u64 tag) const noexcept {
    return static_cast<u32>((tag * 0x9E37'79B9'7F4A'7C15ull) >> 32) & hint_mask;
  }
  // Under the lock, once `entry` holds the tile `tag` ready: the bucket's first hint names it, and
  // the one it displaces moves to the second, unless the second already names this entry.
  void hint(u64 tag, Entry* entry) noexcept {
    std::atomic<Entry*>* way = &hints[2 * static_cast<usize>(bucket(tag))];
    Entry* first = way[0].load(std::memory_order_relaxed);
    if (first == entry) return;
    way[1].store(first, std::memory_order_release);
    way[0].store(entry, std::memory_order_release);
  }
  // Under the lock: `entry` holds the tile `tag` (with `k_ready`) at `grid`, readable with no lock
  // from here on. The payload and the pointer are written before the tag, which a reader checks
  // with an acquire, so a reader that sees the tag sees them.
  void publish(Entry& entry, u64 tag, const i32* grid) noexcept {
    entry.grid.store(grid, std::memory_order_relaxed);
    entry.tag.store(tag, std::memory_order_release);
    hint(tag, &entry);
  }
};

namespace {
// A tile's tag (`Cache::k_ready` aside): its level and its place in the level, row-major.
u64 tile_tag(const TileSet::Level& level, i64 kx, i64 kz) noexcept {
  return (static_cast<u64>(level.index + 1) << 32) | static_cast<u64>(kz * level.ntx + kx);
}
}  // namespace

// A request's pinned tiles: looked up here first, without the lock (the last one asked before the
// rest, as the hint was), and unpinned together when the request ends.
struct TileSet::Pins {
  static constexpr u32 k_max = 8;
  struct Pin {
    Cache::Key key;
    Cache::Entry* entry;
    const i32* grid;
  };
  explicit Pins(const TileSet& set) noexcept : set_(set) {}
  ~Pins() { set_.unpin(*this); }
  Pins(const Pins&) = delete;
  Pins& operator=(const Pins&) = delete;
  const TileSet& set_;
  Pin pins[k_max];
  u32 count = 0;
  u32 last = 0;
};

// The reader's counters (`ReaderStats`) and the cache's own (`CacheStats`): relaxed atomics, the
// most of each raised by a compare and swap, so reading them takes no lock. Nothing a request
// answers reads them. **The hits are counted in shards** (T128): a hit is the reader's commonest
// event, and one counter every thread raised was a cache line they all fought over, so each thread
// raises its own shard's (a line of its own, `t_shard`) and `reader_stats` adds them up.
struct TileSet::Counters {
  static constexpr u32 k_shards = 64;
  struct alignas(64) Shard {
    std::atomic<u64> hits{0};
  };
  std::atomic<u64> locks{0};
  std::atomic<u64> lock_wait_ns{0};
  std::atomic<u64> max_lock_wait_ns{0};
  std::atomic<u64> lock_hold_ns{0};
  std::atomic<u64> max_lock_hold_ns{0};
  Shard hits[k_shards];
  std::atomic<u64> misses{0};
  std::atomic<u64> io_bytes{0};
  std::atomic<u64> io_ns{0};
  std::atomic<u64> load_waits{0};
  std::atomic<u64> load_wait_ns{0};
  std::atomic<u64> batches{0};
  std::atomic<u64> batch_tiles{0};
  std::atomic<u64> runs{0};
  std::atomic<u64> most_in_flight{0};
  std::atomic<u64> unread{0};
  std::atomic<u64> waited_hits{0};
  std::atomic<u64> asked[scene_gen::k_ground_asks] = {};  // `none`'s never raised: see `count_read`
  std::atomic<u64> far_misses{0};
  std::atomic<u32> resident{0};
  std::atomic<u32> evictions{0};
};

namespace {

// The calling thread's share, over every set (`TileSet::thread_reader_stats`).
thread_local TileSet::ReaderStats t_reader;
// The calling thread's `TileSet::ResidentOnly` scopes: above zero, a tile not resident is refused
// rather than read or waited for (W235).
thread_local u32 t_resident_only = 0;

// The calling thread's shard of every set's hit count: threads are dealt shards in the order they
// first hit, round the table.
std::atomic<u32> g_next_shard{0};
u32 thread_shard() noexcept {
  thread_local const u32 shard =
      g_next_shard.fetch_add(1, std::memory_order_relaxed) % TileSet::Counters::k_shards;
  return shard;
}
void count_hit(TileSet::Counters& counters) noexcept {
  counters.hits[thread_shard()].hits.fetch_add(1, std::memory_order_relaxed);
  ++t_reader.hits;
}

// **Whose read** (W235; tileset.md, "Whose reads are on the frame's thread"): `n` tiles of level
// `level_index` read by the calling thread, under its `scene_gen::GroundAsk` tag. The set's count
// by tag is raised for a tagged thread only, so a worker's reads (untagged) cost no atomic here.
void count_read(TileSet::Counters& counters, i64 level_index, u64 n) noexcept {
  const u32 ask = static_cast<u32>(scene_gen::ground_ask());
  t_reader.asked[ask] += n;
  if (ask != 0) counters.asked[ask].fetch_add(n, std::memory_order_relaxed);
  if (level_index != 0) {
    t_reader.far_misses += n;
    counters.far_misses.fetch_add(n, std::memory_order_relaxed);
  }
}

void raise(std::atomic<u64>& most, u64 value) noexcept {
  u64 seen = most.load(std::memory_order_relaxed);
  while (value > seen && !most.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
  }
}

u64 elapsed_ns(i64 from, i64 to) noexcept { return to > from ? static_cast<u64>(to - from) : 0; }

// The reader's lock, timed: the wait to take it and the time it was held, into the set's counters
// and the calling thread's. A wait on `ready` inside it is a wait for another caller's read, and
// counts as that (`load_wait_ns`), not as a hold.
class TimedLock {
 public:
  TimedLock(std::mutex& mutex, TileSet::Counters& counters) noexcept
      : lock_(mutex, std::defer_lock), counters_(counters) {
    const i64 asked = time::monotonic_ns();
    lock_.lock();
    taken_ = time::monotonic_ns();
    const u64 wait = elapsed_ns(asked, taken_);
    counters_.locks.fetch_add(1, std::memory_order_relaxed);
    counters_.lock_wait_ns.fetch_add(wait, std::memory_order_relaxed);
    raise(counters_.max_lock_wait_ns, wait);
    ++t_reader.locks;
    t_reader.lock_wait_ns += wait;
    t_reader.max_lock_wait_ns = std::max(t_reader.max_lock_wait_ns, wait);
  }
  ~TimedLock() {
    const u64 hold = elapsed_ns(taken_, time::monotonic_ns()) - waited_;
    lock_.unlock();
    counters_.lock_hold_ns.fetch_add(hold, std::memory_order_relaxed);
    raise(counters_.max_lock_hold_ns, hold);
    t_reader.lock_hold_ns += hold;
    t_reader.max_lock_hold_ns = std::max(t_reader.max_lock_hold_ns, hold);
  }
  TimedLock(const TimedLock&) = delete;
  TimedLock& operator=(const TimedLock&) = delete;

  // Waits on `ready` for another caller's read of a tile, the lock released meanwhile.
  void wait(std::condition_variable& ready) {
    const i64 from = time::monotonic_ns();
    ready.wait(lock_);
    const u64 waited = elapsed_ns(from, time::monotonic_ns());
    waited_ += waited;
    counters_.load_waits.fetch_add(1, std::memory_order_relaxed);
    counters_.load_wait_ns.fetch_add(waited, std::memory_order_relaxed);
    ++t_reader.load_waits;
    t_reader.load_wait_ns += waited;
  }

 private:
  std::unique_lock<std::mutex> lock_;
  TileSet::Counters& counters_;
  i64 taken_ = 0;
  u64 waited_ = 0;
};

}  // namespace

// **The read-ahead thread** (W235; tileset.md, "Reading ahead of a walker"): the regions posted by
// `hold`, a generation each post, and what the thread pins for them. The posted half is under its
// own mutex, never the cache's; the held half is the thread's alone while it runs.
struct TileSet::Ahead {
  struct Region {
    bool on = false;
    i32 tx0 = 0, tz0 = 0, tx1 = -1, tz1 = -1;
    i32 cx = 0, cz = 0;  // the centre's tile: the region is read nearest it first
    bool operator==(const Region&) const = default;
  };
  std::mutex mutex;
  std::condition_variable wake;
  std::condition_variable done;
  Region slots[k_hold_slots];
  u64 posted = 0;
  u64 served = 0;
  bool stop = false;
  // `pause_ahead`, both under `mutex`: the thread takes no post while `paused`, and is `busy` from
  // taking one to having served it.
  bool paused = false;
  bool busy = false;
  std::thread thread;
  // The thread's own.
  Vector<u64> want;
  Vector<u64> missing;
  Vector<u64> held_keys;  // ascending, beside `held`
  Vector<Cache::Entry*> held;
  Vector<u64> next_keys;
  Vector<Cache::Entry*> next;
  Vector<Cache::Entry*> standin;
  bool standin_tried = false;
  // Set by the first `point_mm_seen`: the stand-in is pinned only for a set that is asked for it.
  std::atomic<bool> standin_wanted{false};
  // Read by anyone.
  std::atomic<const Level*> standin_level{nullptr};  // published once its tiles are all pinned
  std::atomic<u32> tiles{0};
  std::atomic<u64> reads{0};
  std::atomic<u32> standin_tiles{0};
  std::atomic<i64> standin_spacing{0};
  // **A game's asked tiles** (`hold_asked`): the keys posted, ascending, under `mutex`, and the
  // poster's scratch (under it too), reserved at the first post; the thread's copy of the keys.
  struct Asked {
    u32 ring = 0;  // tiles from the nearest point's tile, the larger axis
    u64 key = 0;
  };
  Vector<u64> asked;
  Vector<u64> asked_next;
  Vector<Asked> asked_order;
  Vector<u64> asked_want;
  std::atomic<u32> asked_tiles{0};
  ~Ahead() {
    {
      const std::lock_guard<std::mutex> lock(mutex);
      stop = true;
    }
    wake.notify_all();
    if (thread.joinable()) thread.join();
  }
};

TileSet::TileSet(u64 cache_bytes) : TileSet(cache_bytes, ReadOptions{}) {}

TileSet::TileSet(u64 cache_bytes, ReadOptions read)
    : cache_(std::make_unique<Cache>()),
      cache_bytes_(cache_bytes),
      read_(read),
      counters_(std::make_unique<Counters>()),
      ahead_(std::make_unique<Ahead>()) {}
TileSet::~TileSet() = default;

TileSet::ResidentOnly::ResidentOnly() noexcept { ++t_resident_only; }
TileSet::ResidentOnly::~ResidentOnly() { --t_resident_only; }

TileSet::ReaderStats TileSet::reader_stats() const noexcept {
  const Counters& c = *counters_;
  ReaderStats out;
  out.locks = c.locks.load(std::memory_order_relaxed);
  out.lock_wait_ns = c.lock_wait_ns.load(std::memory_order_relaxed);
  out.max_lock_wait_ns = c.max_lock_wait_ns.load(std::memory_order_relaxed);
  out.lock_hold_ns = c.lock_hold_ns.load(std::memory_order_relaxed);
  out.max_lock_hold_ns = c.max_lock_hold_ns.load(std::memory_order_relaxed);
  for (const Counters::Shard& shard : c.hits)
    out.hits += shard.hits.load(std::memory_order_relaxed);
  out.misses = c.misses.load(std::memory_order_relaxed);
  out.io_bytes = c.io_bytes.load(std::memory_order_relaxed);
  out.io_ns = c.io_ns.load(std::memory_order_relaxed);
  out.load_waits = c.load_waits.load(std::memory_order_relaxed);
  out.load_wait_ns = c.load_wait_ns.load(std::memory_order_relaxed);
  out.batches = c.batches.load(std::memory_order_relaxed);
  out.batch_tiles = c.batch_tiles.load(std::memory_order_relaxed);
  out.runs = c.runs.load(std::memory_order_relaxed);
  out.most_in_flight = c.most_in_flight.load(std::memory_order_relaxed);
  out.unread = c.unread.load(std::memory_order_relaxed);
  out.waited_hits = c.waited_hits.load(std::memory_order_relaxed);
  for (u32 k = 0; k < scene_gen::k_ground_asks; ++k)
    out.asked[k] = c.asked[k].load(std::memory_order_relaxed);
  out.far_misses = c.far_misses.load(std::memory_order_relaxed);
  return out;
}

u64 TileSet::asked_misses() const noexcept {
  u64 out = 0;
  for (u32 k = 1; k < scene_gen::k_ground_asks; ++k)
    out += counters_->asked[k].load(std::memory_order_relaxed);
  return out;
}

TileSet::ReaderStats TileSet::thread_reader_stats(bool take_max) noexcept {
  const ReaderStats out = t_reader;
  if (take_max) {
    t_reader.max_lock_wait_ns = 0;
    t_reader.max_lock_hold_ns = 0;
  }
  return out;
}

bool TileSet::open(const std::string& manifest_path, std::string& error) {
  ENGINE_STARTUP_STAGE_DETAIL("tileset open", manifest_path);
  stop_ahead();  // its pins name entries cleared here
  levels_.clear();
  cache_->hints.reset();  // before the entries they point at
  cache_->hint_mask = 0;
  cache_->index.clear();
  cache_->entries.clear();
  cache_->capacity = 0;
  cache_->next = 0;
  cache_->payload_bytes = 0;
  counters_->resident.store(0, std::memory_order_relaxed);
  counters_->evictions.store(0, std::memory_order_relaxed);
  reads_.store(0, std::memory_order_relaxed);
  failures_.store(0, std::memory_order_relaxed);
  std::string bytes;
  JsonValue json;
  if (!read_json_file(manifest_path, bytes, json, error)) return false;
  schema::ReadContext ctx;
  manifest_ = TileSetManifest{};
  if (!schema::from_json(manifest_, json, ctx) || !ctx.ok()) {
    error = "'" + manifest_path + "' is not a tile set's manifest: " + diagnostics(ctx);
    return false;
  }
  if (manifest_.format != k_tileset_format || manifest_.version != k_tileset_version) {
    error = "'" + manifest_path + "' is format '" + manifest_.format + "' version " +
            std::to_string(manifest_.version) + "; this build reads " +
            std::string(k_tileset_format) + " version " + std::to_string(k_tileset_version);
    return false;
  }
  if (manifest_.levels.empty() || manifest_.levels[0].filter_mm != 0 || manifest_.cells < 1 ||
      manifest_.cells > 4096 || manifest_.spacing_mm < 1 ||
      manifest_.levels[0].spacing_mm != manifest_.spacing_mm) {
    error = "'" + manifest_path + "' has no finest level at its spacing";
    return false;
  }
  dir_ = std::string(io::parent_path(manifest_path));
  const u64 payload = (u64{manifest_.cells} + 3) * (manifest_.cells + 3) * sizeof(i32);
  if (cache_bytes_ < payload) {
    error = "the tile cache budget cannot hold one tile (" + std::to_string(payload) + " bytes)";
    return false;
  }
  cache_->payload_bytes = payload;
  cache_->capacity = static_cast<u32>(std::min<u64>(cache_bytes_ / payload, (u64{1} << 26)));
  // Grown as tiles come in rather than reserved whole: a budget of small tiles is millions of
  // entries, and their metadata would outweigh the payload budget it is meant to bound.
  const u32 reserve = std::min<u32>(cache_->capacity, 1024u);
  cache_->entries.reserve(reserve);
  cache_->index.reserve(reserve);
  // The hints (T128): two a bucket, a bucket for every tile the budget holds, 32 to 2^21 buckets —
  // 512 bytes to 32 MiB of pointers, under a 20th of a percent of the payload at 64 cells a tile.
  // A budget past 2^21 tiles shares buckets, which costs a tile the locked lookup now and then,
  // never an answer.
  u32 buckets = 32;
  while (buckets < (1u << 21) && buckets < cache_->capacity)
    buckets *= 2;
  cache_->hints = std::make_unique<std::atomic<Cache::Entry*>[]>(2 * static_cast<usize>(buckets));
  for (usize k = 0; k < 2 * static_cast<usize>(buckets); ++k)
    cache_->hints[k].store(nullptr, std::memory_order_relaxed);
  cache_->hint_mask = buckets - 1;
  for (const TileSetLevel& record : manifest_.levels) {
    auto level = std::make_unique<Level>();
    level->index = levels_.size();
    level->spacing = record.spacing_mm;
    level->filter = record.filter_mm;
    level->imin = record.index_min[0];
    level->jmin = record.index_min[1];
    level->imax = record.index_max[0];
    level->jmax = record.index_max[1];
    level->tx0 = record.tile_min[0];
    level->tz0 = record.tile_min[1];
    const i64 ntx = i64{record.tile_max[0]} - record.tile_min[0] + 1;
    const i64 ntz = i64{record.tile_max[1]} - record.tile_min[1] + 1;
    if (level->spacing < 1 || level->imax < level->imin || level->jmax < level->jmin || ntx < 1 ||
        ntz < 1 || ntx * ntz > (i64{1} << 26) ||
        (record.filter_mm != 0 && record.filter_mm != record.spacing_mm)) {
      error = "'" + manifest_path + "': its level of " + std::to_string(record.spacing_mm) +
              " mm is not one a build writes";
      levels_.clear();
      return false;
    }
    // **The index window is its tiles'** (T198): a build writes `tile_min` and `tile_max` as the
    // tiles of `index_min` and `index_max`, and a read finds a point's tile by casting its index
    // over the cells to `i32`. An index past its tiles cast to a tile the archive holds and read
    // that tile's grid at the index's distance from it: `index_max` 2^40 on 16-cell tiles cast
    // to tile 0 and read 2^40 values past its start. So each bound is its tile's, the spacing is at
    // most 2^42 mm (past the longest chain a build makes), and every index times the spacing is a
    // millimetre `i64` holds with room for a sum.
    const i64 c = manifest_.cells;
    const auto index_fits = [&](i64 index) {
      return index >= -(i64{1} << 61) / level->spacing && index <= (i64{1} << 61) / level->spacing;
    };
    if (level->spacing > (i64{1} << 42) || floor_div(level->imin, c) != record.tile_min[0] ||
        floor_div(level->imax, c) != record.tile_max[0] ||
        floor_div(level->jmin, c) != record.tile_min[1] ||
        floor_div(level->jmax, c) != record.tile_max[1] || !index_fits(level->imin) ||
        !index_fits(level->imax) || !index_fits(level->jmin) || !index_fits(level->jmax)) {
      error = "'" + manifest_path + "': its level of " + std::to_string(record.spacing_mm) +
              " mm has an index window that is not its tiles'";
      levels_.clear();
      return false;
    }
    level->ntx = static_cast<u32>(ntx);
    level->ntz = static_cast<u32>(ntz);
    // The level's archive, opened once: its header and table read and checked here, every tile
    // after a read at an offset. A table listing more tiles than the manifest is not this set's.
    // The archive is a file beside the manifest, named by one component (`archive::plain_name`,
    // T194): a name holding a separator or `..` read a file anywhere.
    if (!record.archive.empty() && !archive::plain_name(record.archive)) {
      error = "'" + manifest_path + "': its level of " + std::to_string(record.spacing_mm) +
              " mm names an archive that is not a file beside it: '" + record.archive + "'";
      levels_.clear();
      return false;
    }
    std::string why;
    const std::string path = io::join_path(dir_, record.archive);
    if (record.archive.empty() ||
        !level->archive.open(path, "ETIL", record.spacing_mm,
                             static_cast<u32>(tile_bytes(manifest_.cells)), record.tiles,
                             read_.unbuffered ? io::ReadMode::unbuffered : io::ReadMode::buffered,
                             why)) {
      error = "'" + manifest_path + "': its level of " + std::to_string(record.spacing_mm) +
              " mm has no archive it can read" + (why.empty() ? std::string() : ": " + why);
      levels_.clear();
      return false;
    }
    levels_.push_back(std::move(level));
  }
  return true;
}

bool TileSet::hinted(const Level& level, i32 tx, i32 tz) const noexcept {
  const i64 kx = i64{tx} - level.tx0;
  const i64 kz = i64{tz} - level.tz0;
  if (kx < 0 || kz < 0 || kx >= level.ntx || kz >= level.ntz) return true;  // nothing to read
  const Cache& cache = *cache_;
  const u64 want = tile_tag(level, kx, kz) | Cache::k_ready;
  const std::atomic<Cache::Entry*>* way = &cache.hints[2 * static_cast<usize>(cache.bucket(want))];
  for (u32 w = 0; w < 2; ++w) {
    const Cache::Entry* entry = way[w].load(std::memory_order_acquire);
    if (entry != nullptr && entry->tag.load(std::memory_order_relaxed) == want) return true;
  }
  return false;
}

// **Letting pins go takes no lock** (T128): a pin is one count on its entry, and the reclaim's
// compare-and-swap is what reads it, so the release order makes every height read through the pin
// happen before the entry can be given another tile.
void TileSet::unpin(Pins& pins) const noexcept {
  for (u32 k = 0; k < pins.count; ++k)
    pins.pins[k].entry->pins.fetch_sub(1, std::memory_order_release);
  pins.count = 0;
  pins.last = 0;
}

// The tile's payload, pinned for the rest of the request; null for a tile the set does not hold or
// a read that failed. **A resident tile takes no lock** (T128; "The reader's lock"): the hint
// first; the lock only for a hint that misses, the claim and the publication.
const i32* TileSet::tile(const Level& level, i32 tx, i32 tz, Pins& pins) const noexcept {
  const i64 kx = i64{tx} - level.tx0;
  const i64 kz = i64{tz} - level.tz0;
  if (kx < 0 || kz < 0 || kx >= level.ntx || kz >= level.ntz) return nullptr;
  const Cache::Key key{level.index, tx, tz};
  // The request's own pins first, with no lock: a row of points reads one tile many times.
  if (pins.count > 0 && pins.pins[pins.last].key == key) return pins.pins[pins.last].grid;
  for (u32 k = 0; k < pins.count; ++k) {
    if (pins.pins[k].key == key) {
      pins.last = k;
      return pins.pins[k].grid;
    }
  }
  if (pins.count == Pins::k_max) unpin(pins);
  Cache& cache = *cache_;
  const u64 want = tile_tag(level, kx, kz) | Cache::k_ready;
  // **The hints, with no lock**: pin the entry a hint names, then check it holds this tile, ready;
  // a pin raised on a reclaim in progress (`k_busy`) or on another tile is let go unread.
  {
    const std::atomic<Cache::Entry*>* way =
        &cache.hints[2 * static_cast<usize>(cache.bucket(want))];
    for (u32 w = 0; w < 2; ++w) {
      Cache::Entry* entry = way[w].load(std::memory_order_acquire);
      if (entry == nullptr) continue;
      const u32 before = entry->pins.fetch_add(1, std::memory_order_acquire);
      if ((before & Cache::k_busy) == 0 && entry->tag.load(std::memory_order_acquire) == want) {
        const i32* grid = entry->grid.load(std::memory_order_relaxed);
        count_hit(*counters_);
        pins.pins[pins.count] = Pins::Pin{key, entry, grid};
        pins.last = pins.count++;
        return grid;
      }
      entry->pins.fetch_sub(1, std::memory_order_release);
    }
  }
  u32 slot = 0;
  // Where the tile is in the level's archive: a binary search of the table, no lock (the table is
  // read at open and never changes).
  const u32 entry_at = level.archive.find(tx, tz);
  {
    TimedLock lock(mutex_, *counters_);
    bool waited = false;  // for another caller's read of this tile (W235: counted apart)
    for (;;) {
      const u32* found = cache.index.find_value(key);
      if (found == nullptr) break;
      Cache::Entry& entry = *cache.entries[*found];
      if (!entry.loading) {
        // In the index and not loading is published, and never `k_busy` (a reclaim takes an entry
        // out of the index under this lock before it lets go of it).
        entry.pins.fetch_add(1, std::memory_order_relaxed);
        cache.hint(want, &entry);
        count_hit(*counters_);
        if (waited) {
          counters_->waited_hits.fetch_add(1, std::memory_order_relaxed);
          ++t_reader.waited_hits;
        }
        const i32* grid = entry.grid.load(std::memory_order_relaxed);
        pins.pins[pins.count] = Pins::Pin{key, &entry, grid};
        pins.last = pins.count++;
        return grid;
      }
      // Another caller is reading it: wait for that read, then look again (it may have failed);
      // under `ResidentOnly`, refused instead (W235).
      if (t_resident_only > 0) break;
      lock.wait(cache.ready);
      waited = true;
    }
    // **Resident answers only** (W235): no read, no claim, no wait.
    if (t_resident_only > 0) {
      counters_->unread.fetch_add(1, std::memory_order_relaxed);
      ++t_reader.unread;
      return nullptr;
    }
    // A tile the archive's table lacks is refused as a missing tile file was: no read, no slot.
    if (entry_at == archive::Reader::k_absent) {
      failures_.fetch_add(1, std::memory_order_relaxed);
      return nullptr;
    }
    slot = claim_locked(level, tx, tz, &pins);
  }

  // The read, with no lock held: another caller's lookups, hits and other tiles' reads go on. One
  // record at its offset in the level's archive, straight into the entry's storage.
  std::unique_ptr<i32[]> record = std::make_unique<i32[]>(record_words());
  archive::Fetch one{entry_at, record.get(), false};
  const i64 read_start = time::monotonic_ns();
  archive::FetchStats fetched;
  level.archive.fetch(std::span<archive::Fetch>(&one, 1), fetch_options(read_), nullptr, nullptr,
                      &fetched);
  const u64 read_ns = elapsed_ns(read_start, time::monotonic_ns());
  counters_->misses.fetch_add(1, std::memory_order_relaxed);
  counters_->io_bytes.fetch_add(fetched.bytes, std::memory_order_relaxed);
  counters_->io_ns.fetch_add(read_ns, std::memory_order_relaxed);
  ++t_reader.misses;
  count_read(*counters_, level.index, 1);
  t_reader.io_bytes += fetched.bytes;
  t_reader.io_ns += read_ns;
  if (!one.ok || !valid_record(record.get(), level, tx, tz)) record.reset();

  const i32* held = record != nullptr ? record.get() + k_record_words : nullptr;
  {
    TimedLock lock(mutex_, *counters_);
    Cache::Entry& entry = *cache.entries[slot];
    entry.loading = false;
    if (held != nullptr) {
      entry.record = std::move(record);
      cache.publish(entry, want, held);
      counters_->resident.fetch_add(1, std::memory_order_relaxed);
      // The claimant's pin is the request's now.
      if (pins.count == Pins::k_max) unpin(pins);
      pins.pins[pins.count] = Pins::Pin{key, &entry, held};
      pins.last = pins.count++;
    } else {
      // Nothing to publish: the slot is free again and the key is asked afresh next time.
      cache.index.erase(key);
      entry.live = false;
      entry.record.reset();
      entry.pins.fetch_sub(1, std::memory_order_release);  // the claimant's
    }
  }
  cache.ready.notify_all();
  if (held == nullptr) {
    failures_.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }
  reads_.fetch_add(1, std::memory_order_relaxed);
  return held;
}

// Claims a slot for (tx, tz) under the lock: a free one while the cache has room, else the oldest
// no request pins — `pins`' own let go first if that is what it takes, since every height read
// through them is already read. With every entry pinned by others — more requests at once than the
// budget has tiles — a request's own tile (`pins` given) grows the cache past its budget by the
// pins, and the next evictions bring it back; a batch reading ahead (`pins` null) stops instead,
// `k_no_slot`. The slot is marked loading, in the index, and pinned once by its claimant.
//
// **A reclaim is a compare-and-swap** (T128): an entry no request pins is taken by setting its pin
// count from 0 to `k_busy`, which fails if a reader with no lock pinned it first; a reader that
// pins it after sees `k_busy` and lets go unread. Its tag is cleared and its payload freed before
// `k_busy` is let go, so nothing reads the old tile's heights from it again.
u32 TileSet::claim_locked(const Level& level, i32 tx, i32 tz, Pins* pins) const noexcept {
  Cache& cache = *cache_;
  const Cache::Key key{level.index, tx, tz};
  u32 slot = 0;
  bool reclaimed = false;
  const u32 size = cache.entries.size();
  if (size < cache.capacity) {
    slot = size;
    cache.entries.push_back(std::make_unique<Cache::Entry>());
  } else {
    auto oldest_free = [&] {
      for (u32 k = 0; k < size; ++k) {
        const u32 at = (cache.next + k) % size;
        Cache::Entry& entry = *cache.entries[at];
        if (entry.loading) continue;
        u32 idle = 0;
        if (entry.pins.compare_exchange_strong(idle, Cache::k_busy, std::memory_order_acquire,
                                               std::memory_order_relaxed))
          return at;
      }
      return size;
    };
    slot = oldest_free();
    if (slot == size && pins != nullptr && pins->count > 0) {
      unpin(*pins);
      slot = oldest_free();
    }
    if (slot == size) {
      if (pins == nullptr) return k_no_slot;
      cache.entries.push_back(std::make_unique<Cache::Entry>());
    } else {
      cache.next = (slot + 1) % size;
      reclaimed = true;
    }
  }
  Cache::Entry& entry = *cache.entries[slot];
  entry.tag.store(0, std::memory_order_relaxed);
  entry.grid.store(nullptr, std::memory_order_relaxed);
  if (entry.live) {
    cache.index.erase(entry.key);
    entry.live = false;
    if (entry.record != nullptr) {
      counters_->evictions.fetch_add(1, std::memory_order_relaxed);
      counters_->resident.fetch_sub(1, std::memory_order_relaxed);
    }
  }
  entry.record.reset();
  entry.key = key;
  entry.loading = true;
  entry.live = true;
  // The claimant's pin, and `k_busy` let go: a reader's pin raised meanwhile is still counted
  // until that reader lets it go, as it will on seeing no tag.
  if (reclaimed)
    entry.pins.fetch_sub(Cache::k_busy - 1u, std::memory_order_release);
  else
    entry.pins.store(1, std::memory_order_relaxed);  // new: no hint names it yet
  cache.index.insert_or_assign(key, slot);
  return slot;
}

u32 TileSet::record_words() const noexcept {
  return static_cast<u32>(tile_bytes(manifest_.cells) / sizeof(i32));
}

// A record is the tile it was asked for: its magic, its version, the set's cells, the level's
// spacing and its own coordinates.
bool TileSet::valid_record(const i32* record, const Level& level, i32 tx, i32 tz) const noexcept {
  TileHeader header;
  // Through void*: the header is trivially copyable, and GCC's -Wclass-memaccess would otherwise
  // object to filling a type with member initializers from an array of i32.
  std::memcpy(static_cast<void*>(&header), static_cast<const void*>(record), sizeof(header));
  return std::memcmp(header.magic, "ETIL", 4) == 0 && header.version == k_tile_record_version &&
         header.cells == manifest_.cells && header.spacing_mm == level.spacing && header.tx == tx &&
         header.tz == tz;
}

// ---- a batch of misses: one read, many tiles (tileset.md, "Reading a level")
// ----------------------

struct TileSet::Batch {
  const TileSet* set = nullptr;
  const Level* level = nullptr;
  Vector<archive::Fetch> fetches;
  Vector<u32> slots;
  Vector<std::unique_ptr<i32[]>> records;
  u32 published = 0;
};

// As each run lands: its tiles published under the lock, each checked, and anyone waiting for one
// of them woken. A tile that did not arrive whole frees its slot, and its next asker reads it alone
// (and counts the failure, as a point's read does).
void TileSet::landed(void* context, u32 first, u32 count) noexcept {
  Batch& b = *static_cast<Batch*>(context);
  const TileSet& set = *b.set;
  Cache& cache = *set.cache_;
  u32 published = 0;
  {
    TimedLock lock(set.mutex_, *set.counters_);
    for (u32 k = first; k < first + count; ++k) {
      Cache::Entry& entry = *cache.entries[b.slots[k]];
      const archive::Entry at = b.level->archive.entry(b.fetches[k].entry);
      entry.loading = false;
      if (b.fetches[k].ok && set.valid_record(b.records[k].get(), *b.level, at.tx, at.tz)) {
        entry.record = std::move(b.records[k]);
        const Level& l = *b.level;
        cache.publish(entry, tile_tag(l, i64{at.tx} - l.tx0, i64{at.tz} - l.tz0) | Cache::k_ready,
                      entry.record.get() + k_record_words);
        set.counters_->resident.fetch_add(1, std::memory_order_relaxed);
        ++published;
      } else {
        cache.index.erase(entry.key);
        entry.live = false;
        entry.record.reset();
      }
      // The batch's claim lets go: the tile waits for a reader to pin it.
      entry.pins.fetch_sub(1, std::memory_order_release);
    }
  }
  cache.ready.notify_all();
  b.published += published;
}

u32 TileSet::fetch(const Level& level, std::span<const u64> keys, u32 limit) const noexcept {
  if (keys.empty() || limit == 0) return 0;
  Batch batch;
  batch.set = this;
  batch.level = &level;
  {
    TimedLock lock(mutex_, *counters_);
    Cache& cache = *cache_;
    for (const u64 key : keys) {
      if (batch.slots.size() >= limit) break;
      const i32 tz = static_cast<i32>(static_cast<u32>(key >> 32) ^ 0x8000'0000u);
      const i32 tx = static_cast<i32>(static_cast<u32>(key) ^ 0x8000'0000u);
      if (cache.index.find_value(Cache::Key{level.index, tx, tz}) != nullptr) continue;
      const u32 entry = level.archive.find(tx, tz);
      if (entry == archive::Reader::k_absent) continue;  // its asker refuses it
      const u32 slot = claim_locked(level, tx, tz, nullptr);
      if (slot == k_no_slot) break;  // every entry pinned or being read: the rest read alone
      batch.slots.push_back(slot);
      batch.fetches.push_back(archive::Fetch{entry, nullptr, false});
    }
  }
  const u32 claimed = batch.slots.size();
  if (claimed == 0) return 0;
  batch.records.reserve(claimed);
  for (u32 k = 0; k < claimed; ++k) {
    batch.records.push_back(std::make_unique<i32[]>(record_words()));
    batch.fetches[k].dst = batch.records[k].get();
  }
  const i64 read_start = time::monotonic_ns();
  archive::FetchStats fetched;
  level.archive.fetch(std::span<archive::Fetch>(batch.fetches.data(), claimed),
                      fetch_options(read_), &TileSet::landed, &batch, &fetched);
  const u64 read_ns = elapsed_ns(read_start, time::monotonic_ns());
  counters_->misses.fetch_add(claimed, std::memory_order_relaxed);
  counters_->io_bytes.fetch_add(fetched.bytes, std::memory_order_relaxed);
  counters_->io_ns.fetch_add(read_ns, std::memory_order_relaxed);
  counters_->batches.fetch_add(1, std::memory_order_relaxed);
  counters_->batch_tiles.fetch_add(claimed, std::memory_order_relaxed);
  counters_->runs.fetch_add(fetched.runs, std::memory_order_relaxed);
  raise(counters_->most_in_flight, fetched.most_in_flight);
  t_reader.misses += claimed;
  count_read(*counters_, level.index, claimed);
  t_reader.io_bytes += fetched.bytes;
  t_reader.io_ns += read_ns;
  ++t_reader.batches;
  t_reader.batch_tiles += claimed;
  t_reader.runs += fetched.runs;
  t_reader.most_in_flight = std::max<u64>(t_reader.most_in_flight, fetched.most_in_flight);
  reads_.fetch_add(batch.published, std::memory_order_relaxed);
  return batch.published;
}

u32 TileSet::prefetch(u32 level, i32 tx0, i32 tz0, i32 tx1, i32 tz1) const noexcept {
  if (level >= levels_.size()) return 0;
  const Level& l = *levels_[level];
  Vector<u64> keys;
  for (i32 tz = std::max(tz0, l.tz0); tz <= std::min<i64>(tz1, l.tz0 + l.ntz - 1); ++tz)
    for (i32 tx = std::max(tx0, l.tx0); tx <= std::min<i64>(tx1, l.tx0 + l.ntx - 1); ++tx)
      keys.push_back(archive::tile_key(tx, tz));
  return fetch(l, std::span<const u64>(keys.data(), keys.size()), cache_->capacity);
}

u32 TileSet::prefetch_level(u32 level) const noexcept {
  if (level >= levels_.size()) return 0;
  const Level& l = *levels_[level];
  Vector<u64> keys;
  keys.reserve(l.archive.entries());
  for (u32 i = 0; i < l.archive.entries(); ++i) {
    const archive::Entry e = l.archive.entry(i);
    keys.push_back(archive::tile_key(e.tx, e.tz));
  }
  return fetch(l, std::span<const u64>(keys.data(), keys.size()), cache_->capacity);
}

f64 TileSet::value(const Level& level, i64 i, i64 j, Pins& pins) const noexcept {
  const i64 c = manifest_.cells;
  const i64 ci = clamp_i64(i, level.imin, level.imax);
  const i64 cj = clamp_i64(j, level.jmin, level.jmax);
  const i32 tx = static_cast<i32>(floor_div(ci, c));
  const i32 tz = static_cast<i32>(floor_div(cj, c));
  const i32* grid = tile(level, tx, tz, pins);
  if (grid == nullptr) return std::numeric_limits<f64>::quiet_NaN();
  const i64 li = ci - i64{tx} * c + 1;
  const i64 lj = cj - i64{tz} * c + 1;
  return grid[lj * (c + 3) + li];
}

f64 TileSet::point_mm(i64 x_mm, i64 z_mm) const noexcept {
  Pins pins(*this);
  return point_mm_pinned(x_mm, z_mm, pins);
}

f64 TileSet::point_mm_pinned(i64 x_mm, i64 z_mm, Pins& pins) const noexcept {
  if (!is_open()) return std::numeric_limits<f64>::quiet_NaN();
  // `bilinear` above, over the tiles: the same arithmetic, operation for operation, so a level a
  // build wrote from it and a point asked of the reader agree.
  const Level& f = *levels_[0];
  const i64 s = f.spacing;
  const i64 x0 = f.imin * s;
  const i64 z0 = f.jmin * s;
  const i64 fx = clamp_i64(x_mm - x0, 0, (f.imax - f.imin) * s);
  const i64 fz = clamp_i64(z_mm - z0, 0, (f.jmax - f.jmin) * s);
  const i64 ci = fx / s;
  const i64 cj = fz / s;
  const f64 u = static_cast<f64>(fx - ci * s) / static_cast<f64>(s);
  const f64 v = static_cast<f64>(fz - cj * s) / static_cast<f64>(s);
  const f64 h00 = value(f, f.imin + ci, f.jmin + cj, pins);
  const f64 h10 = value(f, f.imin + ci + 1, f.jmin + cj, pins);
  const f64 h01 = value(f, f.imin + ci, f.jmin + cj + 1, pins);
  const f64 h11 = value(f, f.imin + ci + 1, f.jmin + cj + 1, pins);
  const f64 top = h00 + u * (h10 - h00);
  const f64 bottom = h01 + u * (h11 - h01);
  return top + v * (bottom - top);
}

f32 TileSet::height_mm(i64 x_mm, i64 z_mm) const noexcept {
  return static_cast<f32>(point_mm(x_mm, z_mm) / 1000.0);
}

bool TileSet::has_filter(i64 spacing_mm) const noexcept {
  // At or below the finest's spacing a filter is the finest's surface (T105).
  if (!levels_.empty() && spacing_mm >= 1 && spacing_mm <= levels_[0]->spacing) return true;
  for (const auto& level : levels_)
    if (level->filter != 0 && level->spacing == spacing_mm) return true;
  return false;
}

namespace {

// The tiles one axis of a window reads, ascending: each point's lattice index clamped as
// `TileSet::value` clamps it — `ratio` times its own index on a level, and, for the bilinear
// surface between the finest's points (`ratio` 0), the two corners `point_mm_pinned` reads.
void window_axis_tiles(const TileSet::Level& level, i64 cells, i64 first, u32 count, i64 ratio,
                       i64 spacing_mm, bool z_axis, Vector<i32>& out) {
  out.clear();
  const i64 lo = z_axis ? level.jmin : level.imin;
  const i64 hi = z_axis ? level.jmax : level.imax;
  const auto add = [&](i64 index) {
    const i32 t = static_cast<i32>(floor_div(clamp_i64(index, lo, hi), cells));
    if (out.empty() || out.back() != t) out.push_back(t);
  };
  for (u32 k = 0; k < count; ++k) {
    const i64 i = first + k;
    if (ratio > 0) {
      add(i * ratio);
      continue;
    }
    const i64 s = level.spacing;
    const i64 f = clamp_i64(i * spacing_mm - lo * s, 0, (hi - lo) * s);
    add(lo + f / s);
    add(lo + f / s + 1);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
}

}  // namespace

// **A window evaluated from pinned tiles, never under the lock**: each point's tile is pinned on
// first use (the lock taken for the lookup alone), its heights read with no lock, and every pin let
// go when the request returns.
bool TileSet::heights(i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0, u32 nx, u32 nz,
                      u32 block_begin, u32 block_end, std::span<f32> out) const noexcept {
  if (!is_open() || spacing_mm < 1 || out.size() != static_cast<usize>(nx) * nz) return false;
  if (block_begin > block_end || block_end > scene_gen::window_blocks(nx, nz)) return false;
  const Level* level = nullptr;
  i64 ratio = 0;  // world lattice index to the level's: times this; 0, the bilinear surface
  if (filter_mm > 0) {
    // A lattice filtered to its spacing reads the chain level built at it, point for point; one at
    // or below the finest's spacing has no level of its own (T105) and is read from the finest,
    // as an unfiltered lattice is (below): what such a level held was the finest's surface.
    if (filter_mm != spacing_mm) return false;
    for (const auto& l : levels_)
      if (l->filter != 0 && l->spacing == spacing_mm) level = l.get();
    if (level != nullptr)
      ratio = 1;
    else if (spacing_mm > levels_[0]->spacing)
      return false;
  }
  if (level == nullptr && spacing_mm % levels_[0]->spacing == 0) {
    level = levels_[0].get();
    ratio = spacing_mm / levels_[0]->spacing;
  }
  const u32 per_side = (nx + scene_gen::k_height_block - 1) / scene_gen::k_height_block;
  // **The window's misses as one batch** (tileset.md, "Reading a level"): every tile its points
  // read, found per axis, claimed together and read with one queue of range reads before a point is
  // evaluated, so a cold window costs its deepest read rather than the sum of them. Anything not
  // read here (more than half the cache, or a read that failed) is read alone below, as before.
  if (block_begin < block_end && t_resident_only == 0) {
    const Level& read_level = level != nullptr ? *level : *levels_[0];
    Vector<i32> xs;
    Vector<i32> zs;
    Vector<u64> keys;
    const u32 row0 = block_begin / per_side;
    const u32 row1 = (block_end - 1) / per_side;
    for (u32 row = row0; row <= row1; ++row) {
      const u32 c0 = row == row0 ? block_begin % per_side : 0;
      const u32 c1 = row == row1 ? (block_end - 1) % per_side : per_side - 1;
      const u32 x0 = c0 * scene_gen::k_height_block;
      const u32 x1 = std::min(nx, (c1 + 1) * scene_gen::k_height_block);
      const u32 z0 = row * scene_gen::k_height_block;
      const u32 z1 = std::min(nz, z0 + scene_gen::k_height_block);
      window_axis_tiles(read_level, manifest_.cells, i64{i0} + x0, x1 - x0, ratio, spacing_mm,
                        false, xs);
      window_axis_tiles(read_level, manifest_.cells, i64{j0} + z0, z1 - z0, ratio, spacing_mm, true,
                        zs);
      for (const i32 tz : zs)
        for (const i32 tx : xs)
          if (!hinted(read_level, tx, tz)) keys.push_back(archive::tile_key(tx, tz));
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    // A window whose tiles the hints call resident takes no lock (T128).
    if (!keys.empty())
      (void)fetch(read_level, std::span<const u64>(keys.data(), keys.size()),
                  std::max<u32>(1, cache_->capacity / 2));
  }
  Pins pins(*this);
  for (u32 b = block_begin; b < block_end; ++b) {
    const u32 bx = (b % per_side) * scene_gen::k_height_block;
    const u32 bz = (b / per_side) * scene_gen::k_height_block;
    const u32 ex = std::min(nx, bx + scene_gen::k_height_block);
    const u32 ez = std::min(nz, bz + scene_gen::k_height_block);
    for (u32 z = bz; z < ez; ++z) {
      const i64 j = i64{j0} + z;
      for (u32 x = bx; x < ex; ++x) {
        const i64 i = i64{i0} + x;
        const f64 mm = level != nullptr ? value(*level, i * ratio, j * ratio, pins)
                                        : point_mm_pinned(i * spacing_mm, j * spacing_mm, pins);
        if (!std::isfinite(mm)) return false;
        out[static_cast<u32>(z) * nx + x] = static_cast<f32>(mm / 1000.0);
      }
    }
  }
  return true;
}

// **`point_mm` over a window** (T128): the finest's tiles the window's corners reach claimed and
// read as one batch, then every point by `point_mm_pinned` through one request's pins, so each
// value is the point's to the bit and a resident tile costs its pin once a window, not twice a
// height.
bool TileSet::surface_mm(i64 spacing_mm, i64 i0, i64 j0, u32 nx, u32 nz,
                         std::span<f64> out) const noexcept {
  if (!is_open() || spacing_mm < 1 || out.size() != static_cast<usize>(nx) * nz) return false;
  if (nx == 0 || nz == 0) return true;
  const Level& finest = *levels_[0];
  // The tiles the window's points read are a rectangle (each axis's points, and so their corners,
  // ascend): its first point's first corner to its last point's second, clamped as `value` clamps
  // (`window_axis_tiles` for one axis, with no list to allocate — a cook asks this once a mask
  // tile).
  const i64 c = manifest_.cells;
  const i64 s = finest.spacing;
  const auto tile_span = [&](i64 first, u32 count, i64 lo, i64 hi, i32& t0, i32& t1) {
    const auto corner = [&](i64 i, i64 step) {
      const i64 f = clamp_i64(i * spacing_mm - lo * s, 0, (hi - lo) * s);
      return static_cast<i32>(floor_div(clamp_i64(lo + f / s + step, lo, hi), c));
    };
    t0 = corner(first, 0);
    t1 = corner(first + count - 1, 1);
  };
  i32 tx0 = 0, tx1 = 0, tz0 = 0, tz1 = 0;
  tile_span(i0, nx, finest.imin, finest.imax, tx0, tx1);
  tile_span(j0, nz, finest.jmin, finest.jmax, tz0, tz1);
  Vector<u64> keys;  // allocated only when a tile is not resident
  for (i32 tz = tz0; tz <= tz1; ++tz)
    for (i32 tx = tx0; tx <= tx1; ++tx)
      if (!hinted(finest, tx, tz)) keys.push_back(archive::tile_key(tx, tz));
  // Only the misses' claim takes the lock: a window whose tiles are resident takes none.
  if (!keys.empty() && t_resident_only == 0)
    (void)fetch(finest, std::span<const u64>(keys.data(), keys.size()),
                std::max<u32>(1, cache_->capacity / 2));
  Pins pins(*this);
  for (u32 z = 0; z < nz; ++z)
    for (u32 x = 0; x < nx; ++x)
      out[static_cast<usize>(z) * nx + x] =
          point_mm_pinned((i0 + x) * spacing_mm, (j0 + z) * spacing_mm, pins);
  return true;
}

// ---- reading ahead off the asking thread (W235; tileset.md, "Reading ahead of a walker") -------

namespace {
// The stand-in level is pinned whole only when it is this small (and a quarter of the cache holds
// it): the forest's first far level is about 36 tiles, a few hundred kilobytes.
constexpr u64 k_standin_tiles = 64;
void key_tile(u64 key, i32& tx, i32& tz) noexcept {
  tz = static_cast<i32>(static_cast<u32>(key >> 32) ^ 0x8000'0000u);
  tx = static_cast<i32>(static_cast<u32>(key) ^ 0x8000'0000u);
}
}  // namespace

// The finest tiles the points within `radius_mm` of a point read, both corners of the bilinear
// surface included, clamped as `value` clamps (a point past the data reads its edge's tiles), and
// at most `k_hold_side` a side round the centre's tile: what `hold` keeps and `resident` asks of.
namespace {
struct HoldRegion {
  i32 tx0 = 0, tz0 = 0, tx1 = -1, tz1 = -1;
  i32 cx = 0, cz = 0;
};
HoldRegion hold_region(const TileSet::Level& f, i64 cells, i64 x_mm, i64 z_mm,
                       i64 radius_mm) noexcept {
  const i64 c = cells;
  const i64 s = f.spacing;
  const i64 reach = std::min<i64>(radius_mm, i64{1} << 40);
  const i64 x = clamp_i64(x_mm, -(i64{1} << 61), i64{1} << 61);
  const i64 z = clamp_i64(z_mm, -(i64{1} << 61), i64{1} << 61);
  const auto tile_of = [&](i64 mm, i64 lo, i64 hi) {
    return static_cast<i32>(floor_div(clamp_i64(floor_div(mm, s), lo, hi), c));
  };
  const i32 half = static_cast<i32>(TileSet::k_hold_side / 2);
  HoldRegion r;
  r.cx = tile_of(x, f.imin, f.imax);
  r.cz = tile_of(z, f.jmin, f.jmax);
  r.tx0 = std::max(tile_of(x - reach, f.imin, f.imax), r.cx - half);
  r.tx1 = std::min(tile_of(x + reach + s, f.imin, f.imax), r.cx + half);
  r.tz0 = std::max(tile_of(z - reach, f.jmin, f.jmax), r.cz - half);
  r.tz1 = std::min(tile_of(z + reach + s, f.jmin, f.jmax), r.cz + half);
  return r;
}
}  // namespace

void TileSet::hold(u32 slot, i64 x_mm, i64 z_mm, i64 radius_mm) const noexcept {
  if (slot >= k_hold_slots || !is_open()) return;
  Ahead::Region region;
  if (radius_mm >= 0) {
    const HoldRegion r = hold_region(*levels_[0], manifest_.cells, x_mm, z_mm, radius_mm);
    region.on = true;
    region.cx = r.cx;
    region.cz = r.cz;
    region.tx0 = r.tx0;
    region.tx1 = r.tx1;
    region.tz0 = r.tz0;
    region.tz1 = r.tz1;
  }
  Ahead& a = *ahead_;
  {
    const std::lock_guard<std::mutex> lock(a.mutex);
    if (a.slots[slot] == region) return;  // the same tiles: nothing to wake
    a.slots[slot] = region;
    ++a.posted;
    if (!a.thread.joinable()) a.thread = std::thread([this] { ahead_run(); });
  }
  a.wake.notify_one();
}

void TileSet::hold_asked(std::span<const Point> points, i64 near_x_mm, i64 near_z_mm,
                         u64 max_bytes) const noexcept {
  if (!is_open()) return;
  // The finest tiles each point's bilinear surface reads (its own and, at a tile's last point, the
  // next one's), clamped as `value` clamps, as `hold` finds them.
  const Level& f = *levels_[0];
  const i64 c = manifest_.cells;
  const i64 s = f.spacing;
  const auto tile_of = [&](i64 mm, i64 lo, i64 hi) {
    return static_cast<i32>(floor_div(clamp_i64(floor_div(mm, s), lo, hi), c));
  };
  const auto held_mm = [](i64 mm) { return clamp_i64(mm, -(i64{1} << 61), i64{1} << 61); };
  const u64 payload = std::max<u64>(1, cache_->payload_bytes);
  const u32 most = static_cast<u32>(
      std::min<u64>(std::min<u64>(k_hold_asked, max_bytes / payload), u64{cache_->capacity / 4}));
  const i32 nx = tile_of(held_mm(near_x_mm), f.imin, f.imax);
  const i32 nz = tile_of(held_mm(near_z_mm), f.jmin, f.jmax);
  Ahead& a = *ahead_;
  bool changed = false;
  {
    const std::lock_guard<std::mutex> lock(a.mutex);
    if (a.asked_order.capacity() == 0) {  // the first post: never again
      a.asked_order.reserve(4 * k_hold_asked);
      a.asked_next.reserve(k_hold_asked);
      a.asked.reserve(k_hold_asked);
    }
    a.asked_order.clear();
    const u64 count = std::min<u64>(points.size(), k_hold_asked);
    for (u64 k = 0; k < count; ++k) {
      const i64 x = held_mm(points[k].x_mm);
      const i64 z = held_mm(points[k].z_mm);
      const i32 tx[2] = {tile_of(x, f.imin, f.imax), tile_of(x + s, f.imin, f.imax)};
      const i32 tz[2] = {tile_of(z, f.jmin, f.jmax), tile_of(z + s, f.jmin, f.jmax)};
      for (u32 iz = 0; iz < (tz[1] != tz[0] ? 2u : 1u); ++iz) {
        for (u32 ix = 0; ix < (tx[1] != tx[0] ? 2u : 1u); ++ix) {
          const i64 dx = static_cast<i64>(tx[ix]) - nx;
          const i64 dz = static_cast<i64>(tz[iz]) - nz;
          const i64 ring = std::max(dx < 0 ? -dx : dx, dz < 0 ? -dz : dz);
          a.asked_order.push_back(Ahead::Asked{static_cast<u32>(std::min<i64>(ring, 0xFFFF'FFFF)),
                                               archive::tile_key(tx[ix], tz[iz])});
        }
      }
    }
    // Nearest first, so a bound that cuts keeps the tiles nearest the walker; duplicates adjacent.
    std::sort(a.asked_order.begin(), a.asked_order.end(),
              [](const Ahead::Asked& l, const Ahead::Asked& r) {
                return l.ring != r.ring ? l.ring < r.ring : l.key < r.key;
              });
    a.asked_next.clear();
    for (u32 k = 0; k < a.asked_order.size() && a.asked_next.size() < most; ++k)
      if (k == 0 || a.asked_order[k].key != a.asked_order[k - 1].key)
        a.asked_next.push_back(a.asked_order[k].key);
    std::sort(a.asked_next.begin(), a.asked_next.end());
    if (!std::equal(a.asked_next.begin(), a.asked_next.end(), a.asked.begin(), a.asked.end())) {
      std::swap(a.asked, a.asked_next);
      ++a.posted;
      changed = true;
      if (!a.thread.joinable()) a.thread = std::thread([this] { ahead_run(); });
    }
  }
  if (changed) a.wake.notify_one();
}

// **Whether a landing's ground is here** (W239; tileset.md, "A jump waits for its ground"): every
// tile `hold` would name for the region resident now, by the cache's hints alone — no lock, no
// read, no wait, nothing pinned. A hint can be stale either way, so this is a guess about timing
// and nothing an answer depends on: a tile it wrongly calls resident is read when it is asked.
bool TileSet::resident(i64 x_mm, i64 z_mm, i64 radius_mm) const noexcept {
  if (!is_open() || radius_mm < 0) return true;
  const Level& f = *levels_[0];
  const HoldRegion r = hold_region(f, manifest_.cells, x_mm, z_mm, radius_mm);
  for (i32 tz = r.tz0; tz <= r.tz1; ++tz)
    for (i32 tx = r.tx0; tx <= r.tx1; ++tx)
      if (f.archive.find(tx, tz) != archive::Reader::k_absent && !hinted(f, tx, tz)) return false;
  return true;
}

void TileSet::settle() const noexcept {
  Ahead& a = *ahead_;
  std::unique_lock<std::mutex> lock(a.mutex);
  a.done.wait(lock, [&] { return a.stop || a.paused || a.served == a.posted; });
}

void TileSet::pause_ahead(bool paused) const noexcept {
  Ahead& a = *ahead_;
  {
    std::unique_lock<std::mutex> lock(a.mutex);
    a.paused = paused;
    // Parked before this returns: a pass begun before the pause is let finish.
    if (paused) a.done.wait(lock, [&] { return a.stop || !a.busy; });
  }
  if (!paused) a.wake.notify_one();
}

TileSet::HoldStats TileSet::hold_stats() const noexcept {
  const Ahead& a = *ahead_;
  HoldStats out;
  out.tiles = a.tiles.load(std::memory_order_relaxed);
  out.standin_tiles = a.standin_tiles.load(std::memory_order_relaxed);
  out.standin_spacing_mm = a.standin_spacing.load(std::memory_order_relaxed);
  out.asked_tiles = a.asked_tiles.load(std::memory_order_relaxed);
  out.reads = a.reads.load(std::memory_order_relaxed);
  out.bytes = (u64{out.tiles} + out.standin_tiles) * cache_->payload_bytes;
  return out;
}

// A tile resident for the thread, pinned once more: found under the lock (a read in flight waited
// for: this is the reading thread), read as a batch of one first when it is not resident. Null for
// a tile the level lacks or a read that failed twice.
void* TileSet::pin_held(const Level& level, i32 tx, i32 tz) const noexcept {
  const Cache::Key key{level.index, tx, tz};
  Cache& cache = *cache_;
  for (u32 attempt = 0; attempt < 2; ++attempt) {
    {
      TimedLock lock(mutex_, *counters_);
      for (;;) {
        const u32* found = cache.index.find_value(key);
        if (found == nullptr) break;
        Cache::Entry& entry = *cache.entries[*found];
        if (!entry.loading) {
          entry.pins.fetch_add(1, std::memory_order_relaxed);
          return &entry;
        }
        lock.wait(cache.ready);
      }
    }
    if (level.archive.find(tx, tz) == archive::Reader::k_absent) return nullptr;
    const u64 one = archive::tile_key(tx, tz);
    ahead_->reads.fetch_add(fetch(level, std::span<const u64>(&one, 1), 1),
                            std::memory_order_relaxed);
  }
  return nullptr;
}

// **The stand-in** (tileset.md, "What may be answered approximately"): the first far level, pinned
// whole once, when it is small. Published only when every tile of it is pinned.
void TileSet::pin_standin() const noexcept {
  Ahead& a = *ahead_;
  a.standin_tried = true;
  if (levels_.size() < 2) return;
  const Level& l = *levels_[1];
  const u32 count = l.archive.entries();
  if (l.filter == 0 || count == 0 || count > k_standin_tiles || count > cache_->capacity / 4)
    return;
  Vector<u64> keys;
  keys.reserve(count);
  for (u32 i = 0; i < count; ++i) {
    const archive::Entry e = l.archive.entry(i);
    keys.push_back(archive::tile_key(e.tx, e.tz));
  }
  a.reads.fetch_add(fetch(l, std::span<const u64>(keys.data(), keys.size()), cache_->capacity),
                    std::memory_order_relaxed);
  a.standin.reserve(count);
  for (const u64 key : keys) {
    i32 tx = 0, tz = 0;
    key_tile(key, tx, tz);
    auto* entry = static_cast<Cache::Entry*>(pin_held(l, tx, tz));
    if (entry == nullptr) {
      for (Cache::Entry* e : a.standin)
        e->pins.fetch_sub(1, std::memory_order_release);
      a.standin.clear();
      return;
    }
    a.standin.push_back(entry);
  }
  a.standin_tiles.store(static_cast<u32>(a.standin.size()), std::memory_order_relaxed);
  a.standin_spacing.store(l.spacing, std::memory_order_relaxed);
  a.standin_level.store(&l, std::memory_order_release);
}

// The thread: each generation of posted regions read (what is not resident, as one batch) and
// pinned, the tiles no region names any more let go, then the generation marked served.
void TileSet::ahead_run() const noexcept {
  // A thread of its own rather than `core/jobs`: it blocks on disk for whole batches, which a
  // pinned compute pool must never do (tileset.md, "Reading ahead of a walker").
  (void)platform::set_current_thread_name("tileset read-ahead");
  Ahead& a = *ahead_;
  const Level& f = *levels_[0];
  const u32 cap = std::max<u32>(
      1, std::min<u32>(k_hold_slots * k_hold_side * k_hold_side, cache_->capacity / 4));
  // The slots' quarter of the cache and a game's asked tiles' (`hold_asked`) beside it.
  const u32 total = cap + std::min<u32>(k_hold_asked, cache_->capacity / 4);
  a.want.reserve(total);
  a.missing.reserve(total);
  a.next.reserve(total);
  a.next_keys.reserve(total);
  a.held.reserve(total);
  a.held_keys.reserve(total);
  a.asked_want.reserve(k_hold_asked);
  for (;;) {
    Ahead::Region regions[k_hold_slots];
    u64 generation = 0;
    {
      std::unique_lock<std::mutex> lock(a.mutex);
      a.wake.wait(lock, [&] { return a.stop || (!a.paused && a.posted != a.served); });
      if (a.stop) return;
      a.busy = true;
      for (u32 k = 0; k < k_hold_slots; ++k)
        regions[k] = a.slots[k];
      a.asked_want.clear();
      for (const u64 key : a.asked)
        a.asked_want.push_back(key);
      generation = a.posted;
    }
    if (!a.standin_tried && a.standin_wanted.load(std::memory_order_acquire)) pin_standin();
    // Nearest first, ring by ring round every slot's centre, so when the regions together pass the
    // cap it keeps the tiles nearest the feet and the lead, never one side of a region.
    a.want.clear();
    for (i32 ring = 0; ring < static_cast<i32>(k_hold_side); ++ring) {
      for (const Ahead::Region& r : regions) {
        if (!r.on) continue;
        for (i32 tz = std::max(r.tz0, r.cz - ring); tz <= std::min(r.tz1, r.cz + ring); ++tz) {
          for (i32 tx = std::max(r.tx0, r.cx - ring); tx <= std::min(r.tx1, r.cx + ring); ++tx) {
            const i32 dx = tx > r.cx ? tx - r.cx : r.cx - tx;
            const i32 dz = tz > r.cz ? tz - r.cz : r.cz - tz;
            if (std::max(dx, dz) == ring && a.want.size() < cap)
              a.want.push_back(archive::tile_key(tx, tz));
          }
        }
      }
    }
    // Then a game's asked tiles, nearest the walker first already and within their own bound.
    for (const u64 key : a.asked_want)
      a.want.push_back(key);
    std::sort(a.want.begin(), a.want.end());
    a.want.erase(std::unique(a.want.begin(), a.want.end()), a.want.end());
    a.missing.clear();
    for (const u64 key : a.want) {
      i32 tx = 0, tz = 0;
      key_tile(key, tx, tz);
      if (!hinted(f, tx, tz)) a.missing.push_back(key);
    }
    if (!a.missing.empty())
      a.reads.fetch_add(fetch(f, std::span<const u64>(a.missing.data(), a.missing.size()), total),
                        std::memory_order_relaxed);
    // Keep what is held and still wanted, pin what is new, let go of the rest.
    a.next.clear();
    a.next_keys.clear();
    for (const u64 key : a.want) {
      const auto at = std::lower_bound(a.held_keys.begin(), a.held_keys.end(), key);
      Cache::Entry* entry = nullptr;
      if (at != a.held_keys.end() && *at == key) {
        entry = a.held[static_cast<u32>(at - a.held_keys.begin())];
      } else {
        i32 tx = 0, tz = 0;
        key_tile(key, tx, tz);
        entry = static_cast<Cache::Entry*>(pin_held(f, tx, tz));
      }
      if (entry == nullptr) continue;
      a.next.push_back(entry);
      a.next_keys.push_back(key);
    }
    for (u32 k = 0; k < a.held_keys.size(); ++k)
      if (!std::binary_search(a.next_keys.begin(), a.next_keys.end(), a.held_keys[k]))
        a.held[k]->pins.fetch_sub(1, std::memory_order_release);
    std::swap(a.held, a.next);
    std::swap(a.held_keys, a.next_keys);
    a.tiles.store(static_cast<u32>(a.held.size()), std::memory_order_relaxed);
    u32 asked_held = 0;
    for (const u64 key : a.asked_want)
      asked_held += std::binary_search(a.held_keys.begin(), a.held_keys.end(), key) ? 1u : 0u;
    a.asked_tiles.store(asked_held, std::memory_order_relaxed);
    {
      const std::lock_guard<std::mutex> lock(a.mutex);
      a.served = generation;
      a.busy = false;
    }
    a.done.notify_all();
  }
}

// Joins the thread and lets go of every pin it held: before a reopen clears the entries.
void TileSet::stop_ahead() const noexcept {
  Ahead& a = *ahead_;
  {
    const std::lock_guard<std::mutex> lock(a.mutex);
    a.stop = true;
  }
  a.wake.notify_all();
  a.done.notify_all();
  if (a.thread.joinable()) a.thread.join();
  for (Cache::Entry* e : a.held)
    e->pins.fetch_sub(1, std::memory_order_release);
  for (Cache::Entry* e : a.standin)
    e->pins.fetch_sub(1, std::memory_order_release);
  a.held.clear();
  a.held_keys.clear();
  a.standin.clear();
  a.standin_tried = false;
  a.standin_wanted.store(false, std::memory_order_relaxed);
  a.standin_level.store(nullptr, std::memory_order_release);
  a.tiles.store(0, std::memory_order_relaxed);
  a.standin_tiles.store(0, std::memory_order_relaxed);
  a.standin_spacing.store(0, std::memory_order_relaxed);
  a.asked_tiles.store(0, std::memory_order_relaxed);
  a.asked_want.clear();
  const std::lock_guard<std::mutex> lock(a.mutex);
  a.stop = false;
  a.asked.clear();
  for (Ahead::Region& r : a.slots)
    r = Ahead::Region{};
  a.posted = 0;
  a.served = 0;
}

TileSet::Seen TileSet::point_mm_seen(i64 x_mm, i64 z_mm, f64& out) const noexcept {
  out = std::numeric_limits<f64>::quiet_NaN();
  if (!is_open()) return Seen::none;
  // **Pinned on first asking** (W235): a set nobody asks for a seen point pins no stand-in.
  Ahead& a = *ahead_;
  if (!a.standin_wanted.load(std::memory_order_acquire)) {
    {
      const std::lock_guard<std::mutex> lock(a.mutex);
      a.standin_wanted.store(true, std::memory_order_release);
      ++a.posted;
      if (!a.thread.joinable()) a.thread = std::thread([this] { ahead_run(); });
    }
    a.wake.notify_one();
  }
  const ResidentOnly only;
  Pins pins(*this);
  const f64 exact = point_mm_pinned(x_mm, z_mm, pins);
  if (std::isfinite(exact)) {
    out = exact;
    return Seen::exact;
  }
  const Level* l = ahead_->standin_level.load(std::memory_order_acquire);
  if (l == nullptr) return Seen::none;
  // The level's bilinear surface between its points (each one the box filter of the finest's over
  // its own cell), the edge held past its window as `value` holds it.
  const i64 s = l->spacing;
  const i64 x = clamp_i64(x_mm, -(i64{1} << 61), i64{1} << 61);
  const i64 z = clamp_i64(z_mm, -(i64{1} << 61), i64{1} << 61);
  const i64 i = floor_div(x, s);
  const i64 j = floor_div(z, s);
  const f64 u = static_cast<f64>(x - i * s) / static_cast<f64>(s);
  const f64 v = static_cast<f64>(z - j * s) / static_cast<f64>(s);
  const f64 h00 = value(*l, i, j, pins);
  const f64 h10 = value(*l, i + 1, j, pins);
  const f64 h01 = value(*l, i, j + 1, pins);
  const f64 h11 = value(*l, i + 1, j + 1, pins);
  const f64 top = h00 + u * (h10 - h00);
  const f64 bottom = h01 + u * (h11 - h01);
  out = top + v * (bottom - top);
  return std::isfinite(out) ? Seen::standin : Seen::none;
}

// Atomics only: a caller reading the cache's numbers waits for nobody.
TileSet::CacheStats TileSet::cache_stats() const noexcept {
  const u32 resident = counters_->resident.load(std::memory_order_relaxed);
  return CacheStats{cache_bytes_, cache_->payload_bytes * resident, resident,
                    counters_->evictions.load(std::memory_order_relaxed)};
}

namespace {

bool set_heights(const void* state, f64, i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0, u32 nx,
                 u32 nz, u32 block_begin, u32 block_end, std::span<f32> out) noexcept {
  return static_cast<const TileSet*>(state)->heights(spacing_mm, filter_mm, i0, j0, nx, nz,
                                                     block_begin, block_end, out);
}
constexpr scene_gen::TileSourceOps k_set_ops{.heights = &set_heights, .travel_m = nullptr};

}  // namespace

scene_gen::TileSource TileSet::source() const noexcept {
  return is_open() ? scene_gen::TileSource{&k_set_ops, this} : scene_gen::TileSource{};
}

const TileSet* tile_set_of(const scene_gen::TileSource& source) noexcept {
  if (source.ops() != &k_set_ops || source.state() == nullptr) return nullptr;
  return static_cast<const TileSet*>(source.state());
}

}  // namespace engine::tileset
