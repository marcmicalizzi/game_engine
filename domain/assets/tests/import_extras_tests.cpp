// What G2 reads beyond the metallic-roughness core (docs/subsystems/assets.md, "Tangents, a second
// UV set and vertex colours", "Material extensions", "Lights and cameras", "The influences"):
// small glTF files written here, as data URIs, so every number the assertions name is in this file.
#include <core/log/log.h>
#include <domain/assets/gltf.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::assets;

namespace {

std::string base64(const std::vector<u8>& bytes) {
  static const char k_alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (usize i = 0; i < bytes.size(); i += 3) {
    const u32 b0 = bytes[i];
    const u32 b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
    const u32 b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
    const u32 triple = (b0 << 16) | (b1 << 8) | b2;
    out += k_alphabet[(triple >> 18) & 63];
    out += k_alphabet[(triple >> 12) & 63];
    out += i + 1 < bytes.size() ? k_alphabet[(triple >> 6) & 63] : '=';
    out += i + 2 < bytes.size() ? k_alphabet[triple & 63] : '=';
  }
  return out;
}

template <class T>
void append(std::vector<u8>& out, const T* values, usize count) {
  const usize at = out.size();
  out.resize(at + sizeof(T) * count);
  std::memcpy(out.data() + at, values, sizeof(T) * count);
}

std::string buffer_json(const std::vector<u8>& buffer) {
  return "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64," + base64(buffer) +
         "\",\"byteLength\":" + std::to_string(buffer.size()) + "}]";
}

bool load(const std::string& json, MeshData& mesh, std::string& error) {
  return load_gltf_memory(
      std::span<const u8>(reinterpret_cast<const u8*>(json.data()), json.size()), "", mesh, &error);
}

bool near(f32 a, f32 b, f32 eps = 1e-5f) { return std::fabs(a - b) <= eps; }

// A quad drawn twice: primitive 0 with NORMAL, TEXCOORD_0, TANGENT, TEXCOORD_1 and COLOR_0, under a
// node that mirrors x (scale -2) and moves it; primitive 1 the same quad with none of the three.
// `extras` false writes the same file without the three attributes on primitive 0.
std::string quad_with_extras(bool extras) {
  const f32 positions[12] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const f32 uvs[8] = {0, 1, 1, 1, 1, 0, 0, 0};
  // v3's tangent has no length: it imports as "none".
  const f32 tangents[16] = {1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 0, -1, 0, 0, 0, 1};
  const f32 uvs1[8] = {0.25f, 0.5f, 0.75f, 0.5f, 0.75f, 0.0f, 0.25f, 0.0f};
  const f32 colors[16] = {1, 0, 0, 1, 0, 1, 0, 0.5f, 0, 0, 1, 1, 1, 1, 1, 1};
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  std::vector<u8> buffer;
  append(buffer, positions, 12);  // 0
  append(buffer, normals, 12);    // 48
  append(buffer, uvs, 8);         // 96
  append(buffer, tangents, 16);   // 128
  append(buffer, uvs1, 8);        // 192
  append(buffer, colors, 16);     // 224
  append(buffer, indices, 6);     // 288
  buffer.resize(304, 0);
  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],";
  json += "\"nodes\":[{\"mesh\":0,\"scale\":[-2,1,1],\"translation\":[5,0,0]}],";
  json +=
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2";
  if (extras) json += ",\"TANGENT\":3,\"TEXCOORD_1\":4,\"COLOR_0\":5";
  json += "},\"indices\":6},";
  json += "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":6}]}],";
  json +=
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[0,0,0],"
      "\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":4,\"type\":\"VEC4\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":5,\"componentType\":5126,\"count\":4,\"type\":\"VEC4\"},"
      "{\"bufferView\":6,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],";
  json +=
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":64},"
      "{\"buffer\":0,\"byteOffset\":192,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":224,\"byteLength\":64},"
      "{\"buffer\":0,\"byteOffset\":288,\"byteLength\":12}],";
  json += buffer_json(buffer) + "}";
  return json;
}

geometry::ClusterFileData container_of(const MeshData& mesh) {
  geometry::ClusterFileData data;
  std::string error;
  const bool built =
      geometry::build_cluster_lod(mesh.positions, mesh.indices, geometry::ClusterLodOptions{},
                                  data.mesh, &error, attribute_source(mesh));
  REQUIRE_MESSAGE(built, error);
  data.materials.push_back(geometry::ClusterFileMaterial{});
  data.cluster_material.assign(data.mesh.mesh.clusters.size(), 0u);
  write_import_sections(mesh, data);
  return data;
}

}  // namespace

TEST_CASE("gltf G2: tangents, a second UV set and colours, through a mirroring node") {
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(quad_with_extras(true), mesh, error), error);
  REQUIRE(mesh.positions.size() == 8);
  REQUIRE(mesh.tangents.size() == 8);
  REQUIRE(mesh.uvs1.size() == 8);
  REQUIRE(mesh.colors.size() == 8);
  // A tangent goes through the linear part (x scaled by -2, then normalized), and the mirror turns
  // the handedness over: (1,0,0,+1) is (-1,0,0,-1), (0,1,0,-1) is (0,1,0,+1).
  CHECK(near(mesh.tangents[0].x, -1.0f));
  CHECK(near(mesh.tangents[0].y, 0.0f));
  CHECK(mesh.tangents[0].w == -1.0f);
  CHECK(near(mesh.tangents[2].y, 1.0f));
  CHECK(mesh.tangents[2].w == 1.0f);
  // No length: none, which is w = 0.
  CHECK(mesh.tangents[3].w == 0.0f);
  CHECK(mesh.uvs1[1].x == 0.75f);
  CHECK(mesh.uvs1[1].y == 0.5f);
  CHECK(mesh.colors[1].y == 1.0f);
  CHECK(mesh.colors[1].w == 0.5f);
  // The second primitive carries none of them: the "none" values, so the streams stay parallel.
  for (u32 v = 4; v < 8; ++v) {
    CHECK(mesh.tangents[v].w == 0.0f);
    CHECK(mesh.uvs1[v].x == 0.0f);
    CHECK(mesh.colors[v].x == 1.0f);
    CHECK(mesh.colors[v].w == 1.0f);
  }

  // Into a container: one record per cluster vertex, each its source vertex's, and back unchanged.
  geometry::ClusterFileData data = container_of(mesh);
  const geometry::ClusterMesh& built = data.mesh.mesh;
  REQUIRE(built.extra.size() == built.vertices.size());
  for (u32 v = 0; v < built.vertices.size(); ++v) {
    const u32 source = built.vertex_source[v];
    CHECK(built.extra[v].tangent == geometry::encode_tangent(mesh.tangents[source]));
    CHECK(built.extra[v].uv1 == geometry::encode_half2(mesh.uvs1[source]));
    CHECK(built.extra[v].color == geometry::encode_color_rgba8(mesh.colors[source]));
  }
  const test::TempDir tmp("assets_g2_extras");
  const std::string path = tmp.file("quad.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(path, data, &error), error);
  geometry::ClusterFileData read;
  REQUIRE_MESSAGE(geometry::read_cluster_file(path, read, &error), error);
  REQUIRE(read.mesh.mesh.extra.size() == built.extra.size());
  for (u32 v = 0; v < built.extra.size(); ++v) {
    CHECK(read.mesh.mesh.extra[v].tangent == built.extra[v].tangent);
    CHECK(read.mesh.mesh.extra[v].uv1 == built.extra[v].uv1);
    CHECK(read.mesh.mesh.extra[v].color == built.extra[v].color);
  }
  const Vec4 back = geometry::decode_tangent(read.mesh.mesh.extra[0].tangent);
  CHECK(back.w != 0.0f);
}

TEST_CASE("gltf G2: a file without the new attributes builds the container it built before") {
  MeshData with;
  MeshData without;
  std::string error;
  REQUIRE_MESSAGE(load(quad_with_extras(true), with, error), error);
  REQUIRE_MESSAGE(load(quad_with_extras(false), without, error), error);
  CHECK(without.tangents.empty());
  CHECK(without.uvs1.empty());
  CHECK(without.colors.empty());
  CHECK(without.lights.empty());
  CHECK(without.cameras.empty());
  const geometry::ClusterFileData plain = container_of(without);
  CHECK(plain.mesh.mesh.extra.empty());
  CHECK(plain.material_uv1.empty());
  // The same mesh with the three streams taken away builds exactly the plain one's bytes: the
  // streams add a section and change nothing else.
  with.tangents.clear();
  with.uvs1.clear();
  with.colors.clear();
  CHECK(geometry::cluster_file_hash(container_of(with)) == geometry::cluster_file_hash(plain));
}

TEST_CASE("gltf G2: a mirrored seam's two sides stay two vertices in the weld") {
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(quad_with_extras(true), mesh, error), error);
  // Make primitive 1 a copy of primitive 0 in everything but v0's handedness: the weld merges the
  // three identical vertices and keeps v0 and its mirrored twin apart.
  for (u32 v = 0; v < 4; ++v) {
    mesh.tangents[4 + v] = mesh.tangents[v];
    mesh.uvs1[4 + v] = mesh.uvs1[v];
    mesh.colors[4 + v] = mesh.colors[v];
  }
  mesh.tangents[4].w = -mesh.tangents[4].w;
  CHECK(weld_vertices(mesh) == 5);
  CHECK(mesh.tangents.size() == 5);
  CHECK(mesh.uvs1.size() == 5);
  CHECK(mesh.colors.size() == 5);
}

TEST_CASE("gltf G2: tangent and colour packing") {
  // +z right-handed is the one unit tangent whose octahedral word is zero, "none": it is written
  // two steps off zero and still decodes to +z.
  const u32 z = geometry::encode_tangent(Vec4{0.0f, 0.0f, 1.0f, 1.0f});
  CHECK(z != 0u);
  const Vec4 back = geometry::decode_tangent(z);
  CHECK(near(back.z, 1.0f, 1e-4f));
  CHECK(back.w == 1.0f);
  CHECK(geometry::encode_tangent(Vec4{0.0f, 0.0f, 0.0f, 1.0f}) == 0u);
  CHECK(geometry::decode_tangent(0u).w == 0.0f);
  const Vec4 left =
      geometry::decode_tangent(geometry::encode_tangent(Vec4{0.6f, 0.0f, 0.8f, -1.0f}));
  CHECK(near(left.x, 0.6f, 1e-4f));
  CHECK(near(left.z, 0.8f, 1e-4f));
  CHECK(left.w == -1.0f);
  CHECK(geometry::encode_color_rgba8(Vec4{1.0f, 1.0f, 1.0f, 1.0f}) ==
        geometry::k_vertex_color_white);
  CHECK(geometry::encode_color_rgba8(Vec4{1.0f, 0.0f, 0.5f, 2.0f}) == 0xff80'00ffu);
}

// One triangle, a spot light on a node turned a quarter about x, a camera on a scaled node, and a
// material stating every extension G2 reads.
std::string lit_triangle() {
  const f32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  std::vector<u8> buffer;
  append(buffer, positions, 9);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"KHR_lights_punctual\","
      "\"KHR_materials_emissive_strength\",\"KHR_materials_ior\",\"KHR_materials_clearcoat\","
      "\"KHR_materials_transmission\",\"KHR_materials_volume\",\"KHR_materials_specular\","
      "\"KHR_materials_sheen\"],";
  json +=
      "\"extensions\":{\"KHR_lights_punctual\":{\"lights\":[{\"type\":\"spot\",\"name\":\"lamp\","
      "\"color\":[1,0.5,0.25],\"intensity\":40,\"range\":10,\"spot\":{\"innerConeAngle\":0.2,"
      "\"outerConeAngle\":0.6}}]}},";
  json += "\"scene\":0,\"scenes\":[{\"nodes\":[0,1,2]}],";
  json += "\"nodes\":[{\"mesh\":0},";
  json +=
      "{\"translation\":[1,2,3],\"rotation\":[0.70710678,0,0,0.70710678],"
      "\"extensions\":{\"KHR_lights_punctual\":{\"light\":0}}},";
  json += "{\"camera\":0,\"translation\":[0,1,5],\"scale\":[2,2,2]}],";
  json +=
      "\"cameras\":[{\"type\":\"perspective\",\"name\":\"view\",\"perspective\":{\"yfov\":0.8,"
      "\"znear\":0.1}}],";
  json += "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],";
  json +=
      "\"materials\":[{\"emissiveFactor\":[1,0.5,0],\"extensions\":{"
      "\"KHR_materials_emissive_strength\":{\"emissiveStrength\":4},"
      "\"KHR_materials_ior\":{\"ior\":1.4},"
      "\"KHR_materials_clearcoat\":{\"clearcoatFactor\":0.5,\"clearcoatRoughnessFactor\":0.1},"
      "\"KHR_materials_transmission\":{\"transmissionFactor\":0.9},"
      "\"KHR_materials_volume\":{\"thicknessFactor\":0.02},"
      "\"KHR_materials_specular\":{\"specularFactor\":0.7},"
      "\"KHR_materials_sheen\":{\"sheenColorFactor\":[1,1,1]}}}],";
  json +=
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"min\":[0,0,0],\"max\":[1,1,0]}],";
  json += "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],";
  json += buffer_json(buffer) + "}";
  return json;
}

TEST_CASE("gltf G2: lights and cameras at their nodes, and the material extensions") {
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(lit_triangle(), mesh, error), error);
  REQUIRE(mesh.lights.size() == 1);
  const geometry::ClusterFileLight& light = mesh.lights[0];
  CHECK(light.type == geometry::k_light_spot);
  CHECK(light.position == Vec3(1.0f, 2.0f, 3.0f));
  // -z turned a quarter about x points up.
  CHECK(near(light.direction.x, 0.0f));
  CHECK(near(light.direction.y, 1.0f));
  CHECK(near(light.direction.z, 0.0f));
  CHECK(light.intensity == 40.0f);
  CHECK(light.range == 10.0f);
  CHECK(light.inner_cone == 0.2f);
  CHECK(light.outer_cone == 0.6f);
  CHECK(light.color == Vec3(1.0f, 0.5f, 0.25f));
  CHECK(std::string(light.name) == "lamp");
  REQUIRE(mesh.cameras.size() == 1);
  const geometry::ClusterFileCamera& camera = mesh.cameras[0];
  CHECK(camera.type == geometry::k_camera_perspective);
  CHECK(camera.position == Vec3(0.0f, 1.0f, 5.0f));
  // The node's scale is not the camera's rotation.
  CHECK(near(camera.rotation.w, 1.0f));
  CHECK(camera.yfov_or_xmag == 0.8f);
  CHECK(camera.aspect_or_ymag == 0.0f);  // left to the viewport
  CHECK(camera.znear == 0.1f);
  CHECK(camera.zfar == 0.0f);  // infinite
  CHECK(std::string(camera.name) == "view");

  REQUIRE(mesh.materials.size() == 1);
  const Material& m = mesh.materials[0];
  // Emissive strength is drawn: folded into the factor.
  CHECK(m.emissive == Vec3(4.0f, 2.0f, 0.0f));
  CHECK(m.emissive_strength == 4.0f);
  // The rest are read, recorded and not drawn.
  CHECK((m.extensions & k_ext_emissive_strength) != 0);
  // (Every one but the specular, transmission and coat textures, which this file does not name: R234,
  // R235, R469. The transmission and coat factors are drawn, each behind its switch, and recorded as
  // stated.)
  CHECK((m.extensions & k_ext_not_drawn) ==
        (k_ext_not_drawn &
         ~(k_ext_specular_textures | k_ext_transmission_texture | k_ext_clearcoat_textures)));
  CHECK((m.extensions & k_ext_transmission) != 0);
  CHECK((m.extensions & k_ext_clearcoat) != 0);
  CHECK(m.ior == 1.4f);
  CHECK(m.clearcoat == 0.5f);
  CHECK(m.clearcoat_roughness == 0.1f);
  CHECK(m.transmission_factor == 0.9f);
  CHECK(m.thickness == 0.02f);
  CHECK(m.specular == 0.7f);
  CHECK(cluster_file_material(m).emissive == Vec3(4.0f, 2.0f, 0.0f));

  // Sections 51 and 52 round-trip.
  geometry::ClusterFileData data = container_of(mesh);
  const test::TempDir tmp("assets_g2_lights");
  const std::string path = tmp.file("lit.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(path, data, &error), error);
  geometry::ClusterFileData read;
  REQUIRE_MESSAGE(geometry::read_cluster_file(path, read, &error), error);
  REQUIRE(read.lights.size() == 1);
  REQUIRE(read.cameras.size() == 1);
  CHECK(std::memcmp(&read.lights[0], &light, sizeof(light)) == 0);
  CHECK(std::memcmp(&read.cameras[0], &camera, sizeof(camera)) == 0);
}

// A triangle skinned to eight joints: vertex 0 names all eight through JOINTS_0/1 and WEIGHTS_0/1,
// the other two four or fewer.
std::string eight_influences() {
  const f32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  const u8 joints0[12] = {0, 1, 2, 3, 0, 0, 0, 0, 0, 1, 0, 0};
  const u8 joints1[12] = {4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 0};
  const f32 weights0[12] = {0.30f, 0.20f, 0.10f, 0.05f, 1, 0, 0, 0, 0.5f, 0.5f, 0, 0};
  const f32 weights1[12] = {0.15f, 0.10f, 0.05f, 0.05f, 0, 0, 0, 0, 0, 0, 0, 0};
  std::vector<u8> buffer;
  append(buffer, positions, 9);  // 0
  append(buffer, joints0, 12);   // 36
  append(buffer, joints1, 12);   // 48
  append(buffer, weights0, 12);  // 60
  append(buffer, weights1, 12);  // 108
  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0";
  for (int j = 1; j <= 8; ++j)
    json += "," + std::to_string(j);
  json += "]}],\"nodes\":[{\"mesh\":0,\"skin\":0}";
  for (int j = 0; j < 8; ++j)
    json += ",{\"name\":\"j" + std::to_string(j) + "\"}";
  json += "],\"skins\":[{\"joints\":[1,2,3,4,5,6,7,8]}],";
  json +=
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,"
      "\"JOINTS_1\":2,\"WEIGHTS_0\":3,\"WEIGHTS_1\":4}}]}],";
  json +=
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],"
      "\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5121,\"count\":3,\"type\":\"VEC4\"},"
      "{\"bufferView\":2,\"componentType\":5121,\"count\":3,\"type\":\"VEC4\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"}],";
  json +=
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":12},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":108,\"byteLength\":48}],";
  json += buffer_json(buffer) + "}";
  return json;
}

TEST_CASE(
    "gltf G2: eight influences keep the heaviest four, and the error against eight is bounded") {
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(eight_influences(), mesh, error), error);
  REQUIRE(mesh.skin_bindings.size() == 3);
  const geometry::SkinBinding& b = mesh.skin_bindings[0];
  // 0.30 (j0), 0.20 (j1), 0.15 (j4), then 0.10 twice (j2 and j5): the tie goes to the lower joint.
  CHECK(b.joints[0] == 0);
  CHECK(b.joints[1] == 1);
  CHECK(b.joints[2] == 4);
  CHECK(b.joints[3] == 2);
  CHECK(u32{b.weights[0]} + b.weights[1] + b.weights[2] + b.weights[3] == 255u);
  CHECK(mesh.influences_over_four == 1);
  CHECK(near(mesh.influence_dropped_max, 0.25f, 1e-5f));
  // The others had four or fewer: unchanged, the order of the file kept.
  CHECK(mesh.skin_bindings[1].weights[0] == 255);
  CHECK(mesh.skin_bindings[2].joints[1] == 1);

  // The error against skinning with all eight, on a pose that moves joint k by k along x: eight
  // give sum w_k k = 2.3, the four kept give (0.3*0 + 0.2*1 + 0.15*4 + 0.1*2) / 0.75 = 1.333. The
  // bound is the dropped share times the spread of the joints' displacements, 0.25 * 7.
  const f32 all =
      0.30f * 0 + 0.20f * 1 + 0.10f * 2 + 0.05f * 3 + 0.15f * 4 + 0.10f * 5 + 0.05f * 6 + 0.05f * 7;
  f32 kept = 0.0f;
  for (u32 k = 0; k < 4; ++k)
    kept += static_cast<f32>(b.weights[k]) / 255.0f * static_cast<f32>(b.joints[k]);
  const f32 moved = std::fabs(all - kept);
  MESSAGE("four-of-eight skinning moves vertex 0 by " << moved << " of a bound "
                                                      << mesh.influence_dropped_max * 7.0f);
  CHECK(moved <= mesh.influence_dropped_max * 7.0f);
}

// **Where an asset's own tangent frame and the one the resolve derives differ** (assets.md, "What
// G2 reads"), on the Khronos samples tools/fetch-samples.ps1 fetches, when the checkout has them
// (it says so and passes when it has not). The derived frame is `tangent_frame` in material.slang,
// per triangle from its positions and UVs, Gram-Schmidt against the vertex normal; the asset's is
// the vertex's own. A corner counts as differing when the two tangents are more than 10 degrees
// apart in the surface, as mirrored when the bitangents point opposite ways, and as unframed when
// the triangle's UVs span no area (the resolve leaves the normal map off there) but the asset has
// one.
TEST_CASE("gltf G2: the Khronos samples' tangents against the per-triangle frame") {
  const char* k_samples[] = {
      "Lantern/Lantern.glb", "BoomBox/BoomBox.glb",          "Corset/Corset.glb",
      "Avocado/Avocado.glb", "SciFiHelmet/SciFiHelmet.gltf", "FlightHelmet/FlightHelmet.gltf",
      "Suzanne/Suzanne.gltf"};
  for (const char* name : k_samples) {
    const std::string relative(name);
    const std::string path =
        test::data_path(std::string(ENGINE_SOURCE_DIR "/content/samples/") + relative,
                        std::string("content/samples/") + relative);
    if (!test::path_exists(path)) {
      MESSAGE("sample not fetched, skipped: " << relative);
      continue;
    }
    MeshData mesh;
    std::string error;
    REQUIRE_MESSAGE(load_gltf(path, mesh, &error), error);
    if (mesh.tangents.empty()) {
      MESSAGE(relative << ": no TANGENT; the resolve's frame is the only one");
      continue;
    }
    REQUIRE(mesh.tangents.size() == mesh.positions.size());
    REQUIRE(mesh.normals.size() == mesh.positions.size());
    u32 corners = 0, apart = 0, mirrored = 0, unframed = 0;
    // The corners split by the sign of their triangle's UV area: [the file's bitangent along +dP/dv,
    // against it][area > 0, area < 0] (R202; docs/experiments/tangent-space-convention.md, "The
    // author's frame against the derived one").
    u32 by_area[2][2] = {};
    for (u32 t = 0; t + 2 < mesh.indices.size(); t += 3) {
      const u32 c[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
      const Vec3 e1 = mesh.positions[c[1]] - mesh.positions[c[0]];
      const Vec3 e2 = mesh.positions[c[2]] - mesh.positions[c[0]];
      const Vec2 d1 = mesh.uvs[c[1]] - mesh.uvs[c[0]];
      const Vec2 d2 = mesh.uvs[c[2]] - mesh.uvs[c[0]];
      const f32 area = d1.x * d2.y - d2.x * d1.y;
      for (const u32 v : c) {
        const Vec4 asset = mesh.tangents[v];
        if (asset.w == 0.0f) continue;
        ++corners;
        if (std::fabs(area) < 1e-12f) {
          ++unframed;
          continue;
        }
        const Vec3 n = mesh.normals[v];
        Vec3 tangent = (e1 * d2.y - e2 * d1.y) * (1.0f / area);
        Vec3 bitangent = (e2 * d1.x - e1 * d2.x) * (1.0f / area);
        tangent = tangent - n * dot(n, tangent);
        bitangent = bitangent - n * dot(n, bitangent);
        if (!(length_squared(tangent) > 1e-20f)) {
          ++unframed;
          continue;
        }
        tangent = normalize(tangent);
        Vec3 own = Vec3{asset.x, asset.y, asset.z};
        own = own - n * dot(n, own);
        if (!(length_squared(own) > 1e-20f)) continue;
        own = normalize(own);
        if (dot(own, tangent) < std::cos(10.0f * 3.14159265f / 180.0f)) ++apart;
        const bool against = dot(cross(n, own) * asset.w, bitangent) < 0.0f;
        if (against) ++mirrored;
        ++by_area[against ? 1 : 0][area > 0.0f ? 0 : 1];
      }
    }
    MESSAGE(relative << ": the file's bitangent along +dP/dv on " << by_area[0][0]
                     << " corners of positive UV area and " << by_area[0][1]
                     << " of negative; against it on " << by_area[1][0] << " and " << by_area[1][1]);
    MESSAGE(relative << ": " << corners << " corners with a tangent; " << apart
                     << " more than 10 degrees from the per-triangle frame ("
                     << (corners ? 100.0 * apart / corners : 0.0) << " %), " << mirrored
                     << " with the bitangent the other way, " << unframed
                     << " on triangles with no UV area");
    CHECK(corners > 0);
  }
}

TEST_CASE("gltf G2: a Draco-compressed primitive is refused by name") {
  const f32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  std::vector<u8> buffer;
  append(buffer, positions, 9);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"KHR_draco_mesh_compression\"],"
      "\"extensionsRequired\":[\"KHR_draco_mesh_compression\"],\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"extensions\":{"
      "\"KHR_draco_mesh_compression\":{\"bufferView\":0,\"attributes\":{\"POSITION\":0}}}}]}],"
      "\"accessors\":[{\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],"
      "\"max\":[1,1,0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],";
  json += buffer_json(buffer) + "}";
  MeshData mesh;
  std::string error;
  CHECK_FALSE(load(json, mesh, error));
  CHECK(error.find("Draco") != std::string::npos);
  CHECK(mesh.positions.empty());
}

namespace {

// The import's lines about an `extras.sampling` it ignored (T150), counted by message.
struct SamplingLines final : log::Sink {
  u32 unknown = 0;
  u32 foreign = 0;
  std::string last_value;
  std::string last_material;
  void write(const log::Record& record) override {
    const bool is_unknown =
        record.message.find("neither stochastic nor tiled") != std::string_view::npos;
    const bool is_foreign =
        record.message.find("extras.sampling is not a string") != std::string_view::npos;
    if (!is_unknown && !is_foreign) return;
    (is_unknown ? unknown : foreign) += 1;
    for (const log::Field& field : record.fields) {
      const std::string text =
          field.kind == log::Field::Kind::String ? std::string(field.string()) : std::string();
      if (field.key == "value") last_value = text;
      if (field.key == "material") last_material = text;
    }
  }
};

}  // namespace

// T150 (assets.md, "Stochastic sampling an imported material asks for"): a material's
// `extras.sampling` in a pack role's words. Absent and "tiled" read as tiled, "stochastic" as
// stochastic and into its container record's flags, in any case; any other value is ignored with a
// line and the file loads tiled. Extras of other keys leave the material as it was.
TEST_CASE("gltf T150: a material's extras.sampling asks for stochastic sampling") {
  const auto with_materials = [](const std::string& materials) {
    std::string json = quad_with_extras(false);
    const std::string at = "\"scene\":0,";
    json.insert(json.find(at) + at.size(), "\"materials\":[" + materials + "],");
    return json;
  };
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(
      load(with_materials("{\"name\":\"plain\"},"
                          "{\"name\":\"tiled\",\"extras\":{\"sampling\":\"tiled\"}},"
                          "{\"name\":\"wall\",\"extras\":{\"sampling\":\"stochastic\"}},"
                          "{\"name\":\"other\",\"extras\":{\"note\":\"stochastic\"}}"),
           mesh, error),
      error);
  REQUIRE(mesh.materials.size() == 4);
  CHECK_FALSE(mesh.materials[0].stochastic);
  CHECK_FALSE(mesh.materials[1].stochastic);
  CHECK(mesh.materials[2].stochastic);
  CHECK_FALSE(mesh.materials[3].stochastic);
  CHECK(cluster_file_material_sampling(mesh.materials[0]).flags == 0u);
  CHECK(cluster_file_material_sampling(mesh.materials[1]).flags == 0u);
  CHECK(cluster_file_material_sampling(mesh.materials[2]).flags ==
        geometry::k_material_sampling_stochastic);
  // The rest of the record is the plain material's, byte for byte.
  geometry::ClusterFileMaterialSampling asked = cluster_file_material_sampling(mesh.materials[2]);
  asked.flags = 0;
  const geometry::ClusterFileMaterialSampling plain =
      cluster_file_material_sampling(mesh.materials[0]);
  CHECK(std::memcmp(&asked, &plain, sizeof(plain)) == 0);
  // The cache key folds a tag in for a file that asks (an entry built from its bytes before the
  // reading is rebuilt), and only then: the plain and the tiled file key as their bytes.
  const test::TempDir tmp("assets_t150_sampling");
  REQUIRE(tmp.ok());
  const auto key_is_bytes = [&](const char* stem, const std::string& materials) {
    const std::string path = tmp.file(std::string(stem) + ".gltf");
    const std::string json = with_materials(materials);
    {
      std::ofstream f(path, std::ios::binary);
      f.write(json.data(), static_cast<std::streamsize>(json.size()));
      REQUIRE(f.good());
    }
    u64 key = 0;
    u64 bytes = 0;
    std::string why;
    REQUIRE_MESSAGE(source_mesh_hash(path, key, bytes, &why), why);
    return key == bytes;
  };
  CHECK(key_is_bytes("plain", "{}"));
  CHECK(key_is_bytes("tiled", "{\"extras\":{\"sampling\":\"tiled\"}}"));
  CHECK_FALSE(key_is_bytes("asked", "{\"extras\":{\"sampling\":\"stochastic\"}}"));
  CHECK_FALSE(key_is_bytes("cased", "{\"extras\":{\"sampling\":\"Stochastic\"}}"));

  // **Nothing in `extras` refuses the file** (the coordinator's ruling on T150's review, finding
  // 2): `extras` is every tool's namespace. The scene enum's spelling `Stochastic`, in any case,
  // asks; a string the engine does not know draws tiled with one warning; a value that is not a
  // string (a Blender custom property of that name) is another tool's and draws tiled with one
  // line at info. Each line is counted here, by message, through a sink of the test's own.
  SamplingLines lines;
  log::add_sink(&lines);
  struct Case {
    const char* materials;
    bool stochastic;
    u32 unknown;
    u32 foreign;
    const char* value;
  };
  const Case cases[] = {
      {"{\"name\":\"w\",\"extras\":{\"sampling\":\"Stochastic\"}}", true, 0, 0, ""},
      {"{\"name\":\"w\",\"extras\":{\"sampling\":\"TILED\"}}", false, 0, 0, ""},
      {"{\"name\":\"w\",\"extras\":{\"sampling\":\"hex\"}}", false, 1, 0, "hex"},
      {"{\"name\":\"w\",\"extras\":{\"sampling\":1}}", false, 0, 1, "1"},
      {"{\"name\":\"w\",\"extras\":{\"sampling\":null}}", false, 0, 1, "null"},
      {"{\"name\":\"w\",\"extras\":{\"sampling\":{\"mode\":\"hex\"}}}", false, 0, 1, "mode"},
  };
  for (const Case& c : cases) {
    INFO(c.materials);
    lines.unknown = 0;
    lines.foreign = 0;
    lines.last_value.clear();
    lines.last_material.clear();
    MeshData loaded;
    std::string why;
    CHECK_MESSAGE(load(with_materials(c.materials), loaded, why), why);
    log::flush();
    REQUIRE(loaded.materials.size() == 1);
    CHECK(loaded.materials[0].stochastic == c.stochastic);
    CHECK(lines.unknown == c.unknown);
    CHECK(lines.foreign == c.foreign);
    if (c.unknown + c.foreign != 0) {
      CHECK_MESSAGE(lines.last_value.find(c.value) != std::string::npos, lines.last_value);
      CHECK_MESSAGE(lines.last_material.find("w") != std::string::npos, lines.last_material);
    }
  }
  log::remove_sink(&lines);
}

namespace {

// The import's lines about an `extras.shape_masks` it did not read (G335).
struct ShapeLines final : log::Sink {
  u32 count = 0;
  std::string last_value;
  void write(const log::Record& record) override {
    if (record.message.find("shape_masks value not read") == std::string_view::npos) return;
    ++count;
    for (const log::Field& field : record.fields) {
      if (field.key == "value" && field.kind == log::Field::Kind::String)
        last_value = std::string(field.string());
    }
  }
};

}  // namespace

// G335 (assets.md, "Masks an imported material asks for"): `extras.shape_masks` is `true` for the
// engine's radii and rays or an object for the ones it names, reaches the container as one record a
// material, and moves the source's key only for a file that asks. What the engine does not read is
// ignored with one line.
TEST_CASE("gltf G335: a material's extras.shape_masks asks for masks from the mesh's shape") {
  const auto with_materials = [](const std::string& materials) {
    std::string json = quad_with_extras(false);
    const std::string at = "\"scene\":0,";
    json.insert(json.find(at) + at.size(), "\"materials\":[" + materials + "],");
    return json;
  };
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(with_materials("{\"name\":\"plain\"},"
                                      "{\"extras\":{\"shape_masks\":false}},"
                                      "{\"extras\":{\"shape_masks\":true}},"
                                      "{\"extras\":{\"shape_masks\":{\"curvature_radius_m\":0.001,"
                                      "\"openness_radius_m\":2,\"rays\":128}}}"),
                       mesh, error),
                  error);
  REQUIRE(mesh.materials.size() == 4);
  CHECK(mesh.materials[0].shape.flags == 0u);
  CHECK(mesh.materials[1].shape.flags == 0u);
  CHECK(mesh.materials[2].shape.flags == geometry::k_material_shape_asks);
  CHECK(mesh.materials[2].shape.curvature_radius_m == geometry::k_shape_curvature_radius_m);
  CHECK(mesh.materials[2].shape.openness_radius_m == geometry::k_shape_openness_radius_m);
  CHECK(mesh.materials[2].shape.rays == geometry::k_shape_rays);
  CHECK(mesh.materials[3].shape.curvature_radius_m == 0.001f);  // the least there is
  CHECK(mesh.materials[3].shape.openness_radius_m == 2.0f);
  CHECK(mesh.materials[3].shape.rays == 128u);

  // Into the container: a record a material when one asks, and no section at all when none does.
  geometry::ClusterFileData data;
  data.materials.resize(4, geometry::ClusterFileMaterial{});
  write_import_sections(mesh, data);
  REQUIRE(data.material_shape.size() == 4);
  CHECK(data.material_shape[0].flags == 0u);
  CHECK(data.material_shape[3].rays == 128u);
  MeshData none;
  const auto unasked = with_materials("{\"name\":\"plain\"},{\"extras\":{\"shape_masks\":false}}");
  REQUIRE_MESSAGE(load(unasked, none, error), error);
  data.materials.resize(2);
  write_import_sections(none, data);
  CHECK(data.material_shape.empty());

  // The source's key: the bytes' own for a file that does not ask.
  const test::TempDir tmp("assets_g335_shape");
  REQUIRE(tmp.ok());
  const auto key_is_bytes = [&](const char* stem, const std::string& materials) {
    const std::string path = tmp.file(std::string(stem) + ".gltf");
    const std::string json = with_materials(materials);
    {
      std::ofstream f(path, std::ios::binary);
      f.write(json.data(), static_cast<std::streamsize>(json.size()));
      REQUIRE(f.good());
    }
    u64 key = 0;
    u64 bytes = 0;
    std::string why;
    REQUIRE_MESSAGE(source_mesh_hash(path, key, bytes, &why), why);
    return key == bytes;
  };
  CHECK(key_is_bytes("plain", "{}"));
  CHECK(key_is_bytes("off", "{\"extras\":{\"shape_masks\":false}}"));
  CHECK_FALSE(key_is_bytes("asked", "{\"extras\":{\"shape_masks\":true}}"));

  // What is not read: another kind of value asks for nothing, a number outside the ranges is the
  // default's, and either way the file loads and one line says so.
  ShapeLines lines;
  log::add_sink(&lines);
  struct Case {
    const char* value;
    bool asks;
    const char* said;
  };
  const Case cases[] = {
      {"true", true, ""},
      {"\"yes\"", false, "yes"},
      {"{\"openness_radius_m\":0}", true, "openness_radius_m"},
      {"{\"rays\":4}", true, "rays"},
      {"{\"curvature_radius_m\":\"wide\"}", true, "curvature_radius_m"},
  };
  for (const Case& c : cases) {
    INFO(c.value);
    lines.count = 0;
    lines.last_value.clear();
    MeshData loaded;
    std::string why;
    const std::string material = "{\"extras\":{\"shape_masks\":" + std::string(c.value) + "}}";
    CHECK_MESSAGE(load(with_materials(material), loaded, why), why);
    log::flush();
    REQUIRE(loaded.materials.size() == 1);
    const geometry::ClusterFileMaterialShape& shape = loaded.materials[0].shape;
    CHECK((shape.flags != 0) == c.asks);
    CHECK(geometry::material_shape_valid(shape));
    const bool said = c.said[0] != '\0';
    CHECK(lines.count == (said ? 1u : 0u));
    CHECK_MESSAGE(lines.last_value.find(c.said) != std::string::npos, lines.last_value);
    if (c.asks) {
      CHECK(shape.openness_radius_m == geometry::k_shape_openness_radius_m);
      CHECK(shape.curvature_radius_m == geometry::k_shape_curvature_radius_m);
      CHECK(shape.rays == geometry::k_shape_rays);
    }
  }
  log::remove_sink(&lines);
}

// R234 (assets.md, "Material extensions"; geometry.md, "A material's own reflectance"): four
// materials on four triangles — an IOR alone, a specular factor and colour alone, both out of the
// extensions' ranges, and neither — read, validated, and carried through section 55 of a container
// back onto a material, which is what the renderer makes the material's table entry from.
namespace {

// Section 55's record size as the file on disk has it (R235: 24 bytes unless a material states a
// transmission), read from the header and the section table; 0 when the file has no section 55.
u32 section_55_record_size(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  geometry::ClusterFileHeader header;
  if (!in.read(reinterpret_cast<char*>(&header), sizeof(header))) return 0;
  for (u32 i = 0; i < header.section_count; ++i) {
    geometry::ClusterFileSection section;
    if (!in.read(reinterpret_cast<char*>(&section), sizeof(section))) return 0;
    if (section.kind == static_cast<u32>(geometry::ClusterSection::MaterialSpecular))
      return section.element_size;
  }
  return 0;
}

}  // namespace

TEST_CASE("gltf R234: KHR_materials_ior and _specular round-trip through the container") {
  const f32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  std::vector<u8> buffer;
  append(buffer, positions, 9);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"KHR_materials_ior\","
      "\"KHR_materials_specular\"],\"scene\":0,\"scenes\":[{\"nodes\":[0,1,2,3]}],"
      "\"nodes\":[{\"mesh\":0},{\"mesh\":1},{\"mesh\":2},{\"mesh\":3}],\"meshes\":[";
  for (u32 m = 0; m < 4; ++m) {
    json += std::string(m == 0 ? "" : ",") + "{\"primitives\":[{\"attributes\":{\"POSITION\":0}," +
            "\"material\":" + std::to_string(m) + "}]}";
  }
  json +=
      "],\"materials\":["
      "{\"extensions\":{\"KHR_materials_ior\":{\"ior\":1.33}}},"
      "{\"extensions\":{\"KHR_materials_specular\":{\"specularFactor\":0.5,"
      "\"specularColorFactor\":[1,0.8,2.5]}}},"
      "{\"extensions\":{\"KHR_materials_ior\":{\"ior\":0.5},\"KHR_materials_specular\":{"
      "\"specularFactor\":3,\"specularColorFactor\":[-1,0.5,0.25]}}},"
      "{}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"min\":[0,0,0],\"max\":[1,1,0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],";
  json += buffer_json(buffer) + "}";
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(json, mesh, error), error);
  REQUIRE(mesh.materials.size() == 4);
  const Material& ior = mesh.materials[0];
  CHECK(ior.extensions == k_ext_ior);
  CHECK(ior.ior == 1.33f);
  CHECK(ior.specular == 1.0f);
  CHECK(ior.specular_color == Vec3(1.0f, 1.0f, 1.0f));
  const Material& specular = mesh.materials[1];
  CHECK(specular.extensions == k_ext_specular);
  CHECK(specular.ior == 1.5f);
  CHECK(specular.specular == 0.5f);
  CHECK(specular.specular_color == Vec3(1.0f, 0.8f, 2.5f));  // past 1 is the specification's
  // Out of range: an IOR between 0 and 1 reads as the default, the factor is clamped to 1 and a
  // negative colour channel to 0.
  const Material& clamped = mesh.materials[2];
  CHECK(clamped.extensions == (k_ext_ior | k_ext_specular));
  CHECK(clamped.ior == 1.5f);
  CHECK(clamped.specular == 1.0f);
  CHECK(clamped.specular_color == Vec3(0.0f, 0.5f, 0.25f));
  const Material& none = mesh.materials[3];
  CHECK((none.extensions & (k_ext_ior | k_ext_specular)) == 0u);
  // Both are drawn now: neither is among the extensions read and not drawn, and no material here
  // names a specular texture, the part that is not.
  CHECK((k_ext_not_drawn & (k_ext_ior | k_ext_specular)) == 0u);
  for (const Material& m : mesh.materials)
    CHECK((m.extensions & k_ext_specular_textures) == 0u);

  // Section 55: one record per material, written because some material stated one.
  geometry::ClusterFileData data;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(mesh.positions, mesh.indices,
                                              geometry::ClusterLodOptions{}, data.mesh, &error,
                                              attribute_source(mesh)),
                  error);
  for (const Material& m : mesh.materials)
    data.materials.push_back(cluster_file_material(m));
  data.cluster_material.assign(data.mesh.mesh.clusters.size(), 0u);
  write_import_sections(mesh, data);
  REQUIRE(data.material_specular.size() == 4);
  const test::TempDir tmp("assets_r234_specular");
  const std::string path = tmp.file("specular.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(path, data, &error), error);
  geometry::ClusterFileData read;
  REQUIRE_MESSAGE(geometry::read_cluster_file(path, read, &error), error);
  REQUIRE(read.material_specular.size() == 4);
  for (u32 m = 0; m < 4; ++m) {
    Material back;
    set_material_specular(back, read.material_specular[m]);
    const Material& source = mesh.materials[m];
    CHECK(back.extensions == (source.extensions & (k_ext_ior | k_ext_specular)));
    CHECK(back.ior == source.ior);
    CHECK(back.specular == source.specular);
    CHECK(back.specular_color == source.specular_color);
  }

  // R235: no material states a transmission, so the records are the 24 bytes they always were.
  CHECK(section_55_record_size(path) == geometry::k_material_specular_record_v1);

  // A material that states KHR_materials_transmission grows every record of the file to 32 bytes,
  // its factor read back; the others read as no transmission. A 24-byte record reads the same.
  MeshData through = mesh;
  through.materials[1].extensions |= k_ext_transmission;
  through.materials[1].transmission_factor = 0.75f;
  write_import_sections(through, data);  // section 55 written again from `through`
  const std::string through_path = tmp.file("through.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(through_path, data, &error), error);
  CHECK(section_55_record_size(through_path) == sizeof(geometry::ClusterFileMaterialSpecular));
  CHECK(sizeof(geometry::ClusterFileMaterialSpecular) == 32u);
  geometry::ClusterFileData through_read;
  REQUIRE_MESSAGE(geometry::read_cluster_file(through_path, through_read, &error), error);
  REQUIRE(through_read.material_specular.size() == 4);
  for (u32 m = 0; m < 4; ++m) {
    Material back;
    set_material_specular(back, through_read.material_specular[m]);
    CHECK(((back.extensions & k_ext_transmission) != 0) == (m == 1));
    CHECK(back.transmission_factor == (m == 1 ? 0.75f : 0.0f));
    CHECK(back.ior == mesh.materials[m].ior);
  }
  for (const geometry::ClusterFileMaterialSpecular& r : read.material_specular) {
    CHECK(r.transmission == 0.0f);
    CHECK(r.clear_coat == 0u);
  }

  // A file whose materials state neither writes no section 55: its container is the bytes it was.
  MeshData plain = mesh;
  for (Material& m : plain.materials) {
    m.extensions &= ~(k_ext_ior | k_ext_specular);
  }
  geometry::ClusterFileData plain_data;
  for (const Material& m : plain.materials)
    plain_data.materials.push_back(cluster_file_material(m));
  write_import_sections(plain, plain_data);
  CHECK(plain_data.material_specular.empty());
}

// R469 (assets.md, "Material extensions"; geometry.md, "A material's own reflectance"): a coat's two
// factors validated as read, carried through section 55 in the word it had spare, and nothing moved
// for a file that states no coat or a coat of strength zero.
TEST_CASE("gltf R469: KHR_materials_clearcoat round-trips through the container") {
  const f32 positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  std::vector<u8> buffer;
  append(buffer, positions, 9);
  const auto with_materials = [&](const std::string& materials, u32 count) {
    std::string json =
        "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"KHR_materials_clearcoat\"],"
        "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[";
    for (u32 m = 0; m < count; ++m) {
      json += std::string(m == 0 ? "" : ",") + "{\"attributes\":{\"POSITION\":0},\"material\":" +
              std::to_string(m) + "}";
    }
    json += "]}],\"materials\":[" + materials + "],";
    json +=
        "\"images\":[{\"uri\":\"coat.png\"}],\"textures\":[{\"source\":0}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
        "\"min\":[0,0,0],\"max\":[1,1,0]}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],";
    json += buffer_json(buffer) + "}";
    return json;
  };
  const auto coat = [](const char* body) {
    return std::string("{\"extensions\":{\"KHR_materials_clearcoat\":{") + body + "}}}";
  };
  const std::string materials =
      coat("\"clearcoatFactor\":0.75,\"clearcoatRoughnessFactor\":0.25") + "," +
      coat("\"clearcoatFactor\":3,\"clearcoatRoughnessFactor\":-1") + "," +
      coat("\"clearcoatRoughnessFactor\":0.5") + "," +
      coat("\"clearcoatFactor\":1,\"clearcoatTexture\":{\"index\":0}") + ",{}";
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(with_materials(materials, 5), mesh, error), error);
  REQUIRE(mesh.materials.size() == 5);
  CHECK(mesh.materials[0].clearcoat == 0.75f);
  CHECK(mesh.materials[0].clearcoat_roughness == 0.25f);
  CHECK(mesh.materials[1].clearcoat == 1.0f);  // clamped, both of them
  CHECK(mesh.materials[1].clearcoat_roughness == 0.0f);
  CHECK(mesh.materials[2].clearcoat == 0.0f);  // the extension's default: no coat
  CHECK((mesh.materials[2].extensions & k_ext_clearcoat) != 0u);
  CHECK((mesh.materials[3].extensions & k_ext_clearcoat_textures) != 0u);
  CHECK((mesh.materials[0].extensions & k_ext_clearcoat_textures) == 0u);
  CHECK(mesh.materials[4].extensions == 0u);
  // The factors are drawn (behind the renderer's switch); the maps are what is read and not drawn.
  CHECK((k_ext_not_drawn & k_ext_clearcoat) == 0u);
  CHECK((k_ext_not_drawn & k_ext_clearcoat_textures) != 0u);

  geometry::ClusterFileData data;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(mesh.positions, mesh.indices,
                                              geometry::ClusterLodOptions{}, data.mesh, &error,
                                              attribute_source(mesh)),
                  error);
  for (const Material& m : mesh.materials)
    data.materials.push_back(cluster_file_material(m));
  data.cluster_material.assign(data.mesh.mesh.clusters.size(), 0u);
  write_import_sections(mesh, data);
  REQUIRE(data.material_specular.size() == 5);
  const test::TempDir tmp("assets_r469_coat");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("coat.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(path, data, &error), error);
  CHECK(section_55_record_size(path) == sizeof(geometry::ClusterFileMaterialSpecular));
  geometry::ClusterFileData read;
  REQUIRE_MESSAGE(geometry::read_cluster_file(path, read, &error), error);
  REQUIRE(read.material_specular.size() == 5);
  for (u32 m = 0; m < 5; ++m) {
    INFO("material " << m);
    Material back;
    set_material_specular(back, read.material_specular[m]);
    const Material& source = mesh.materials[m];
    CHECK(((back.extensions & k_ext_clearcoat) != 0u) == (source.clearcoat > 0.0f));
    // Within half a step of the word's 65535ths.
    CHECK(near(back.clearcoat, source.clearcoat, 8e-6f));
    const f32 rough = source.clearcoat > 0.0f ? source.clearcoat_roughness : 0.0f;
    CHECK(near(back.clearcoat_roughness, rough, 8e-6f));
    CHECK(back.transmission_factor == 0.0f);
    CHECK((read.material_specular[m].clear_coat != 0u) == (source.clearcoat > 0.0f));
  }

  // Coats of strength zero alone: no section 55, so the container is the bytes it was.
  MeshData none = mesh;
  for (Material& m : none.materials)
    m.clearcoat = 0.0f;
  geometry::ClusterFileData none_data;
  for (const Material& m : none.materials)
    none_data.materials.push_back(cluster_file_material(m));
  write_import_sections(none, none_data);
  CHECK(none_data.material_specular.empty());

  // The cache key takes its tag exactly when the bytes move.
  const auto key_is_bytes = [&](const char* stem, const std::string& stated) {
    const std::string file = tmp.file(std::string(stem) + ".gltf");
    const std::string json = with_materials(stated, 1);
    {
      std::ofstream f(file, std::ios::binary);
      f.write(json.data(), static_cast<std::streamsize>(json.size()));
      REQUIRE(f.good());
    }
    u64 key = 0;
    u64 bytes = 0;
    std::string why;
    REQUIRE_MESSAGE(source_mesh_hash(file, key, bytes, &why), why);
    return key == bytes;
  };
  CHECK(key_is_bytes("plain", "{}"));
  CHECK(key_is_bytes("zero", coat("\"clearcoatRoughnessFactor\":0.5")));
  CHECK_FALSE(key_is_bytes("coated", coat("\"clearcoatFactor\":0.5")));
}

namespace {

// `quad_with_extras(false)` with its nodes replaced: the scene is node 0.
std::string quad_with_nodes(const std::string& nodes) {
  std::string json = quad_with_extras(false);
  const std::string was =
      "\"nodes\":[{\"mesh\":0,\"scale\":[-2,1,1],\"translation\":[5,0,0]}]";
  const usize at = json.find(was);
  REQUIRE(at != std::string::npos);
  json.replace(at, was.size(), "\"nodes\":[" + nodes + "]");
  return json;
}

// The import's lines about an `extras.hold_borders` it ignored (G348).
struct HoldLines final : log::Sink {
  u32 count = 0;
  std::string last_value;
  std::string last_node;
  void write(const log::Record& record) override {
    if (record.message.find("extras.hold_borders") == std::string_view::npos) return;
    ++count;
    for (const log::Field& field : record.fields) {
      if (field.kind != log::Field::Kind::String) continue;
      if (field.key == "value") last_value = std::string(field.string());
      if (field.key == "node") last_node = std::string(field.string());
    }
  }
};

}  // namespace

// G348 (content_build.md, "Held borders"): a node's `extras.hold_borders` asks for the open borders
// of the geometry it places, by `true` or the integer 1; it is the node's own word, not its
// children's and not the glTF mesh's; and a value that is neither that nor `false` or 0 is said,
// counted and ignored, with the file loaded.
TEST_CASE("gltf G348: a node's extras.hold_borders asks for its open borders") {
  MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(load(quad_with_nodes("{\"mesh\":0,\"extras\":{\"hold_borders\":true},"
                                       "\"children\":[1]},{\"mesh\":0,\"translation\":[5,0,0]}"),
                       mesh, error),
                  error);
  REQUIRE(mesh.primitives.size() == 4);  // the mesh's two, a node each time
  CHECK(mesh.primitives[0].hold_borders);
  CHECK(mesh.primitives[1].hold_borders);
  CHECK_FALSE(mesh.primitives[2].hold_borders);
  CHECK_FALSE(mesh.primitives[3].hold_borders);
  CHECK(mesh.hold_borders_ignored == 0);

  // On a node that places nothing the word has nothing to hold.
  REQUIRE_MESSAGE(load(quad_with_nodes("{\"extras\":{\"hold_borders\":true},\"children\":[1]},"
                                       "{\"mesh\":0}"),
                       mesh, error),
                  error);
  REQUIRE(mesh.primitives.size() == 2);
  CHECK_FALSE(mesh.primitives[0].hold_borders);

  // On the glTF mesh it is not read, and not said either: two nodes may place one mesh.
  std::string on_the_mesh = quad_with_nodes("{\"mesh\":0}");
  const std::string meshes = "\"meshes\":[{";
  const usize mesh_at = on_the_mesh.find(meshes);
  REQUIRE(mesh_at != std::string::npos);
  on_the_mesh.insert(mesh_at + meshes.size(), "\"extras\":{\"hold_borders\":true},");
  REQUIRE_MESSAGE(load(on_the_mesh, mesh, error), error);
  REQUIRE(mesh.primitives.size() == 2);
  CHECK_FALSE(mesh.primitives[0].hold_borders);
  CHECK(mesh.hold_borders_ignored == 0);

  HoldLines lines;
  log::add_sink(&lines);
  struct Case {
    const char* extras;
    bool asked;
    u32 ignored;
    const char* value;
  };
  const Case cases[] = {
      {"{\"hold_borders\":true}", true, 0, ""},
      {"{\"hold_borders\":false}", false, 0, ""},
      {"{\"note\":\"hold_borders\"}", false, 0, ""},
      {"{\"hold_borders\":1}", true, 0, ""},
      {"{\"hold_borders\":0}", false, 0, ""},
      {"{\"hold_borders\":2}", false, 1, "2"},
      {"{\"hold_borders\":-1}", false, 1, "-1"},
      {"{\"hold_borders\":\"true\"}", false, 1, "true"},
      {"{\"hold_borders\":null}", false, 1, "null"},
      {"{\"hold_borders\":{\"edges\":true}}", false, 1, "edges"},
  };
  const test::TempDir tmp("assets_g348_hold");
  REQUIRE(tmp.ok());
  u32 number = 0;
  for (const Case& c : cases) {
    INFO(c.extras);
    lines.count = 0;
    lines.last_value.clear();
    lines.last_node.clear();
    const std::string json = quad_with_nodes(
        std::string("{\"name\":\"kerb\",\"mesh\":0,\"extras\":") + c.extras + "}");
    MeshData loaded;
    std::string why;
    REQUIRE_MESSAGE(load(json, loaded, why), why);
    log::flush();
    REQUIRE(loaded.primitives.size() == 2);
    CHECK(loaded.primitives[0].hold_borders == c.asked);
    CHECK(loaded.primitives[1].hold_borders == c.asked);
    CHECK(loaded.hold_borders_ignored == c.ignored);
    CHECK(lines.count == c.ignored);
    if (c.ignored != 0) {
      CHECK_MESSAGE(lines.last_value.find(c.value) != std::string::npos, lines.last_value);
      CHECK(lines.last_node == "kerb");
    }

    // The key takes its tag exactly when the levels move: an entry built from the same bytes
    // before the word was read is rebuilt, and every other file's stands.
    const std::string path = tmp.file("hold" + std::to_string(number++) + ".gltf");
    {
      std::ofstream f(path, std::ios::binary);
      f.write(json.data(), static_cast<std::streamsize>(json.size()));
      REQUIRE(f.good());
    }
    u64 key = 0;
    u64 bytes = 0;
    REQUIRE_MESSAGE(source_mesh_hash(path, key, bytes, &why), why);
    CHECK((key == bytes) == !c.asked);
  }
  log::remove_sink(&lines);
}

// G348 beside G346: an alpha-tested primitive takes no lock and closes no edge, unless its own node
// asked.
TEST_CASE("gltf G348: an alpha-tested primitive is held when it asks, and only then") {
  MeshData mesh;
  // Two unit quads side by side in the plane z = 0, four vertices each.
  for (const f32 x : {0.0f, 1.0f}) {
    const u32 first = mesh.positions.size();
    mesh.positions.push_back(Vec3{x, 0.0f, 0.0f});
    mesh.positions.push_back(Vec3{x + 1.0f, 0.0f, 0.0f});
    mesh.positions.push_back(Vec3{x + 1.0f, 1.0f, 0.0f});
    mesh.positions.push_back(Vec3{x, 1.0f, 0.0f});
    mesh.primitives.push_back(Primitive{mesh.indices.size(), 6, first == 0 ? 0 : -1, -1});
    for (const u32 corner : {0u, 1u, 2u, 0u, 2u, 3u})
      mesh.indices.push_back(first + corner);
  }
  Material masked;
  masked.alpha_mode = k_alpha_mask;
  mesh.materials.push_back(masked);
  const geometry::AttributeSource source = attribute_source(mesh);

  // The opaque one asks: its side against the card is open, and the card is handed no lock.
  mesh.primitives[1].hold_borders = true;
  Vector<u8> locked;
  geometry::PartBorderStats shared;
  geometry::OpenBorderStats open;
  part_border_locks(mesh, locked, shared);
  CHECK(shared.positions == 0);
  open_border_locks(mesh, locked, open);
  CHECK(open.parts == 1);
  CHECK(open.edges == 4);
  CHECK(open.vertices == 6);  // its four, and the card's copies of the two they share
  CHECK(part_attribute_source(mesh, mesh.primitives[0], source, locked).locked.empty());
  CHECK(part_attribute_source(mesh, mesh.primitives[1], source, locked).locked.size() == 8);

  // The card asks: it is a part like any other, so the two share a border, and its outline is held.
  mesh.primitives[0].hold_borders = true;
  mesh.primitives[1].hold_borders = false;
  part_border_locks(mesh, locked, shared);
  CHECK(shared.positions == 2);
  open_border_locks(mesh, locked, open);
  CHECK(open.edges == 3);
  CHECK(part_attribute_source(mesh, mesh.primitives[0], source, locked).locked.size() == 8);

  // Nobody asks: nothing is found and nothing is marked.
  mesh.primitives[0].hold_borders = false;
  part_border_locks(mesh, locked, shared);
  open_border_locks(mesh, locked, open);
  CHECK(open.parts == 0);
  CHECK(locked.empty());
}
