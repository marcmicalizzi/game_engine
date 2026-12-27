// The written kits' shared parts (kit_gltf.h): moved out of static_kit_commands.cpp when a second
// kit wanted the same writer (roadmap W433). What a kit does not ask for (a normal or a surface
// picture) leaves no mark in its files.
#include "kit_gltf.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>

#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

namespace engine::content::kit {

namespace {

u8 byte(f64 v) { return static_cast<u8>(clamp01(v) * 255.0 + 0.5); }

void append(std::string& bin, const void* data, usize bytes) {
  bin.append(static_cast<const char*>(data), bytes);
  while (bin.size() % 4 != 0)
    bin.push_back('\0');
}

JsonValue numbers(std::initializer_list<f64> values) {
  JsonValue a = JsonValue::array();
  for (const f64 v : values)
    a.push_back(JsonValue(v));
  return a;
}

}  // namespace

f64 noise2(f64 u, f64 v, u32 period, u32 seed) {
  const f64 x = u * static_cast<f64>(period);
  const f64 y = v * static_cast<f64>(period);
  const f64 fx = std::floor(x);
  const f64 fy = std::floor(y);
  const u32 x0 = static_cast<u32>(static_cast<i64>(fx) % static_cast<i64>(period));
  const u32 y0 = static_cast<u32>(static_cast<i64>(fy) % static_cast<i64>(period));
  const u32 x1 = (x0 + 1) % period;
  const u32 y1 = (y0 + 1) % period;
  const f64 tx = smooth(x - fx);
  const f64 ty = smooth(y - fy);
  const f64 a = unit_hash(x0, y0, seed) + (unit_hash(x1, y0, seed) - unit_hash(x0, y0, seed)) * tx;
  const f64 b = unit_hash(x0, y1, seed) + (unit_hash(x1, y1, seed) - unit_hash(x0, y1, seed)) * tx;
  return a + (b - a) * ty;
}

void Image::resize(u32 w, u32 h) {
  width = w;
  height = h;
  rgba.assign(static_cast<usize>(w) * h * 4, 0);
}

void Image::put(u32 x, u32 y, f64 r, f64 g, f64 b, f64 a) {
  u8* p = rgba.data() + (static_cast<usize>(y) * width + x) * 4;
  p[0] = byte(r);
  p[1] = byte(g);
  p[2] = byte(b);
  p[3] = byte(a);
}

u32 Primitive::vertex(V3 p, V3 n, f64 u, f64 v) {
  const u32 index = static_cast<u32>(positions.size() / 3);
  positions.push_back(static_cast<f32>(p.x));
  positions.push_back(static_cast<f32>(p.y));
  positions.push_back(static_cast<f32>(p.z));
  const V3 m = unit(n);
  normals.push_back(static_cast<f32>(m.x));
  normals.push_back(static_cast<f32>(m.y));
  normals.push_back(static_cast<f32>(m.z));
  uvs.push_back(static_cast<f32>(u));
  uvs.push_back(static_cast<f32>(v));
  return index;
}

V3 Primitive::at(u32 i) const {
  return V3{static_cast<f64>(positions[i * 3]), static_cast<f64>(positions[i * 3 + 1]),
            static_cast<f64>(positions[i * 3 + 2])};
}

void Primitive::triangle(u32 a, u32 b, u32 c) {
  indices.push_back(a);
  indices.push_back(b);
  indices.push_back(c);
}

void Primitive::quad(u32 a, u32 b, u32 c, u32 d, V3 facing) {
  const V3 pa = at(a);
  const V3 pb = at(b);
  const V3 pc = at(c);
  if (dot(cross(pb - pa, pc - pa), facing) >= 0.0) {
    triangle(a, b, c);
    triangle(a, c, d);
  } else {
    triangle(a, c, b);
    triangle(a, d, c);
  }
}

u32 Mesh::triangles() const {
  u32 t = 0;
  for (const Primitive& p : primitives)
    t += p.triangles();
  return t;
}

bool write_mesh(const std::string& dir, const std::string& stem, const char* command,
                const Mesh& mesh, std::string& error, u64* hash) {
  std::string bin;
  JsonValue views = JsonValue::array();
  JsonValue accessors = JsonValue::array();
  auto add_view = [&](const void* data, usize bytes, u64 target) {
    JsonValue view = JsonValue::object();
    view.set("buffer", JsonValue(u64{0}));
    view.set("byteOffset", JsonValue(static_cast<u64>(bin.size())));
    view.set("byteLength", JsonValue(static_cast<u64>(bytes)));
    view.set("target", JsonValue(target));
    append(bin, data, bytes);
    views.push_back(std::move(view));
    return static_cast<u64>(views.size() - 1);
  };
  auto add_accessor = [&](u64 view, u64 component, u64 count, const char* type) {
    JsonValue a = JsonValue::object();
    a.set("bufferView", JsonValue(view));
    a.set("componentType", JsonValue(component));
    a.set("count", JsonValue(count));
    a.set("type", JsonValue(type));
    accessors.push_back(std::move(a));
    return static_cast<u64>(accessors.size() - 1);
  };
  JsonValue primitives = JsonValue::array();
  for (const Primitive& p : mesh.primitives) {
    const u64 count = p.positions.size() / 3;
    const u64 pos = add_accessor(add_view(p.positions.data(), p.positions.size() * 4, 34962), 5126,
                                 count, "VEC3");
    f32 lo[3] = {p.positions[0], p.positions[1], p.positions[2]};
    f32 hi[3] = {lo[0], lo[1], lo[2]};
    for (usize i = 0; i < p.positions.size(); ++i) {
      lo[i % 3] = p.positions[i] < lo[i % 3] ? p.positions[i] : lo[i % 3];
      hi[i % 3] = p.positions[i] > hi[i % 3] ? p.positions[i] : hi[i % 3];
    }
    accessors[static_cast<usize>(pos)].set(
        "min",
        numbers({static_cast<f64>(lo[0]), static_cast<f64>(lo[1]), static_cast<f64>(lo[2])}));
    accessors[static_cast<usize>(pos)].set(
        "max",
        numbers({static_cast<f64>(hi[0]), static_cast<f64>(hi[1]), static_cast<f64>(hi[2])}));
    const u64 nrm =
        add_accessor(add_view(p.normals.data(), p.normals.size() * 4, 34962), 5126, count, "VEC3");
    const u64 uv =
        add_accessor(add_view(p.uvs.data(), p.uvs.size() * 4, 34962), 5126, count, "VEC2");
    const u64 idx = add_accessor(add_view(p.indices.data(), p.indices.size() * 4, 34963), 5125,
                                 p.indices.size(), "SCALAR");
    JsonValue attributes = JsonValue::object();
    attributes.set("POSITION", JsonValue(pos));
    attributes.set("NORMAL", JsonValue(nrm));
    attributes.set("TEXCOORD_0", JsonValue(uv));
    JsonValue prim = JsonValue::object();
    prim.set("attributes", std::move(attributes));
    prim.set("indices", JsonValue(idx));
    prim.set("material", JsonValue(static_cast<u64>(p.material)));
    primitives.push_back(std::move(prim));
  }
  JsonValue materials = JsonValue::array();
  JsonValue images = JsonValue::array();
  JsonValue textures = JsonValue::array();
  auto add_texture = [&](const std::string& uri, bool clamp) {
    JsonValue image = JsonValue::object();
    image.set("uri", JsonValue(uri));
    images.push_back(std::move(image));
    JsonValue texture = JsonValue::object();
    texture.set("source", JsonValue(static_cast<u64>(images.size() - 1)));
    texture.set("sampler", JsonValue(static_cast<u64>(clamp ? 1 : 0)));
    textures.push_back(std::move(texture));
    return static_cast<u64>(textures.size() - 1);
  };
  auto reference = [](u64 index) {
    JsonValue info = JsonValue::object();
    info.set("index", JsonValue(index));
    return info;
  };
  // Two materials of a file that name one normal or surface picture share its texture.
  std::vector<std::pair<std::string, u64>> named;
  auto shared_texture = [&](const std::string& uri, bool clamp) {
    for (const auto& [name, index] : named)
      if (name == uri) return index;
    const u64 made = add_texture(uri, clamp);
    named.emplace_back(uri, made);
    return made;
  };
  for (const Material& m : mesh.materials) {
    JsonValue pbr = JsonValue::object();
    pbr.set("baseColorFactor", numbers({m.color[0], m.color[1], m.color[2], m.color[3]}));
    pbr.set("metallicFactor", JsonValue(0.0));
    pbr.set("roughnessFactor", JsonValue(m.roughness));
    if (!m.image.empty()) pbr.set("baseColorTexture", reference(add_texture(m.image, m.clamp)));
    const u64 surface = m.surface.empty() ? 0 : shared_texture(m.surface, m.clamp);
    if (!m.surface.empty()) pbr.set("metallicRoughnessTexture", reference(surface));
    JsonValue material = JsonValue::object();
    material.set("name", JsonValue(m.name));
    material.set("pbrMetallicRoughness", std::move(pbr));
    if (!m.normal.empty())
      material.set("normalTexture", reference(shared_texture(m.normal, m.clamp)));
    if (!m.surface.empty()) material.set("occlusionTexture", reference(surface));
    if (m.masked) {
      material.set("alphaMode", JsonValue("MASK"));
      material.set("alphaCutoff", JsonValue(0.5));
      material.set("doubleSided", JsonValue(true));
    }
    materials.push_back(std::move(material));
  }
  // 0: repeat, for a surface; 1: clamped, for a card.
  JsonValue samplers = JsonValue::array();
  for (const u64 wrap : {u64{10497}, u64{33071}}) {
    JsonValue s = JsonValue::object();
    s.set("magFilter", JsonValue(u64{9729}));
    s.set("minFilter", JsonValue(u64{9987}));
    s.set("wrapS", JsonValue(wrap));
    s.set("wrapT", JsonValue(wrap));
    samplers.push_back(std::move(s));
  }
  JsonValue gltf = JsonValue::object();
  JsonValue asset = JsonValue::object();
  asset.set("version", JsonValue("2.0"));
  asset.set("generator", JsonValue(std::string("engine-content ") + command));
  gltf.set("asset", std::move(asset));
  gltf.set("scene", JsonValue(u64{0}));
  JsonValue scene = JsonValue::object();
  JsonValue roots = JsonValue::array();
  roots.push_back(JsonValue(u64{0}));
  scene.set("nodes", std::move(roots));
  JsonValue scenes = JsonValue::array();
  scenes.push_back(std::move(scene));
  gltf.set("scenes", std::move(scenes));
  JsonValue node = JsonValue::object();
  node.set("name", JsonValue(stem));
  node.set("mesh", JsonValue(u64{0}));
  JsonValue nodes = JsonValue::array();
  nodes.push_back(std::move(node));
  gltf.set("nodes", std::move(nodes));
  JsonValue m = JsonValue::object();
  m.set("name", JsonValue(stem));
  m.set("primitives", std::move(primitives));
  JsonValue meshes = JsonValue::array();
  meshes.push_back(std::move(m));
  gltf.set("meshes", std::move(meshes));
  gltf.set("materials", std::move(materials));
  if (images.size() > 0) {
    gltf.set("images", std::move(images));
    gltf.set("textures", std::move(textures));
    gltf.set("samplers", std::move(samplers));
  }
  gltf.set("accessors", std::move(accessors));
  gltf.set("bufferViews", std::move(views));
  JsonValue buffer = JsonValue::object();
  buffer.set("byteLength", JsonValue(static_cast<u64>(bin.size())));
  buffer.set("uri", JsonValue(stem + ".bin"));
  JsonValue buffers = JsonValue::array();
  buffers.push_back(std::move(buffer));
  gltf.set("buffers", std::move(buffers));
  const std::string text = write_json(gltf) + "\n";
  if (hash != nullptr) {
    *hash = hash_bytes(bin.data(), bin.size(), *hash);
    *hash = hash_bytes(text.data(), text.size(), *hash);
  }
  if (io::write_file(io::join_path(dir, stem + ".bin"), bin) != io::Status::Ok) {
    error = "cannot write " + io::join_path(dir, stem + ".bin");
    return false;
  }
  if (io::write_file(io::join_path(dir, stem + ".gltf"), text) != io::Status::Ok) {
    error = "cannot write " + io::join_path(dir, stem + ".gltf");
    return false;
  }
  return true;
}

bool write_image(const std::string& dir, const char* name, const Image& picture,
                 std::string& error) {
  const std::string path = io::join_path(dir, name);
  if (image::write_png(path, picture.width, picture.height, 4,
                       std::span<const u8>(picture.rgba.data(), picture.rgba.size())) !=
      io::Status::Ok) {
    error = "cannot write " + path;
    return false;
  }
  return true;
}

}  // namespace engine::content::kit
