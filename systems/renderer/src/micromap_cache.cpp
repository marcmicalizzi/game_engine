#include "micromap_assembly.h"

#include <core/containers/hash_set.h>
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <core/platform/random.h>
#include <core/platform/thread.h>
#include <core/time/time.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/micromap_cache.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <renderer_log.h>
#include <system_error>

namespace engine::renderer {

namespace {

// A UTF-8 path as the standard library's, as foundation/io makes it.
std::filesystem::path path_of(std::string_view utf8) {
  return std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

constexpr u32 k_levels = gfx::k_micromap_max_level + 1;

u32 bits_of(f32 value) noexcept {
  u32 bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

void put_u32(std::string& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}
void put_u64(std::string& out, u64 v) {
  for (u32 i = 0; i < 8; ++i)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}
u32 get_u32(const u8* p) noexcept {
  return u32{p[0]} | (u32{p[1]} << 8) | (u32{p[2]} << 16) | (u32{p[3]} << 24);
}
u64 get_u64(const u8* p) noexcept { return u64{get_u32(p)} | (u64{get_u32(p + 4)} << 32); }

// The fixed prefix every pack begins with: magic, version, generation, content hash, header length.
constexpr u64 k_prefix_bytes = 4 + 4 + 8 + 8 + 4;
constexpr usize k_hash_offset = 16;

std::string hex16(u64 v) {
  char text[20];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return text;
}

bool is_hex16(std::string_view name) noexcept {
  if (name.size() != 16) return false;
  for (const char c : name)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

bool ends_with(std::string_view s, std::string_view tail) noexcept {
  return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}
// A stored pack's name, of either layout: R211's, and R208's, which is read and never written.
bool is_pack_name(std::string_view name) noexcept {
  return ends_with(name, ".omp") || ends_with(name, ".omm");
}

struct Section {
  const void* bytes;
  u64 size;
};
constexpr u32 k_sections = 4;

void sections_of(const MicromapPackView& p, const Vector<u64>& hashes, Section out[k_sections]) {
  out[0] = Section{p.indices.data(), u64{p.indices.size()} * sizeof(i32)};
  out[1] = Section{p.triangles.data(), u64{p.triangles.size()} * sizeof(gfx::MicromapTriangle)};
  out[2] = Section{hashes.data(), u64{hashes.size()} * sizeof(u64)};
  out[3] = Section{p.data.data(), u64{p.data.size()} * sizeof(u32)};
}

// Where each section begins in a pack's file, from its header's counts.
u64 indices_at(const MicromapPackIndex& x) noexcept { return x.header_bytes; }
u64 records_at(const MicromapPackIndex& x) noexcept {
  return indices_at(x) + u64{x.triangle_count} * sizeof(i32);
}
u64 hashes_at(const MicromapPackIndex& x) noexcept {
  return records_at(x) + u64{x.entry_count} * sizeof(gfx::MicromapTriangle);
}
u64 states_at(const MicromapPackIndex& x) noexcept {
  return hashes_at(x) + u64{x.entry_count} * sizeof(u64);
}

// A read takes at most this at once, and so does the scratch near ranges are read through.
constexpr u64 k_piece = u64{4} << 20;

// What a part's triangles name, hashed in order (R211): a special index as itself, an entry as its
// states' hash, never as its number. An index past the entries is hashed as itself: a writer of a
// broken pack must not read past them, and its reader refuses the index before it gets here.
u64 part_content(std::span<const i32> run, const Vector<u64>& hashes) noexcept {
  u64 words[256];
  u32 held = 0;
  u64 h = hash_combine(k_hash_seed, run.size());
  for (const i32 index : run) {
    words[held++] = index >= 0 && static_cast<u32>(index) < hashes.size()
                        ? hashes[static_cast<u32>(index)]
                        : static_cast<u64>(static_cast<i64>(index));
    if (held == 256) {
      h = hash_bytes(words, sizeof(words), h);
      held = 0;
    }
  }
  return held == 0 ? h : hash_bytes(words, usize{held} * sizeof(u64), h);
}

// What a pack's writer says of its sections: each entry's hash, and each part's record with the
// entries it is the first to name and its content.
void describe_pack(const MicromapPackView& pack, Vector<u64>& hashes,
                   Vector<MicromapPackPart>& parts) {
  const u32 entries = static_cast<u32>(pack.triangles.size());
  const u64 data_bytes = u64{pack.data.size()} * sizeof(u32);
  auto sound = [&](const gfx::MicromapTriangle& r) {
    return r.level <= gfx::k_micromap_max_level && r.data_offset % sizeof(u32) == 0 &&
           u64{r.data_offset} + gfx::micromap_entry_bytes(r.level) <= data_bytes;
  };
  hashes.assign(entries, u64{0});
  for (u32 e = 0; e < entries; ++e) {
    const gfx::MicromapTriangle& r = pack.triangles[e];
    if (sound(r))
      hashes[e] = micromap_entry_hash(pack.data.data() + r.data_offset / sizeof(u32), r.level);
  }
  parts.assign(pack.parts.begin(), pack.parts.end());
  Vector<u8> named(entries, u8{0});
  HashSet<u64> seen;
  usize first = 0;
  for (MicromapPackPart& part : parts) {
    const usize count = std::min<usize>(part.triangle_count, pack.indices.size() - first);
    const std::span<const i32> run = pack.indices.subspan(first, count);
    first += count;
    part.content = part_content(run, hashes);
    part.own_entries = 0;
    part.own_bytes = 0;
    for (const i32 index : run) {
      if (index < 0 || static_cast<u32>(index) >= entries) continue;
      const u32 e = static_cast<u32>(index);
      if (named[e] != 0) continue;
      named[e] = 1;
      if (!sound(pack.triangles[e]) || !seen.insert(hashes[e]).second) continue;
      ++part.own_entries;
      part.own_bytes += gfx::micromap_entry_bytes(pack.triangles[e].level);
    }
  }
}

std::string pack_header(u64 generation, const MicromapPackView& pack,
                        std::span<const MicromapPackPart> parts) {
  std::string out;
  put_u32(out, k_micromap_file_magic);
  put_u32(out, k_micromap_layout_parts);
  put_u64(out, generation);
  put_u64(out, 0);  // the content hash, filled below
  put_u32(out, 0);  // the header's length, filled below
  put_u32(out, static_cast<u32>(parts.size()));
  put_u32(out, static_cast<u32>(pack.indices.size()));
  put_u32(out, static_cast<u32>(pack.triangles.size()));
  put_u64(out, u64{pack.data.size()} * sizeof(u32));
  for (const MicromapPackPart& p : parts) {
    put_u64(out, p.key);
    put_u32(out, p.triangle_count);
    for (u32 l = 0; l < k_levels; ++l)
      put_u32(out, p.wanted[l]);
    put_u32(out, p.own_entries);
    put_u64(out, p.own_bytes);
    put_u64(out, p.content);
  }
  const u32 length = static_cast<u32>(out.size());
  for (u32 i = 0; i < 4; ++i)
    out[k_prefix_bytes - 4 + i] = static_cast<char>((length >> (8 * i)) & 0xffu);
  // The header's own bytes after its prefix: the sections are hashed by the part and the entry,
  // and the parts' hashes are among these bytes.
  const u64 h = hash_bytes(out.data() + k_prefix_bytes, out.size() - k_prefix_bytes);
  for (u32 i = 0; i < 8; ++i)
    out[k_hash_offset + i] = static_cast<char>((h >> (8 * i)) & 0xffu);
  return out;
}

// ---- ranges of a pack ----

struct ByteRange {
  u64 at = 0;
  u64 bytes = 0;
};
void add_range(Vector<ByteRange>& ranges, u64 at, u64 bytes) {
  if (bytes == 0) return;
  if (!ranges.empty() && ranges.back().at + ranges.back().bytes == at)
    ranges.back().bytes += bytes;
  else
    ranges.push_back(ByteRange{at, bytes});
}

// The ranges of the section at `base`, one after another into `to`. Ranges that follow each other
// within `k_micromap_read_gap` are read as one through a scratch of at most `k_piece`, so a part
// whose entries are scattered through a pack costs a few reads and not one an entry. `total` gains
// every byte read, the gaps' among them.
bool gather(const io::FileHandle& file, u64 base, const Vector<ByteRange>& ranges, void* to,
            u64& total) {
  auto* dst = static_cast<u8*>(to);
  Vector<u8> scratch;
  u64 read = 0;
  for (u32 i = 0; i < ranges.size();) {
    const u64 start = ranges[i].at;
    u64 end = start + ranges[i].bytes;
    u32 next = i + 1;
    while (next < ranges.size() && ranges[next].at >= end &&
           ranges[next].at - end <= k_micromap_read_gap &&
           ranges[next].at + ranges[next].bytes - start <= k_piece) {
      end = ranges[next].at + ranges[next].bytes;
      ++next;
    }
    if (next == i + 1) {
      for (u64 at = start; at < end; at += k_piece) {
        const u64 piece = std::min(k_piece, end - at);
        if (file.read_at(base + at, dst, piece, read) != io::Status::Ok || read != piece)
          return false;
        dst += piece;
      }
    } else {
      const u32 span = static_cast<u32>(end - start);
      if (scratch.size() < span) scratch.resize(span);
      if (file.read_at(base + start, scratch.data(), span, read) != io::Status::Ok || read != span)
        return false;
      for (u32 r = i; r < next; ++r) {
        std::memcpy(dst, scratch.data() + (ranges[r].at - start),
                    static_cast<usize>(ranges[r].bytes));
        dst += ranges[r].bytes;
      }
    }
    total += end - start;
    i = next;
  }
  return true;
}

// The pack as its header was read, open: another file under its name since (a store's rename, which
// may be of another layout) is a miss for this load, never damage.
bool open_listed(io::FileHandle& file, const MicromapPackIndex& index, std::string& why) {
  if (file.open(index.path) != io::Status::Ok) {
    why = "it did not open";
    return false;
  }
  if (file.size() != index.file_bytes) {
    why = "its length changed since its header was read";
    return false;
  }
  u8 prefix[k_prefix_bytes];
  u64 read = 0;
  if (file.read_at(0, prefix, sizeof(prefix), read) != io::Status::Ok || read != sizeof(prefix)) {
    why = "its header did not read";
    return false;
  }
  if (get_u64(prefix + k_hash_offset) != index.content_hash) {
    why = "it was replaced since its header was read";
    return false;
  }
  return true;
}

// ---- the layout before (R208's) ----

// A pack of the older layout, every section read and held to its one hash: the header after its
// prefix, then the sections in order, chained over pieces of `k_piece`, which is the layout's own
// rule and not only the read's. Then its indices and records, held to its counts. `content` says
// whether a refusal is of bytes that were read.
bool read_whole_layout(const io::FileHandle& file, const MicromapPackIndex& index,
                       MicromapPackData& out, std::string& why, bool& content) {
  content = false;
  Vector<u8> header(index.header_bytes - static_cast<u32>(k_prefix_bytes));
  u64 read = 0;
  if (file.read_at(k_prefix_bytes, header.data(), header.size(), read) != io::Status::Ok ||
      read != header.size()) {
    why = "its header did not read";
    return false;
  }
  out.parts = index.parts;
  out.indices.resize(index.triangle_count);
  out.triangles.resize(index.entry_count);
  out.data.resize(static_cast<u32>(index.data_bytes / sizeof(u32)));
  struct Into {
    void* bytes;
    u64 size;
  };
  const Into sections[3] = {
      {out.indices.data(), u64{out.indices.size()} * sizeof(i32)},
      {out.triangles.data(), u64{out.triangles.size()} * sizeof(gfx::MicromapTriangle)},
      {out.data.data(), u64{out.data.size()} * sizeof(u32)}};
  u64 h = hash_bytes(header.data(), header.size());
  u64 cursor = index.header_bytes;
  for (const Into& section : sections) {
    auto* dst = static_cast<u8*>(section.bytes);
    for (u64 at = 0; at < section.size; at += k_piece) {
      const u64 piece = std::min(k_piece, section.size - at);
      if (file.read_at(cursor, dst + at, piece, read) != io::Status::Ok || read != piece) {
        why = "a section did not read";
        return false;
      }
      h = hash_bytes(dst + at, static_cast<usize>(piece), h);
      cursor += piece;
    }
  }
  content = true;
  if (h != index.content_hash) {
    why = "its content hash is not its bytes'";
    return false;
  }
  for (u32 t = 0; t < out.indices.size(); ++t) {
    if (!gfx::micromap_index_valid(out.indices[t], index.entry_count)) {
      why = "an index names no stored entry (triangle " + std::to_string(t) + ", " +
            std::to_string(out.indices[t]) + " of " + std::to_string(index.entry_count) + ")";
      return false;
    }
  }
  for (u32 e = 0; e < out.triangles.size(); ++e) {
    const gfx::MicromapTriangle& r = out.triangles[e];
    if (r.level > gfx::k_micromap_max_level || r.format != gfx::k_micromap_format_4state ||
        r.data_offset % sizeof(u32) != 0 ||
        u64{r.data_offset} + gfx::micromap_entry_bytes(r.level) > index.data_bytes) {
      why = "a triangle record names states the pack does not hold (entry " + std::to_string(e) +
            ")";
      return false;
    }
  }
  u32 first = 0;
  for (const MicromapPackPart& part : out.parts) {
    out.first_triangle.push_back(first);
    first += part.triangle_count;
  }
  return true;
}

// Of a pack read whole, the parts asked for, as the other layout's two steps leave them: their
// indices, the entries they name and those entries' states, and the hashes that layout stores. When
// that is every part and every entry the pack is kept as it is, with no second copy of it. False
// when `parts` is not ascending parts of the pack.
bool keep_parts(MicromapPackData& whole, std::span<const u32> parts, MicromapPackData& out) {
  Vector<MicromapRun> runs;
  for (usize k = 0; k < parts.size(); ++k) {
    const u32 p = parts[k];
    if (p >= whole.parts.size() || (k != 0 && parts[k - 1] >= p)) return false;
    runs.push_back(MicromapRun{0, whole.first_triangle[p], whole.parts[p].triangle_count, nullptr});
  }
  bool all = parts.size() == whole.parts.size();
  if (all) {
    Vector<u8> named(whole.triangles.size(), u8{0});
    u32 count = 0;
    for (const i32 index : whole.indices) {
      if (index < 0 || named[static_cast<u32>(index)] != 0) continue;
      named[static_cast<u32>(index)] = 1;
      ++count;
    }
    all = count == whole.triangles.size();
  }
  if (all) {
    out = std::move(whole);
  } else {
    const MicromapPackView view = whole.view();
    if (!compact_micromaps(std::span<const MicromapPackView>(&view, 1),
                           std::span<const MicromapRun>(runs.data(), runs.size()), out)) {
      return false;
    }
    u32 first = 0;
    for (const u32 p : parts) {
      out.parts.push_back(whole.parts[p]);
      out.first_triangle.push_back(first);
      first += whole.parts[p].triangle_count;
    }
  }
  out.hashes.resize(out.triangles.size());
  for (u32 e = 0; e < out.triangles.size(); ++e) {
    const gfx::MicromapTriangle& r = out.triangles[e];
    out.hashes[e] = micromap_entry_hash(out.data.data() + r.data_offset / sizeof(u32), r.level);
  }
  for (u32 p = 0; p < out.parts.size(); ++p) {
    out.parts[p].content =
        part_content(std::span<const i32>(out.indices.data() + out.first_triangle[p],
                                          out.parts[p].triangle_count),
                     out.hashes);
  }
  return true;
}

}  // namespace

u64 micromap_entry_hash(const u32* states, u32 level) noexcept {
  return hash_bytes(states, static_cast<usize>(gfx::micromap_entry_bytes(level)),
                    hash_combine(k_hash_seed, level));
}

u64 micromap_generation(const u8 device[28], u64 shader) noexcept {
  u64 h = hash_bytes("engine.micromap.generation", 26);
  h = hash_combine(h, k_micromap_cache_version);
  h = hash_bytes(device, 28, h);
  return hash_combine(h, shader);
}

std::string micromap_generation_dir(std::string_view ddc_root, u64 generation) {
  return io::join_path(io::join_path(ddc_root, "micromaps"), hex16(generation));
}

u64 micromap_material_digest(const MicromapMaterialWords& m) noexcept {
  // Exactly what the bake reads of a record (opacity_micromap_bake.slang: `material_uv`, the
  // cutoff, the factor, the albedo and its sampler), the slots replaced by their contents. Of the
  // flags, only the bit the bake reads (`material_uv`'s; R207-L3): the foliage, normal, mip and
  // stochastic bits shade but do not bake, and keyed they would only cost a rebake. The sampler's
  // description stays whole: Vulkan applies its LOD bias and clamp to an explicit level-0 sample
  // too, so a sampler word is not provably outside what the bake reads.
  const gfx::ResolveMaterial& r = m.record;
  const u32 words[] = {r.flags & gfx::k_material_uv_transform,
                       bits_of(r.uv_scale),
                       bits_of(r.uv_transform.x),
                       bits_of(r.uv_transform.y),
                       bits_of(r.uv_transform.z),
                       bits_of(r.uv_transform.w),
                       bits_of(r.uv_offset.x),
                       bits_of(r.uv_offset.y),
                       bits_of(r.uv_offset.z),
                       bits_of(r.uv_offset.w),
                       r.albedo_texture == gfx::k_no_texture ? 0u : 1u};
  u64 h = hash_bytes(words, sizeof(words), k_hash_seed);
  h = hash_combine(h, m.albedo_identity);
  return hash_combine(h, m.sampler_identity);
}

u64 micromap_part_key(const MicromapPartKeyInput& in) noexcept {
  u64 h = hash_bytes("engine.micromap.part", 20);
  h = hash_combine(h, in.generation);
  h = hash_combine(h, in.level_cap);
  h = hash_combine(h, bits_of(in.target_texels));
  const usize n = in.locals.size();
  h = hash_combine(h, n);
  for (usize i = 0; i < n; ++i) {
    h = hash_combine(h, in.locals[i]);
    h = hash_combine(h, i < in.triangle_counts.size() ? in.triangle_counts[i] : ~0u);
    h = hash_combine(h, i < in.materials.size() ? in.materials[i] : ~u64{0});
    h = hash_combine(h, i < in.digests.size() ? in.digests[i] : ~u64{0});
  }
  return h;
}

void micromap_key_materials(MicromapKeyState& state, std::span<const u32> list,
                            std::span<const gfx::ResolveMaterial> table,
                            const HashMap<u32, u64>& slots, std::span<const u32> sampler_slots,
                            std::span<const u32> sampler_keys, std::string_view root) {
  state.material_digests.clear();
  state.unkeyed.clear();
  state.root.clear();
  if (list.empty()) return;
  if (root.empty()) {
    state.unkeyed = "the load reads no derived-data root";
    return;
  }
  // Each masked material once: the list names the materials by index, and a part's key names
  // the digest of the record each index holds.
  Vector<u64> digests(static_cast<u32>(table.size()), u64{0});
  for (usize i = 1; i < list.size(); i += 2) {
    const u32 material = list[i];
    if (material >= table.size()) {
      state.unkeyed =
          "a masked cluster names material " + std::to_string(material) + ", past the table";
      return;
    }
    if (digests[material] != 0) continue;
    MicromapMaterialWords w;
    w.record = table[material];
    if (w.record.albedo_texture != gfx::k_no_texture) {
      const u64* content = slots.find_value(w.record.albedo_texture);
      if (content == nullptr) {
        state.unkeyed =
            "material " + std::to_string(material) + "'s albedo texture has no content identity";
        return;
      }
      w.albedo_identity = *content;
      for (usize s = 0; s < sampler_slots.size() && s < sampler_keys.size(); ++s)
        if (sampler_slots[s] == w.record.sampler)
          w.sampler_identity = u64{sampler_keys[s]} | (u64{1} << 32);
      if (w.sampler_identity == 0) {
        state.unkeyed =
            "material " + std::to_string(material) + "'s sampler is not one the materials made";
        return;
      }
    }
    digests[material] = micromap_material_digest(w) | 1u;  // never 0: 0 is "not masked"
  }
  state.material_digests = std::move(digests);
  state.root = std::string(root);
}

// ---- packs --------------------------------------------------------------------------------------

std::string micromap_pack_path(std::string_view ddc_root, u64 generation,
                               std::span<const MicromapPackPart> parts) {
  u64 h = hash_bytes("engine.micromap.pack", 20);
  for (const MicromapPackPart& p : parts)
    h = hash_combine(h, p.key);
  return io::join_path(micromap_generation_dir(ddc_root, generation), hex16(h) + ".omp");
}

std::string micromap_pack_header(u64 generation, const MicromapPackView& pack) {
  Vector<u64> hashes;
  Vector<MicromapPackPart> parts;
  describe_pack(pack, hashes, parts);
  return pack_header(generation, pack,
                     std::span<const MicromapPackPart>(parts.data(), parts.size()));
}

bool write_micromap_pack(const std::string& path, u64 generation, const MicromapPackView& pack,
                         std::string* error) {
  auto fail = [&](const std::string& why, const std::string& temp) {
    if (error != nullptr) *error = why;
    if (!temp.empty()) (void)io::remove_file(temp);
    return false;
  };
  const std::string dir(io::parent_path(path));
  if (io::make_directories(dir) != io::Status::Ok) return fail("cannot make " + dir, {});
  // A name of this write's own, so two loads writing one pack never write one file: the clock and
  // 64 bits from the system's generator, since two processes can read one clock value (R207-L1).
  u64 token = 0;
  (void)platform::secure_random(std::span<u8>(reinterpret_cast<u8*>(&token), sizeof(token)));
  const std::string temp =
      path + "." + std::to_string(time::monotonic_ns()) + "." + hex16(token) + ".tmp";
  Vector<u64> hashes;
  Vector<MicromapPackPart> described;
  describe_pack(pack, hashes, described);
  const std::string header = pack_header(
      generation, pack, std::span<const MicromapPackPart>(described.data(), described.size()));
  if (io::write_file(temp, header) != io::Status::Ok) return fail("cannot write " + temp, temp);
  Section parts[k_sections];
  sections_of(pack, hashes, parts);
  u64 file_bytes = header.size();
  for (const Section& part : parts)
    file_bytes += part.size;
  constexpr u64 k_chunk = u64{64} << 20;
  for (const Section& part : parts) {
    const auto* p = static_cast<const char*>(part.bytes);
    for (u64 at = 0; at < part.size; at += k_chunk) {
      const std::string_view chunk(p + at, static_cast<usize>(std::min(k_chunk, part.size - at)));
      if (io::append_file(temp, chunk) != io::Status::Ok)
        return fail("cannot append to " + temp, temp);
    }
  }
  // A rename over a file someone holds without sharing its deletion — a scanner reading the file
  // just written, a reader of another build — fails on Windows (F30). The name is a hash of the
  // parts' keys, so a pack there whose generation, length and content hash are this one's is the
  // same answer: it stays, and the publish succeeded. Anything else is tried again briefly, never
  // on the frame's path (a store runs at load), and then not stored (R207-L2): nothing is lost
  // but this write.
  const u64 content_hash = get_u64(reinterpret_cast<const u8*>(header.data()) + k_hash_offset);
  auto holds_this_pack = [&] {
    MicromapPackIndex there;
    return read_micromap_pack_index(path, generation, there) && there.file_bytes == file_bytes &&
           there.content_hash == content_hash;
  };
  for (u32 attempt = 1;; ++attempt) {
    if (io::rename_path(temp, path) == io::Status::Ok) return true;
    if (holds_this_pack()) {
      (void)io::remove_file(temp);
      return true;
    }
    if (attempt == k_micromap_publish_tries) break;
    platform::sleep_ms(k_micromap_publish_wait_ms);
  }
  return fail(io::exists(path)
                  ? "cannot rename " + temp + " over " + path + ": the file there is in use"
                  : "cannot rename " + temp,
              temp);
}

MicromapPackView MicromapPackData::view() const {
  MicromapPackView v;
  v.parts = std::span<const MicromapPackPart>(parts.data(), parts.size());
  v.indices = std::span<const i32>(indices.data(), indices.size());
  v.triangles = std::span<const gfx::MicromapTriangle>(triangles.data(), triangles.size());
  v.data = std::span<const u32>(data.data(), data.size());
  return v;
}

u64 MicromapPackData::states_bytes() const noexcept {
  if (!data.empty()) return u64{data.size()} * sizeof(u32);
  return triangles.empty() ? 0
                           : u64{triangles.back().data_offset} +
                                 gfx::micromap_entry_bytes(triangles.back().level);
}

u64 MicromapPackData::held_bytes() const noexcept {
  return u64{parts.size()} * sizeof(MicromapPackPart) + u64{first_triangle.size()} * sizeof(u32) +
         u64{indices.size()} * sizeof(i32) +
         u64{triangles.size()} * sizeof(gfx::MicromapTriangle) + u64{data.size()} * sizeof(u32) +
         u64{hashes.size()} * sizeof(u64) + u64{stored_offsets.size()} * sizeof(u32);
}

bool read_micromap_pack_index(const std::string& path, u64 generation, MicromapPackIndex& out) {
  out = MicromapPackIndex{};
  out.path = path;
  io::FileHandle file;
  if (file.open(path) != io::Status::Ok) {
    out.refused = "it did not open";
    return false;
  }
  out.file_bytes = file.size();
  // From here a refusal is of the bytes, and the pack is damaged, unless a read itself failed.
  out.damaged = true;
  u8 prefix[k_micromap_pack_fixed_bytes];
  u64 read = 0;
  if (out.file_bytes < sizeof(prefix)) {
    out.refused = "shorter than a pack's header";
    return false;
  }
  if (file.read_at(0, prefix, sizeof(prefix), read) != io::Status::Ok || read != sizeof(prefix)) {
    out.damaged = false;
    out.refused = "its header did not read";
    return false;
  }
  if (get_u32(prefix) != k_micromap_file_magic) {
    out.refused = "not a stored bake";
    return false;
  }
  out.layout = get_u32(prefix + 4);
  const bool whole = out.layout == k_micromap_layout_whole;
  if (!whole && out.layout != k_micromap_layout_parts) {
    out.refused = "of layout version " + std::to_string(out.layout) + ", this reads " +
                  std::to_string(k_micromap_layout_whole) + " and " +
                  std::to_string(k_micromap_layout_parts);
    return false;
  }
  if (get_u64(prefix + 8) != generation) {
    out.refused = "made for another generation";
    return false;
  }
  out.content_hash = get_u64(prefix + k_hash_offset);
  out.header_bytes = get_u32(prefix + k_prefix_bytes - 4);
  const u32 part_count = get_u32(prefix + k_prefix_bytes);
  out.triangle_count = get_u32(prefix + k_prefix_bytes + 4);
  out.entry_count = get_u32(prefix + k_prefix_bytes + 8);
  out.data_bytes = get_u64(prefix + k_prefix_bytes + 12);
  // The file bounds every count before anything is allocated: the header is exactly its parts'
  // records, every section fits the file, and the sections and the header are the file.
  const u32 record_bytes =
      whole ? k_micromap_whole_part_record_bytes : k_micromap_part_record_bytes;
  if (u64{part_count} * record_bytes + k_micromap_pack_fixed_bytes != out.header_bytes ||
      out.header_bytes > out.file_bytes) {
    out.refused = "its header's length is not its parts'";
    return false;
  }
  const u64 sizes[k_sections] = {u64{out.triangle_count} * sizeof(i32),
                                 u64{out.entry_count} * sizeof(gfx::MicromapTriangle),
                                 whole ? 0 : u64{out.entry_count} * sizeof(u64), out.data_bytes};
  u64 total = out.header_bytes;
  for (const u64 size : sizes) {
    if (size > out.file_bytes) {
      out.refused = "a section names more bytes than the file holds";
      return false;
    }
    total += size;
  }
  if (total != out.file_bytes || out.data_bytes % sizeof(u32) != 0) {
    out.refused = "its length is not its sections' (" + std::to_string(out.file_bytes) +
                  " bytes, " + std::to_string(total) + " named)";
    return false;
  }
  if (out.entry_count > out.triangle_count) {
    out.refused = "it stores more entries than it has triangles";
    return false;
  }
  // Everything after the prefix, the counts again among it: what the header's hash covers. The
  // older layout's covers the sections too, so it is held when they are read, and until then its
  // parts are only a claim: at worst a pack read for nothing.
  Vector<u8> hashed(out.header_bytes - static_cast<u32>(k_prefix_bytes));
  if (file.read_at(k_prefix_bytes, hashed.data(), hashed.size(), read) != io::Status::Ok ||
      read != hashed.size()) {
    out.damaged = false;
    out.refused = "its part records did not read";
    return false;
  }
  if (!whole && hash_bytes(hashed.data(), hashed.size()) != out.content_hash) {
    out.refused = "its header's content hash is not its bytes'";
    return false;
  }
  u64 triangles = 0;
  out.parts.resize(part_count);
  for (u32 p = 0; p < part_count; ++p) {
    const u8* r = hashed.data() + (k_micromap_pack_fixed_bytes - k_prefix_bytes) +
                  u64{p} * record_bytes;
    MicromapPackPart& part = out.parts[p];
    part.key = get_u64(r);
    part.triangle_count = get_u32(r + 8);
    for (u32 l = 0; l < k_levels; ++l)
      part.wanted[l] = get_u32(r + 12 + 4 * l);
    triangles += part.triangle_count;
    if (whole) continue;
    const u8* own = r + k_micromap_whole_part_record_bytes;
    part.own_entries = get_u32(own);
    part.own_bytes = get_u64(own + 4);
    part.content = get_u64(own + 12);
  }
  if (triangles != out.triangle_count) {
    out.refused = "its parts' triangles are not its own count";
    return false;
  }
  out.damaged = false;
  return true;
}

bool read_micromap_part_tables(const MicromapPackIndex& index, std::span<const u32> parts,
                               MicromapPackData& out, std::string* refused, bool* damaged) {
  out = MicromapPackData{};
  // `content`: the bytes were read and are refused for what they say (R208-L7); otherwise the
  // file did not open, moved under the read or a read failed, and it is a miss and left alone.
  auto fail = [&](const std::string& why, bool content) {
    if (refused != nullptr) *refused = why;
    if (damaged != nullptr) *damaged = content;
    out = MicromapPackData{};
    return false;
  };
  if (damaged != nullptr) *damaged = false;
  io::FileHandle file;
  std::string why;
  if (!open_listed(file, index, why)) return fail(why, false);
  if (index.layout == k_micromap_layout_whole) {
    MicromapPackData whole;
    bool content = false;
    if (!read_whole_layout(file, index, whole, why, content)) return fail(why, content);
    if (!keep_parts(whole, parts, out)) {
      return fail("it was asked for parts it does not hold", false);
    }
    out.read_bytes = index.file_bytes;
    return true;
  }

  // The parts asked for, where each one's triangles are in the pack and where they go here.
  Vector<u32> pack_first;
  u32 triangles = 0;
  {
    u32 first = 0;
    usize next = 0;
    for (u32 p = 0; p < index.parts.size() && next < parts.size(); ++p) {
      const MicromapPackPart& part = index.parts[p];
      if (parts[next] == p) {
        out.parts.push_back(part);
        out.first_triangle.push_back(triangles);
        pack_first.push_back(first);
        triangles += part.triangle_count;
        ++next;
      }
      first += part.triangle_count;
    }
    if (next != parts.size()) return fail("it was asked for parts it does not hold", false);
  }
  out.indices.resize(triangles);
  Vector<ByteRange> ranges;
  for (u32 p = 0; p < out.parts.size(); ++p)
    add_range(ranges, u64{pack_first[p]} * sizeof(i32),
              u64{out.parts[p].triangle_count} * sizeof(i32));
  if (!gather(file, indices_at(index), ranges, out.indices.data(), out.read_bytes))
    return fail("a section did not read", false);

  // The entries those triangles name, numbered again in the pack's order. Every index is held to
  // the pack's count before it is used as one.
  Vector<u32> number(index.entry_count, u32{0});
  for (u32 p = 0; p < out.parts.size(); ++p) {
    for (u32 t = 0; t < out.parts[p].triangle_count; ++t) {
      const i32 named = out.indices[out.first_triangle[p] + t];
      if (!gfx::micromap_index_valid(named, index.entry_count)) {
        return fail("an index names no stored entry (triangle " +
                        std::to_string(pack_first[p] + t) + ", " + std::to_string(named) + " of " +
                        std::to_string(index.entry_count) + ")",
                    true);
      }
      if (named >= 0) number[static_cast<u32>(named)] = 1;
    }
  }
  Vector<u32> entries;
  ranges.clear();
  for (u32 e = 0; e < index.entry_count; ++e) {
    if (number[e] == 0) continue;
    number[e] = static_cast<u32>(entries.size());
    entries.push_back(e);
    add_range(ranges, u64{e} * sizeof(u64), sizeof(u64));
  }
  for (i32& named : out.indices)
    if (named >= 0) named = static_cast<i32>(number[static_cast<u32>(named)]);

  // Their records and their hashes: eight bytes each, so the same ranges of two sections.
  static_assert(sizeof(gfx::MicromapTriangle) == sizeof(u64));
  out.triangles.resize(static_cast<u32>(entries.size()));
  out.hashes.resize(static_cast<u32>(entries.size()));
  if (!gather(file, records_at(index), ranges, out.triangles.data(), out.read_bytes) ||
      !gather(file, hashes_at(index), ranges, out.hashes.data(), out.read_bytes)) {
    return fail("a section did not read", false);
  }
  out.stored_offsets.resize(static_cast<u32>(entries.size()));
  // The entries' states laid out together: never more than the pack holds, whatever its records
  // say, and inside the 32-bit offsets a record has.
  const u64 most = std::min(index.data_bytes, u64{0xffffffffu});
  u64 bytes = 0;
  for (u32 e = 0; e < entries.size(); ++e) {
    gfx::MicromapTriangle& r = out.triangles[e];
    if (r.level > gfx::k_micromap_max_level || r.format != gfx::k_micromap_format_4state ||
        r.data_offset % sizeof(u32) != 0 ||
        u64{r.data_offset} + gfx::micromap_entry_bytes(r.level) > index.data_bytes ||
        bytes + gfx::micromap_entry_bytes(r.level) > most) {
      return fail("a triangle record names states the pack does not hold (entry " +
                      std::to_string(entries[e]) + ")",
                  true);
    }
    out.stored_offsets[e] = r.data_offset;
    r.data_offset = static_cast<u32>(bytes);
    bytes += gfx::micromap_entry_bytes(r.level);
  }
  for (u32 p = 0; p < out.parts.size(); ++p) {
    const std::span<const i32> run(out.indices.data() + out.first_triangle[p],
                                   out.parts[p].triangle_count);
    if (part_content(run, out.hashes) != out.parts[p].content)
      return fail("a part's content hash is not its triangles' (part " + std::to_string(p) +
                      " of those read)",
                  true);
  }
  return true;
}

bool read_micromap_part_states(const MicromapPackIndex& index, MicromapPackData& out,
                               std::string* refused, bool* damaged) {
  auto fail = [&](const std::string& why, bool content) {
    if (refused != nullptr) *refused = why;
    if (damaged != nullptr) *damaged = content;
    out = MicromapPackData{};
    return false;
  };
  if (damaged != nullptr) *damaged = false;
  if (index.layout == k_micromap_layout_whole) {
    out.hashes = Vector<u64>{};  // its states were read, and checked, with its tables
    return true;
  }
  io::FileHandle file;
  std::string why;
  if (!open_listed(file, index, why)) return fail(why, false);
  Vector<ByteRange> ranges;
  for (u32 e = 0; e < out.triangles.size(); ++e)
    add_range(ranges, out.stored_offsets[e], gfx::micromap_entry_bytes(out.triangles[e].level));
  out.data.resize(static_cast<u32>(out.states_bytes() / sizeof(u32)));
  if (!gather(file, states_at(index), ranges, out.data.data(), out.read_bytes))
    return fail("a section did not read", false);
  for (u32 e = 0; e < out.triangles.size(); ++e) {
    const gfx::MicromapTriangle& r = out.triangles[e];
    if (micromap_entry_hash(out.data.data() + r.data_offset / sizeof(u32), r.level) !=
        out.hashes[e]) {
      return fail("an entry's content hash is not its states' (entry " + std::to_string(e) +
                      " of those read)",
                  true);
    }
  }
  out.hashes = Vector<u64>{};
  out.stored_offsets = Vector<u32>{};
  return true;
}

bool read_micromap_pack(const MicromapPackIndex& index, MicromapPackData& out, std::string* refused,
                        bool* damaged) {
  Vector<u32> all(static_cast<u32>(index.parts.size()));
  for (u32 p = 0; p < all.size(); ++p)
    all[p] = p;
  return read_micromap_part_tables(index, std::span<const u32>(all.data(), all.size()), out,
                                   refused, damaged) &&
         read_micromap_part_states(index, out, refused, damaged);
}

// ---- the assembly -------------------------------------------------------------------------------

namespace {

// An entry's micro-triangles by state: the first 4^level two-bit states of its words (the rest of
// the last word is padding).
void count_states(const u32* words, u32 level, u64 out[3]) noexcept {
  const u64 states = u64{1} << (2 * level);
  out[0] = out[1] = out[2] = 0;
  for (u64 s = 0; s < states; ++s) {
    const u32 v = (words[s / 16] >> (2 * (s % 16))) & 3u;
    if (v == gfx::k_micromap_transparent)
      ++out[0];
    else if (v == gfx::k_micromap_opaque)
      ++out[1];
    else
      ++out[2];
  }
}

}  // namespace

bool assemble_micromaps(std::span<const MicromapPackView> sources,
                        std::span<const MicromapRun> runs, MicromapAssembly& out) {
  return assemble_micromaps_hashed(sources, runs, out, &hash_bytes);
}

bool assemble_micromaps_hashed(std::span<const MicromapPackView> sources,
                               std::span<const MicromapRun> runs, MicromapAssembly& out,
                               MicromapStatesHash hash) {
  out = MicromapAssembly{};
  gfx::MicromapStats& stats = out.stats;
  u32 triangle_count = 0;
  for (const MicromapRun& run : runs) {
    // Every run inside its source's indices, checked rather than assumed (R208-M2); the records and
    // states each index names were held to the source's own counts when it was read.
    if (run.source >= sources.size() ||
        u64{run.first} + run.count > sources[run.source].indices.size()) {
      return false;
    }
    triangle_count += run.count;
  }
  out.indices.reserve(triangle_count);
  // Per source, its entries' assembled numbers (~0 until first named), and per assembled entry its
  // micro-triangles by state.
  Vector<Vector<u32>> named(static_cast<u32>(sources.size()));
  for (u32 s = 0; s < sources.size(); ++s)
    named[s].assign(static_cast<u32>(sources[s].triangles.size()), ~0u);
  Vector<u64> counts;  // 3 per assembled entry
  HashMap<u64, u32> by_states;
  u64 data_bytes = 0;
  for (const MicromapRun& run : runs) {
    const MicromapPackView& src = sources[run.source];
    if (run.wanted != nullptr)
      for (u32 l = 0; l < k_levels; ++l)
        stats.wanted_per_level[l] += run.wanted[l];
    for (u32 t = 0; t < run.count; ++t) {
      const i32 index = src.indices[run.first + t];
      if (index < 0) {
        out.indices.push_back(index);
        if (index == gfx::k_micromap_fully_transparent)
          ++stats.special_transparent;
        else if (index == gfx::k_micromap_fully_opaque)
          ++stats.special_opaque;
        else
          ++stats.special_unknown;
        continue;
      }
      u32& entry = named[run.source][static_cast<u32>(index)];
      const gfx::MicromapTriangle& record = src.triangles[static_cast<u32>(index)];
      const u32 words = static_cast<u32>(gfx::micromap_entry_bytes(record.level) / sizeof(u32));
      const u32* states = src.data.data() + record.data_offset / sizeof(u32);
      if (entry == ~0u) {
        // Shared with an earlier entry of the same level and the same words, else a new one.
        const u64 hashed =
            hash(states, words * sizeof(u32), hash_combine(k_hash_seed, record.level));
        const u32* earlier = by_states.find_value(hashed);
        if (earlier != nullptr) {
          const u32 e = *earlier;
          const MicromapPackView& other = sources[out.entry_source[e]];
          const gfx::MicromapTriangle& theirs = other.triangles[out.entry_index[e]];
          if (theirs.level == record.level &&
              std::memcmp(other.data.data() + theirs.data_offset / sizeof(u32), states,
                          words * sizeof(u32)) == 0) {
            entry = e;
          } else {
            ++stats.dedup_mismatches;
          }
        }
        if (entry == ~0u) {
          entry = static_cast<u32>(out.triangles.size());
          if (earlier == nullptr) by_states.try_emplace(hashed, entry);
          gfx::MicromapTriangle made;
          made.data_offset = static_cast<u32>(data_bytes);
          made.level = record.level;
          out.triangles.push_back(made);
          out.entry_source.push_back(run.source);
          out.entry_index.push_back(static_cast<u32>(index));
          u64 c[3];
          count_states(states, record.level, c);
          counts.push_back(c[0]);
          counts.push_back(c[1]);
          counts.push_back(c[2]);
          data_bytes += gfx::micromap_entry_bytes(record.level);
          ++stats.unique_per_level[record.level];
        }
      }
      out.indices.push_back(static_cast<i32>(entry));
      ++stats.entries_per_level[record.level];
      const u64* c = counts.data() + u64{entry} * 3;
      stats.micro_transparent += c[0];
      stats.micro_opaque += c[1];
      stats.micro_unknown += c[2];
      stats.micro_per_level[record.level] += c[0] + c[1] + c[2];
      stats.unknown_per_level[record.level] += c[2];
    }
  }
  stats.triangles = triangle_count;
  for (u32 l = 0; l < k_levels; ++l)
    stats.unique_entries += stats.unique_per_level[l];
  stats.data_bytes = data_bytes;
  stats.index_bytes = u64{triangle_count} * sizeof(i32);
  out.total_bytes =
      data_bytes + stats.index_bytes + u64{out.triangles.size()} * gfx::k_micromap_triangle_bytes;
  return true;
}

bool compact_micromaps(std::span<const MicromapPackView> sources, std::span<const MicromapRun> runs,
                       MicromapPackData& out) {
  out = MicromapPackData{};
  MicromapAssembly packed;
  if (!assemble_micromaps(sources, runs, packed)) return false;
  out.data.assign(static_cast<u32>(packed.stats.data_bytes / sizeof(u32)), 0u);
  for (u32 e = 0; e < packed.triangles.size(); ++e) {
    const MicromapPackView& src = sources[packed.entry_source[e]];
    const gfx::MicromapTriangle& from = src.triangles[packed.entry_index[e]];
    std::memcpy(out.data.data() + packed.triangles[e].data_offset / sizeof(u32),
                src.data.data() + from.data_offset / sizeof(u32),
                static_cast<usize>(gfx::micromap_entry_bytes(from.level)));
  }
  out.indices = std::move(packed.indices);
  out.triangles = std::move(packed.triangles);
  return true;
}

// ---- a bake with no store (R212) ----------------------------------------------------------------

bool share_micromap_sections(const gfx::MicromapSections& sections, MicromapShared& out) {
  out = MicromapShared{};
  const u32 entries = static_cast<u32>(sections.triangles.size());
  const u64 data_bytes = static_cast<u64>(sections.data.size()) * sizeof(u32);
  // The bake's own sections, but the assembly reads through every index and record unchecked, so
  // each is held to the sections first, as a pack's are when it is read: one pass, nothing copied.
  for (const gfx::MicromapTriangle& r : sections.triangles) {
    if (r.level > gfx::k_micromap_max_level || r.data_offset % sizeof(u32) != 0 ||
        u64{r.data_offset} + gfx::micromap_entry_bytes(r.level) > data_bytes) {
      return false;
    }
  }
  // What the sharing hashes: each entry a triangle names, once (the assembly's own rule).
  Vector<u8> named(entries, u8{0});
  u64 hashed = 0;
  for (const i32 index : sections.indices) {
    if (!gfx::micromap_index_valid(index, entries)) return false;
    if (index < 0) continue;
    u8& seen = named[static_cast<u32>(index)];
    if (seen != 0) continue;
    seen = 1;
    hashed += gfx::micromap_entry_bytes(sections.triangles[static_cast<usize>(index)].level);
  }
  const gfx::MicromapStats* baked = sections.stats;
  // The texel target's histogram is the bake's to know: from its measures, or from the
  // per-triangle levels when a writer handed none.
  u32 wanted[k_levels] = {};
  if (baked != nullptr) {
    for (u32 l = 0; l < k_levels; ++l)
      wanted[l] = baked->wanted_per_level[l];
  } else {
    for (const u8 w : sections.wanted)
      if (u32{w} < k_levels) ++wanted[w];
  }
  out.source.indices = sections.indices;
  out.source.triangles = sections.triangles;
  out.source.data = sections.data;
  MicromapRun run;
  run.source = 0;
  run.first = 0;
  run.count = static_cast<u32>(sections.indices.size());
  run.wanted = wanted;
  if (!assemble_micromaps(std::span<const MicromapPackView>(&out.source, 1),
                          std::span<const MicromapRun>(&run, 1), out.assembly)) {
    out = MicromapShared{};
    return false;
  }
  // What the states cannot say is the bake's: its sample points' diagnostic, its cap, its budget's
  // drop, its time; and a proposal refused by either is an entry of its own, so the two add.
  gfx::MicromapStats& s = out.assembly.stats;
  if (baked != nullptr) {
    s.micro_unknown_filter = baked->micro_unknown_filter;
    s.dedup_mismatches += baked->dedup_mismatches;
    s.level_cap = baked->level_cap;
    s.levels_dropped = baked->levels_dropped;
    s.bake_ms = baked->bake_ms;
  }
  out.bake_entries = entries;
  out.hashed_bytes = hashed;
  return true;
}

namespace {

struct AssemblyFill {
  const Vector<u32>* cluster_first = nullptr;
  std::span<const MicromapPackView> sources;
  const MicromapAssembly* assembly = nullptr;

  static bool fill(void* context, gfx::MicromapSection section, void* dst, u64 bytes) {
    const auto& self = *static_cast<const AssemblyFill*>(context);
    const MicromapAssembly& a = *self.assembly;
    switch (section) {
      case gfx::MicromapSection::cluster_first:
        if (bytes != u64{self.cluster_first->size()} * sizeof(u32)) return false;
        std::memcpy(dst, self.cluster_first->data(), static_cast<usize>(bytes));
        return true;
      case gfx::MicromapSection::indices:
        if (bytes != u64{a.indices.size()} * sizeof(i32)) return false;
        std::memcpy(dst, a.indices.data(), static_cast<usize>(bytes));
        return true;
      case gfx::MicromapSection::triangles:
        if (bytes != u64{a.triangles.size()} * sizeof(gfx::MicromapTriangle)) return false;
        std::memcpy(dst, a.triangles.data(), static_cast<usize>(bytes));
        return true;
      case gfx::MicromapSection::data: {
        if (bytes != a.stats.data_bytes) return false;
        auto* out = static_cast<u8*>(dst);
        for (u32 e = 0; e < a.triangles.size(); ++e) {
          const MicromapPackView& src = self.sources[a.entry_source[e]];
          const gfx::MicromapTriangle& from = src.triangles[a.entry_index[e]];
          std::memcpy(out + a.triangles[e].data_offset,
                      reinterpret_cast<const u8*>(src.data.data()) + from.data_offset,
                      static_cast<usize>(gfx::micromap_entry_bytes(from.level)));
        }
        return true;
      }
    }
    return false;
  }
};

}  // namespace

bool restore_assembled_micromaps(const gfx::Device& device, u32 cluster_count,
                                 std::span<const u32> items, std::span<const u32> triangle_counts,
                                 std::span<const MicromapPackView> sources,
                                 const MicromapAssembly& assembly, gfx::OpacityMicromapSet& out,
                                 std::string* error) {
  Vector<u32> cluster_first;
  gfx::micromap_cluster_first(cluster_count, items, triangle_counts, cluster_first);
  AssemblyFill fill;
  fill.cluster_first = &cluster_first;
  fill.sources = sources;
  fill.assembly = &assembly;
  gfx::MicromapRestore restore;
  restore.cluster_count = cluster_count;
  restore.triangle_count = static_cast<u32>(assembly.indices.size());
  restore.entry_count = static_cast<u32>(assembly.triangles.size());
  restore.data_bytes = assembly.stats.data_bytes;
  restore.stats = assembly.stats;
  restore.fill = &AssemblyFill::fill;
  restore.context = &fill;
  return gfx::restore_opacity_micromaps(device, restore, out, error);
}

// ---- a generation's packs (R211) ----------------------------------------------------------------

void open_micromap_store(std::string_view ddc_root, u64 generation, MicromapStore& out,
                         MicromapCacheReport& report, Vector<std::string>& damaged) {
  out = MicromapStore{};
  out.generation = generation;
  const std::string dir = micromap_generation_dir(ddc_root, generation);
  Vector<io::DirEntry> entries;
  if (io::list_directory(dir, entries) != io::Status::Ok) return;
  for (const io::DirEntry& e : entries) {
    if (e.is_directory || !is_pack_name(e.name)) continue;
    MicromapPackIndex index;
    if (!read_micromap_pack_index(io::join_path(dir, e.name), generation, index)) {
      // A pack in this generation's folder whose bytes are not one of its packs is of no use to
      // any load: removed at this load's store. One that did not open or read is left (R208-L7).
      ++report.packs_refused;
      if (report.refused.empty()) report.refused = e.name + ": " + index.refused;
      if (index.damaged) damaged.push_back(index.path);
      continue;
    }
    report.header_bytes += index.header_bytes;
    out.packs.push_back(std::move(index));
  }
  std::sort(out.packs.begin(), out.packs.end(),
            [](const MicromapPackIndex& a, const MicromapPackIndex& b) {
              if (a.parts.size() != b.parts.size()) return a.parts.size() > b.parts.size();
              if (a.layout != b.layout) return a.layout > b.layout;
              return a.path < b.path;
            });
  const u32 count = static_cast<u32>(out.packs.size());
  out.superseded.assign(count, u8{0});
  out.refused.assign(count, u8{0});
  for (u32 p = 0; p < count; ++p) {
    bool first_to_hold = false;
    for (u32 i = 0; i < out.packs[p].parts.size(); ++i)
      first_to_hold =
          out.parts.try_emplace(out.packs[p].parts[i].key, (u64{p} << 32) | i).second ||
          first_to_hold;
    if (first_to_hold) continue;
    out.superseded[p] = 1;
    ++report.superseded_packs;
  }
  report.packs = count;
}

void read_micromap_store(MicromapStore& store, std::span<const MicromapWant> wants, u64 budget,
                         MicromapStoreRead& out, MicromapCacheReport& report,
                         Vector<std::string>& damaged) {
  out = MicromapStoreRead{};
  const u32 want_count = static_cast<u32>(wants.size());
  out.source.assign(want_count, k_micromap_not_stored);
  out.part.assign(want_count, 0u);

  // The wants the headers answer, pack by pack and in each pack's order of parts.
  struct Need {
    u32 pack;
    u32 part;
    u32 want;
  };
  Vector<Need> needs;
  u64 triangles = 0;
  for (u32 w = 0; w < want_count; ++w) {
    triangles += wants[w].triangles;
    const u64* at = store.parts.find_value(wants[w].key);
    if (at == nullptr) continue;
    const u32 pack = static_cast<u32>(*at >> 32);
    const u32 part = static_cast<u32>(*at & 0xffffffffu);
    if (store.refused[pack] != 0) continue;
    // A stored part stands for this one only if it has its triangles (R208-M2): a 64-bit key that
    // collides over other content is a miss, baked, and never a read past the part.
    const u32 stored = store.packs[pack].parts[part].triangle_count;
    if (stored != wants[w].triangles) {
      if (report.refused.empty()) {
        report.refused = store.packs[pack].path +
                         ": a stored part's triangle count is not the scene part's (" +
                         std::to_string(stored) + " stored, " + std::to_string(wants[w].triangles) +
                         " here)";
      }
      continue;
    }
    needs.push_back(Need{pack, part, w});
  }
  std::sort(needs.begin(), needs.end(), [](const Need& a, const Need& b) {
    if (a.pack != b.pack) return a.pack < b.pack;
    if (a.part != b.part) return a.part < b.part;
    return a.want < b.want;
  });

  // What the headers say it comes to at the least. Two packs may hold the same entries, so their
  // figures do not add: the largest one's stands.
  const u64 index_bytes = triangles * sizeof(i32);
  u64 most = 0;
  for (u32 n = 0; n < needs.size();) {
    const MicromapPackIndex& index = store.packs[needs[n].pack];
    u64 own = 0;
    u32 end = n;
    for (; end < needs.size() && needs[end].pack == needs[n].pack; ++end) {
      if (end != n && needs[end].part == needs[end - 1].part) continue;
      const MicromapPackPart& part = index.parts[needs[end].part];
      own += part.own_bytes + u64{part.own_entries} * gfx::k_micromap_triangle_bytes;
    }
    most = std::max(most, own);
    report.whole_bytes += index.file_bytes;
    n = end;
  }
  if (budget != 0 && index_bytes + most > budget) {
    ++report.caps_from_headers;
    out.over_budget = true;
    return;
  }

  auto refuse = [&](u32 pack, const std::string& why, bool spoiled) {
    store.refused[pack] = 1;
    ++report.packs_refused;
    if (report.refused.empty()) report.refused = store.packs[pack].path + ": " + why;
    // Removed only when its bytes were read and refused for what they say (R208-L7).
    if (spoiled) damaged.push_back(store.packs[pack].path);
    ENGINE_LOG_WARN(log_renderer, "stored opacity micromaps refused",
                    log::field("path", std::string_view{store.packs[pack].path}),
                    log::field("reason", std::string_view{why}));
  };

  // The tables of the parts wanted, and nothing else of any pack.
  Vector<u32> pack_of;  // per pack of `out.packs`, its place in the store
  u64 entry_bytes = 0;  // an entry in two packs counted twice
  u64 kept = 0;         // held of the packs before the one being read
  Vector<u32> parts;
  for (u32 n = 0; n < needs.size();) {
    const u32 pack = needs[n].pack;
    const u32 begin = n;
    parts.clear();
    for (; n < needs.size() && needs[n].pack == pack; ++n)
      if (parts.empty() || parts.back() != needs[n].part) parts.push_back(needs[n].part);
    MicromapPackData data;
    std::string why;
    bool spoiled = false;
    if (!read_micromap_part_tables(store.packs[pack],
                                   std::span<const u32>(parts.data(), parts.size()), data, &why,
                                   &spoiled)) {
      refuse(pack, why, spoiled);
      continue;
    }
    // A pack of the older layout was whole in memory a moment ago.
    if (store.packs[pack].layout == k_micromap_layout_whole)
      report.held_bytes = std::max(report.held_bytes, kept + store.packs[pack].file_bytes);
    kept += data.held_bytes();
    entry_bytes +=
        data.states_bytes() + u64{data.triangles.size()} * gfx::k_micromap_triangle_bytes;
    u32 place = 0;
    for (u32 i = begin; i < n; ++i) {
      if (i != begin && needs[i].part != needs[i - 1].part) ++place;
      out.source[needs[i].want] = static_cast<u32>(out.packs.size());
      out.part[needs[i].want] = place;
    }
    pack_of.push_back(pack);
    out.packs.push_back(std::move(data));
  }
  // Only when the sum could be over is it worth counting each entry once.
  if (budget != 0 && index_bytes + entry_bytes > budget) {
    HashSet<u64> seen;
    u64 distinct = 0;
    for (const MicromapPackData& data : out.packs)
      for (u32 e = 0; e < data.triangles.size(); ++e)
        if (seen.insert(data.hashes[e]).second)
          distinct +=
              gfx::micromap_entry_bytes(data.triangles[e].level) + gfx::k_micromap_triangle_bytes;
    if (index_bytes + distinct > budget) {
      u64 held = 0;
      for (const MicromapPackData& data : out.packs) {
        report.read_bytes += data.read_bytes;
        held += data.held_bytes();
      }
      report.held_bytes = std::max(report.held_bytes, held);
      ++report.caps_from_tables;
      out.packs.clear();
      out.source.assign(want_count, k_micromap_not_stored);
      out.over_budget = true;
      return;
    }
  }

  u64 held = 0;
  for (u32 s = 0; s < out.packs.size(); ++s) {
    MicromapPackData& data = out.packs[s];
    std::string why;
    bool spoiled = false;
    if (!read_micromap_part_states(store.packs[pack_of[s]], data, &why, &spoiled)) {
      // Its place stays, holding nothing, and nothing names it: its parts are baked.
      refuse(pack_of[s], why, spoiled);
      for (u32& source : out.source)
        if (source == s) source = k_micromap_not_stored;
      continue;
    }
    report.read_bytes += data.read_bytes;
    ++report.packs_read;
    held += data.held_bytes();
  }
  report.held_bytes = std::max(report.held_bytes, held);
}

void plan_micromap_merge(const MicromapStore& store, Vector<u32>& out) {
  out.clear();
  Vector<u32> live;
  for (u32 p = 0; p < store.packs.size(); ++p)
    if (store.superseded[p] == 0 && store.refused[p] == 0) live.push_back(p);
  if (live.size() <= k_micromap_packs_max) return;
  std::sort(live.begin(), live.end(), [&](u32 a, u32 b) {
    const MicromapPackIndex& x = store.packs[a];
    const MicromapPackIndex& y = store.packs[b];
    return x.file_bytes != y.file_bytes ? x.file_bytes < y.file_bytes : x.path < y.path;
  });
  u64 bytes = 0;
  for (const u32 p : live) {
    bytes += store.packs[p].file_bytes;
    if (bytes > k_micromap_merge_bytes) break;
    out.push_back(p);
  }
  if (out.size() < k_micromap_merge_least) out.clear();
  // In the store's order, so that two processes that take the same packs write the same file.
  std::sort(out.begin(), out.end());
}

bool merge_micromap_packs(std::string_view ddc_root, const MicromapStore& store,
                          std::span<const u32> packs, MicromapMergeReport& out) {
  out = MicromapMergeReport{};
  Vector<MicromapPackData> held;
  held.reserve(static_cast<u32>(packs.size()));
  for (const u32 p : packs) {
    MicromapPackData data;
    std::string why;
    if (!read_micromap_pack(store.packs[p], data, &why)) {
      // Passed over: it stays as it is, for the load that asks for one of its parts to refuse.
      if (out.error.empty()) out.error = store.packs[p].path + ": " + why;
      continue;
    }
    held.push_back(std::move(data));
  }
  if (held.size() < 2) {
    if (out.error.empty()) out.error = "fewer than two packs to merge";
    return false;
  }
  const u32 taken_packs = held.size();
  // Every distinct part of theirs, the first pack's that holds it. Parts another pack of the store
  // holds are taken too: the merged pack then has more parts than any it took, comes before them
  // in the store's order, and supersedes every one of them.
  Vector<MicromapPackView> sources;
  Vector<MicromapRun> runs;
  Vector<MicromapPackPart> parts;
  HashSet<u64> taken;
  for (u32 s = 0; s < held.size(); ++s) {
    sources.push_back(held[s].view());
    for (u32 i = 0; i < held[s].parts.size(); ++i) {
      const MicromapPackPart& part = held[s].parts[i];
      if (!taken.insert(part.key).second) continue;
      parts.push_back(part);
      runs.push_back(MicromapRun{s, held[s].first_triangle[i], part.triangle_count, nullptr});
    }
  }
  MicromapPackData merged;
  if (!compact_micromaps(std::span<const MicromapPackView>(sources.data(), sources.size()),
                         std::span<const MicromapRun>(runs.data(), runs.size()), merged)) {
    out.error = "a part's run reaches past its pack's indices";
    return false;
  }
  sources.clear();
  held.clear();
  held.shrink_to_fit();
  merged.parts = std::move(parts);
  // A part's content is its triangles' answers whatever pack they are in, so each must come out
  // the words it went in with.
  {
    Vector<u64> hashes;
    Vector<MicromapPackPart> described;
    describe_pack(merged.view(), hashes, described);
    for (u32 p = 0; p < described.size(); ++p) {
      if (described[p].content != merged.parts[p].content) {
        out.error = "a merged part's content is not its source's";
        return false;
      }
    }
  }
  out.path = micromap_pack_path(
      ddc_root, store.generation,
      std::span<const MicromapPackPart>(merged.parts.data(), merged.parts.size()));
  if (!write_micromap_pack(out.path, store.generation, merged.view(), &out.error)) return false;
  out.packs = taken_packs;
  io::FileInfo info;
  if (io::stat_file(out.path, info) == io::Status::Ok) out.bytes = info.size;
  return true;
}

// ---- the folder ---------------------------------------------------------------------------------

void touch_micromap_generation(std::string_view ddc_root, u64 generation) {
  const std::string dir = micromap_generation_dir(ddc_root, generation);
  if (io::make_directories(dir) != io::Status::Ok) return;
  // The time as text, so the file's own time moves even where a write of the same bytes would not.
  (void)io::overwrite_file(io::join_path(dir, "used"), std::to_string(time::wall_unix_ms()));
}

void prune_micromap_store(std::string_view ddc_root, u64 generation,
                          std::span<const std::string> damaged, i64 now_unix_ms,
                          MicromapPruneReport& out) {
  out = MicromapPruneReport{};
  const std::string root = io::join_path(ddc_root, "micromaps");
  const std::string current = hex16(generation);
  // A temporary file a minute old: a younger one may be another process's store under way.
  auto stale = [&](const std::string& path) {
    io::FileInfo info;
    return io::stat_file(path, info) == io::Status::Ok &&
           now_unix_ms - info.modified_unix_ms >= k_micromap_temp_age_ms;
  };
  // A generation's temporary files that are stale (the current one's, and the kept other's).
  auto sweep = [&](const std::string& dir) {
    Vector<io::DirEntry> files;
    if (io::list_directory(dir, files) != io::Status::Ok) return;
    for (const io::DirEntry& e : files) {
      if (e.is_directory || !ends_with(e.name, ".tmp")) continue;
      const std::string path = io::join_path(dir, e.name);
      if (stale(path) && io::remove_file(path) == io::Status::Ok) ++out.swept;
    }
  };
  // The current generation: packs a read refused, and temporary files a minute old.
  for (const std::string& path : damaged)
    if (io::remove_file(path) == io::Status::Ok) ++out.packs;
  sweep(io::join_path(root, current));
  // The root: R207's whole-scene files and their temporaries, and the generations past the kept.
  Vector<io::DirEntry> entries;
  if (io::list_directory(root, entries) != io::Status::Ok) return;
  struct Other {
    std::string name;
    i64 used = 0;
  };
  Vector<Other> others;
  for (const io::DirEntry& e : entries) {
    if (!e.is_directory) {
      // R207's temporaries by the same age rule as any other (R208-L4): a binary of that format
      // may be storing into this root as this runs. Its whole-scene files are of no use here.
      const std::string path = io::join_path(root, e.name);
      if (ends_with(e.name, ".tmp")) {
        if (stale(path) && io::remove_file(path) == io::Status::Ok) ++out.swept;
      } else if (ends_with(e.name, ".omm") && io::remove_file(path) == io::Status::Ok) {
        ++out.packs;
      }
      continue;
    }
    if (!is_hex16(e.name) || e.name == current) continue;
    io::FileInfo info;
    Other o;
    o.name = e.name;
    if (io::stat_file(io::join_path(io::join_path(root, e.name), "used"), info) == io::Status::Ok)
      o.used = info.modified_unix_ms;
    others.push_back(o);
  }
  std::sort(others.begin(), others.end(), [](const Other& a, const Other& b) {
    return a.used != b.used ? a.used > b.used : a.name < b.name;
  });
  // The kept others' dead stores' temporaries (R208-L6), which would otherwise wait for that
  // generation to be current again.
  for (u32 i = 0; i < others.size() && i + 1 < k_micromap_generations_kept; ++i)
    sweep(io::join_path(root, others[i].name));
  for (u32 i = k_micromap_generations_kept - 1; i < others.size(); ++i) {
    // Only what a store writes is removed, file by file; a folder left with anything else in it
    // is left.
    const std::string dir = io::join_path(root, others[i].name);
    Vector<io::DirEntry> files;
    if (io::list_directory(dir, files) != io::Status::Ok) continue;
    bool empty = true;
    for (const io::DirEntry& f : files) {
      const bool ours = !f.is_directory && (is_pack_name(f.name) || ends_with(f.name, ".tmp") ||
                                            f.name == "used");
      if (ours && io::remove_file(io::join_path(dir, f.name)) == io::Status::Ok) {
        if (is_pack_name(f.name)) ++out.packs;
      } else {
        empty = false;
      }
    }
    // Removed only if it is empty now (R208-L1): a file another process put there after the
    // listing, a pack it just renamed in, keeps the folder and the file.
    std::error_code ec;
    if (empty && std::filesystem::remove(path_of(dir), ec) && !ec) ++out.generations;
  }
}

namespace {

// What is at `path` itself: a link is a link, never what it leads to (MSVC's library has a type of
// its own for a junction, which is not `directory` either).
std::filesystem::file_type type_at(const std::string& path) {
  std::error_code ec;
  return std::filesystem::symlink_status(path_of(path), ec).type();
}

// One generation's folder, by the store's own mark (R432).
void remove_superseded_of(std::string_view ddc_root, const std::string& name, bool dry_run,
                          MicromapSupersededReport& out) {
  u64 generation = 0;  // `name` is `is_hex16`
  for (const char c : name)
    generation = (generation << 4) | static_cast<u64>(c <= '9' ? c - '0' : c - 'a' + 10);
  MicromapStore store;
  MicromapCacheReport listed;
  Vector<std::string> damaged;  // a load's to remove, never this command's
  // Listed here first, because the store's own listing says nothing of a folder it cannot list.
  const std::string dir = micromap_generation_dir(ddc_root, generation);
  Vector<io::DirEntry> entries;
  const io::Status status = io::list_directory(dir, entries);
  if (status != io::Status::Ok) {
    out.left.push_back(
        MicromapPackNote{name, 0, std::string("it did not list: ") + io::status_name(status)});
    return;
  }
  open_micromap_store(ddc_root, generation, store, listed, damaged);
  auto leave = [&](const std::string& path, u64 bytes, const std::string& why) {
    out.left.push_back(MicromapPackNote{name + "/" + std::string(io::file_name(path)), bytes, why});
  };
  auto linked = [](const std::string& path) {
    return type_at(path) == std::filesystem::file_type::symlink;
  };

  // The packs the listing refused, each by its own reason: they are in no list of the store's.
  if (listed.packs_refused > 0) {
    for (const io::DirEntry& e : entries) {
      if (e.is_directory || !is_pack_name(e.name)) continue;
      const std::string path = io::join_path(dir, e.name);
      bool in_store = false;
      for (const MicromapPackIndex& pack : store.packs)
        in_store = in_store || pack.path == path;
      if (in_store) continue;
      MicromapPackIndex index;
      const bool reads = read_micromap_pack_index(path, generation, index);
      leave(path, index.file_bytes,
            reads ? "it did not read when the folder was listed" : index.refused);
    }
  }

  const u32 count = static_cast<u32>(store.packs.size());
  // Per pack that holds a superseded pack's part: read whole, once. One that is a link is not: the
  // bytes it leads to are not under this root, and are no reason to remove the ones that are.
  enum : u8 { k_not_asked, k_sound, k_spoiled };
  Vector<u8> holders(count, u8{k_not_asked});
  auto holds = [&](u32 p) {
    if (holders[p] == k_not_asked) {
      MicromapPackData whole;
      std::string why;
      bool sound = false;
      if (linked(store.packs[p].path))
        why = "a link: its bytes are not under this root";
      else
        sound = read_micromap_pack(store.packs[p], whole, &why);
      holders[p] = sound ? k_sound : k_spoiled;
      if (!sound) leave(store.packs[p].path, store.packs[p].file_bytes, why);
    }
    return holders[p] == k_sound;
  };
  for (u32 p = 0; p < count; ++p) {
    if (store.superseded[p] == 0) continue;
    const MicromapPackIndex& pack = store.packs[p];
    if (linked(pack.path)) {
      leave(pack.path, pack.file_bytes,
            "superseded, but a link: its bytes are not under this root");
      continue;
    }
    bool held = true;
    for (u32 i = 0; i < pack.parts.size() && held; ++i) {
      const u64* at = store.parts.find_value(pack.parts[i].key);
      held = at != nullptr && holds(static_cast<u32>(*at >> 32));
    }
    if (!held) {
      leave(pack.path, pack.file_bytes,
            "superseded, but a pack holding its parts does not read or is a link");
      continue;
    }
    if (!dry_run) {
      const io::Status removed = io::remove_file(pack.path);
      if (removed != io::Status::Ok) {
        // One that is gone was another process's to remove; anything else is a file in use.
        if (removed != io::Status::NotFound) ++out.failed;
        leave(pack.path, pack.file_bytes,
              std::string("superseded, but not removed: ") + io::status_name(removed));
        continue;
      }
    }
    out.removed.push_back(
        MicromapPackNote{name + "/" + std::string(io::file_name(pack.path)), pack.file_bytes, {}});
    out.bytes += pack.file_bytes;
  }
  for (u32 p = 0; p < count; ++p)
    if (store.superseded[p] == 0 && holders[p] != k_spoiled) ++out.kept;
  ++out.generations;
}

}  // namespace

bool remove_superseded_micromaps(std::string_view ddc_root, bool dry_run,
                                 MicromapSupersededReport& out, std::string* error) {
  out = MicromapSupersededReport{};
  auto fail = [&](const std::string& why) {
    if (error != nullptr) *error = why;
    return false;
  };
  std::error_code ec;
  if (!std::filesystem::is_directory(path_of(ddc_root), ec))
    return fail(std::string(ddc_root) + " is not a directory");
  const std::string root = io::join_path(ddc_root, "micromaps");
  // Nothing outside the root it was given: neither the store's folder nor a generation's is
  // followed through a link.
  const std::filesystem::file_type type = type_at(root);
  if (type == std::filesystem::file_type::not_found) return true;
  if (type != std::filesystem::file_type::directory)
    return fail(root + " is a link or not a directory: name the root that holds the store itself");
  Vector<io::DirEntry> entries;
  const io::Status listed = io::list_directory(root, entries);
  if (listed != io::Status::Ok)
    return fail("cannot list " + root + ": " + io::status_name(listed));
  for (const io::DirEntry& e : entries) {
    if (!e.is_directory || !is_hex16(e.name)) continue;
    if (type_at(io::join_path(root, e.name)) != std::filesystem::file_type::directory) {
      out.left.push_back(MicromapPackNote{e.name, 0, "a link: its packs are not under this root"});
      continue;
    }
    remove_superseded_of(ddc_root, e.name, dry_run, out);
  }
  return true;
}

}  // namespace engine::renderer
