// The material layer the real-time resolve and the reference path tracer share (docs/plan/
// 04-renderer.md §4.3 "Materials", §4.8). `brdf.slang` is the BSDF and stays free of bindings;
// this file is everything *around* it that both integrators have to agree on or the comparison
// measures the disagreement instead of the transport: the GPU-mirrored material and light
// structs, the triangle fetch off the cluster geometry, the attribute interpolation and the
// tangent frame, the texture reads, the analytic light falloffs, the sky, and the display
// transform.
//
// It declares the two bindless arrays it reads from (sampled images at binding 0, samplers at
// binding 2), which `brdf.slang` deliberately does not: a shader that includes this file is one
// that binds the scene's bindless set, and both of its users do. The acceleration structures at
// binding 3 stay out, because a device without them has no such binding and the plain resolve
// must still compile there.
//
// **Everything here used to live in visibility_resolve.slang.** It was moved rather than copied
// so that the reference cannot drift from the picture it is the reference for; the resolve's
// pictures are byte-identical across the move (docs/subsystems/renderer.md, "Reference
// renderer"). Keep the arithmetic and the order of operations as it is for the same reason.

#ifndef ENGINE_MATERIAL_SLANG
#define ENGINE_MATERIAL_SLANG

#include "brdf.slang"
#include "display.slang"
#ifdef MATERIAL_STOCHASTIC
#include "hex_lattice.slang"
#endif
#include "scene.slang"
#include "gi_cache.slang"
#include "gi_read_one.slang"
#include "wet_surface.slang"  // W408: a surface the rain has wet

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];
[[vk::binding(2, 0)]] SamplerState g_samplers[];

static const uint k_no_texture = 0xffffffffu;
// ResolveMaterial::flags (gfx::k_material_*). The first two are zero for textures decoded from
// their sources at one level, which read exactly as they always did.
static const uint k_material_mipped = 1u;        // built, mipmapped textures: sample with gradients
static const uint k_material_normal_rg = 2u;     // a two-channel (BC5) normal map: rebuild z
static const uint k_material_uv_transform = 4u;  // the UVs go through uv_transform and uv_offset
// The material carries the ground's detail (ground_detail.slang), its sand share in the
// metallic-roughness map's alpha: a terrain's, when its scene asks for the detail.
static const uint k_material_ground_detail = 8u;
// The material is a water surface, shaded by the resolve's water branch (water.slang) from the
// numbers gfx::set_water_material packed into slots an untextured material never reads.
static const uint k_material_water = 16u;
static const uint k_material_normal_variance = 8192u;
// **Foliage optics** (gfx::set_foliage_optics, R164; brdf.slang, "foliage"): the flags word's top
// byte, bits 24..27 the diffuse transmittance over the reflectance in fifteenths, bits 28..31 the
// share of the surface whose normals are a sphere's. Zero is a sheet that transmits nothing: every
// material without it is shaded as it always was.
static const uint k_material_foliage_shift = 24u;
// Stochastic (hex-tiled) sampling of the material's own UV plane (gfx::k_material_stochastic, R131;
// "Stochastic mesh materials" below) is compiled only into a module that defines
// MATERIAL_STOCHASTIC (the `*_stochastic` resolve variants and the path tracer), which the renderer
// draws with only when a material of the scene carries the flag: three reads a map in the same
// kernel raise every pixel's registers whether it takes them or not. Without it the reads below
// keep the names and bodies they had before R131, so the plain kernel is the one it was.
#ifdef MATERIAL_STOCHASTIC
static const uint k_material_stochastic = 131072u;
#else
#define sample_material_plain sample_material
#define sample_material_plain_grad sample_material_grad
#define sample_occlusion_plain sample_occlusion
#define apply_normal_map_plain apply_normal_map
#define apply_normal_map_plain_grad apply_normal_map_grad
#endif
// A per-slot sampler half that borrows the material's `sampler` (gfx::k_same_sampler).
static const uint k_same_sampler = 0xffffu;

// Mirrors gfx::ResolveMaterial (128 bytes since R234's `specular`).
struct ResolveMaterial {
  float4 albedo;    // rgb linear, w roughness
  float4 emissive;  // rgb linear factor, w metallic
  uint albedo_texture;  // bindless sampled-image slot; 0xffffffff for none
  uint sampler;         // bindless sampler slot of the base colour
  float uv_scale;
  uint flags;           // k_material_mipped | _normal_rg | _uv_transform | _ground_detail
  uint metallic_roughness_texture;  // glTF packing: G roughness, B metallic
  uint normal_texture;              // tangent space, UNORM, remapped to -1..1
  float normal_scale;               // scales the map's xy before it is normalized
  uint occlusion_texture;           // R: occlusion of the indirect term
  uint emissive_texture;            // multiplies the emissive factor
  float occlusion_strength;         // occlusion = 1 + strength * (texel.r - 1)
  uint samplers_mr_normal;          // low half metallic-roughness, high half normal
  uint samplers_occlusion_emissive; // low half occlusion, high half emissive
  float4 uv_transform;              // u' = x u + y v + offset.x, v' = z u + w v + offset.y
  float4 uv_offset;                 // xy; z an alpha-tested material's cutoff or a stochastic one's
                                    // means, w the alpha-tested one's factor alpha or a coat's bits
  float4 specular;                  // R234: rgb the dielectric's F0 - 0.04, w 1 - its F90; 0 none
};

// The bindless sampler a slot reads with: its half of a per-slot word, or the material's own
// `sampler` where the half says k_same_sampler.
uint slot_sampler(ResolveMaterial material, uint word, uint shift) {
  const uint slot = (word >> shift) & 0xffffu;
  return slot == k_same_sampler ? material.sampler : slot;
}

// **Whether the scene has foliage at all** (gfx::k_spec_scene_foliage, R177; renderer.md, "Foliage
// lit from both sides", "A scene with none pays nothing"): a specialization constant the pipeline
// sets false where no material of the scene declares foliage optics. The driver folds it before it
// allocates registers, so every foliage line below a `material_is_foliage` drops out of such a
// pipeline and a scene with none pays what it paid before R164 (0.026 ms of resolve on the rock
// field at 3840 x 2160, R164-2) — from the same SPIR-V, where a module of its own would have
// doubled the resolve's sixteen. Unset (every other pipeline), it is true: the material decides.
[vk::constant_id(177)] const bool k_scene_foliage = true;

// The foliage optics' two numbers (k_material_foliage_shift, above).
bool material_is_foliage(ResolveMaterial material) {
  return k_scene_foliage && (material.flags >> k_material_foliage_shift) != 0u;
}
// **Whether the scene declares a reflectance at all** (gfx::k_spec_scene_specular, R234; gfx.md, "A
// dielectric's own reflectance"): false where no material of the scene has a non-zero `specular`,
// so the record's read and every declared branch of brdf.slang fold out of the pipeline and a
// scene that declares none compiles the resolve it compiled before R234. Every reader takes the
// field through `material_specular`, never `.specular`. Unset (the path tracer), it is true.
[vk::constant_id(234)] const bool k_scene_specular = true;
float4 material_specular(ResolveMaterial material) {
  return k_scene_specular ? material.specular : float4(0.0);
}
// **A pane gives up its transmitted share where nothing is seen through it**
// (gfx::k_spec_transmit_share, R270; renderer.md, "A pane not seen through"): set true by a scene
// with a transmitting material loaded with `renderer.glass.share` on. The share of its diffuse lobe
// a surface keeps (BrdfSurface::diffuse_keep): 1 less the transmission of a material that states
// one, by its record alone, and 1 for every other. Every reader that shades a material takes it
// here, traced or not, so a pane is as dark in a mirror and to a bounce as it is to the eye. Unset,
// which is the default, it is the constant 1 every reader wrote before.
static const uint k_material_transmits = 1u << 20;  // gfx::k_material_transmits
[vk::constant_id(270)] const bool k_transmit_share = false;
float material_diffuse_keep(ResolveMaterial material) {
  if (!k_transmit_share) return 1.0;
  // The surface class alone: bit 20 of the water class is its shore (gfx::material_transmits).
  if ((material.flags & (k_material_water | 512u | 0xFF000000u | k_material_transmits)) !=
      k_material_transmits)
    return 1.0;
  return brdf_transmitting_keep(material.uv_offset.w);
}
// **A clear coat** (gfx::set_clear_coat, R469; gfx.md, "A clear coat"; brdf.slang, "a clear coat"):
// bit 7 of the flags word on the surface class, the coat's strength and roughness in `uv_offset.w`'s
// bits. `k_scene_coat` (gfx::k_spec_scene_coat) is set true only where the scene holds a coated
// material and was loaded with `renderer.material.clear_coat` on. Unset, which is the default, no
// material is coated, and every line below a `material_coated` folds out of the pipeline.
static const uint k_material_coat = 1u << 7;  // gfx::k_material_coat
[vk::constant_id(469)] const bool k_scene_coat = false;
bool material_coated(ResolveMaterial material) {
  // The surface class alone: bit 7 of the water class is its open body's (gfx::material_coated).
  return k_scene_coat && (material.flags & (k_material_water | 512u | 0xFF000000u |
                                            k_material_coat)) == k_material_coat;
}
// The coat over a point: `normal` the surface's interpolated normal with no normal map, turned to
// the side of its plane, and `geometric_alpha2` what the pixel's footprint widens its lobe by, as
// the surface's own is widened (0 at a ray's hit, which has no pixel). A material with no coat has
// `brdf_coat_none`, whose weight is 0.
BrdfCoat material_coat(ResolveMaterial material, float3 normal, float3 geometric, float3 view,
                       float geometric_alpha2) {
  if (!material_coated(material)) return brdf_coat_none();
  const uint bits = asuint(material.uv_offset.w);
  const float weight = float(bits & 0xffffu) / 65535.0;
  const float roughness = float((bits >> 16u) - 0x80u) / 32511.0;
  return brdf_coat_of(weight, brdf_filter_roughness(roughness, 0.0, geometric_alpha2),
                      dot(normal, geometric) < 0.0 ? -normal : normal, view);
}
float material_foliage_transmit(ResolveMaterial material) {
  return float((material.flags >> 24u) & 15u) / 15.0;
}
float material_foliage_spread(ResolveMaterial material) {
  return float(material.flags >> 28u) / 15.0;
}
// The side of a surface's plane a ray towards `direction` leaves from: the geometric normal, which
// faces the eye, turned to the light's side when the light is behind the plane — a foliage sheet
// lit from behind is lit through itself, and a ray from its front would stop on its own card.
float3 ray_side(float3 geometric, float3 direction) {
  return dot(geometric, direction) < 0.0 ? -geometric : geometric;
}

// The material's UV transform (KHR_texture_transform) on a UV, and its linear part on a UV
// derivative. Without k_material_uv_transform both are the identity and cost a branch.
float2 material_uv(ResolveMaterial material, float2 uv) {
  if ((material.flags & k_material_uv_transform) == 0) return uv;
  return float2(material.uv_transform.x * uv.x + material.uv_transform.y * uv.y,
                material.uv_transform.z * uv.x + material.uv_transform.w * uv.y) +
         material.uv_offset.xy;
}

float2 material_duv(ResolveMaterial material, float2 duv) {
  if ((material.flags & k_material_uv_transform) == 0) return duv;
  return float2(material.uv_transform.x * duv.x + material.uv_transform.y * duv.y,
                material.uv_transform.z * duv.x + material.uv_transform.w * duv.y);
}

// Mirrors gfx::ResolveLight (64 bytes).
struct ResolveLight {
  float4 position_radius;  // xyz world position, w radius of influence
  float4 color_intensity;  // rgb linear color, w radiant intensity scale
  float4 direction_type;   // xyz spot direction (towards the lit surface), w 0 point, 1 spot,
                           // 2 directional (position_radius.xyz then points towards the light)
  float4 spot;             // x cos inner, y cos outer, z the emitter's radius (shadow rays
                           // stop that far short of the light: a lamp's globe, R86) or negative
                           // for a light that casts no shadow (R464, `light_casts`), w 0 or a
                           // photometric web's word (R389, `light_web`)
};

// **A light that casts no shadow** (R464; gfx::k_light_unshadowed): whether a shadow ray may be
// asked toward the light whose `spot.z` this is. Every reader that traces toward a light of the
// array asks it first: the resolve's walk and its cap's ranking, `hit_lamps`, the path tracer's
// `lamp_seen`. The constant (gfx::k_spec_scene_unshadowed_lamps) is set true only where a lamp the
// frame lights is such a one, so a pipeline made for any other scene folds this to true.
[vk::constant_id(464)] const bool k_scene_unshadowed_lamps = false;
bool light_casts(float spot_z) { return !k_scene_unshadowed_lamps || spot_z >= 0.0; }

// **A lamp's photometric web** (R389; renderer.md, "A lamp's photometric web";
// gfx::k_spec_scene_webs): set true by the renderer where the scene's lamps name a profile, so a
// pipeline made for any other scene folds `light_web` out and is the one it was before R389.
[vk::constant_id(389)] const bool k_scene_webs = false;
// A mesh's vertex colour multiplies its material's base colour (R244, `vertex_color_tint`;
// gfx::k_spec_scene_vertex_color): true only where the scene holds the colours' table.
[vk::constant_id(244)] const bool k_scene_vertex_color = false;
static const uint k_web_columns = 128u;  // gfx::k_web_columns: C from 0, wrapping
static const uint k_web_rows = 129u;     // gfx::k_web_rows: gamma from 0 to 180 inclusive
// gfx::web_axis_basis, the same arithmetic.
void web_axis_basis(float3 nadir, out float3 e1, out float3 e2) {
  const float3 ref = abs(nadir.x) < 0.9 ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0);
  const float along = ref.x * nadir.x + ref.y * nadir.y + ref.z * nadir.z;
  const float3 p = float3(ref.x - nadir.x * along, ref.y - nadir.y * along,
                          ref.z - nadir.z * along);
  e1 = p / sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
  e2 = float3(nadir.y * e1.z - nadir.z * e1.y, nadir.z * e1.x - nadir.x * e1.z,
              nadir.x * e1.y - nadir.y * e1.x);
}
// The web's share of its peak towards `to_surface` (unit, from the light): γ from the nadir, C
// round it from the C0 axis towards C90 = C0 x nadir, and the image read bilinearly by hand —
// four texel loads, the weights in f32, never a sampler's 8-bit fraction — on its grid, where a
// node is read exactly. brdf_reference.h's `web_attenuation` is the same in double.
float light_web(ResolveLight light, float3 to_surface) {
  const uint word = asuint(light.spot.w);
  const uint slot = (word & 0xffffu) - 1u;
  const float phi = float(word >> 16u) * (6.28318530717958647692 / 65536.0);
  const float3 nadir = normalize(light.direction_type.xyz);
  float3 e1;
  float3 e2;
  web_axis_basis(nadir, e1, e2);
  const float3 c0 = cos(phi) * e1 + sin(phi) * e2;
  const float3 c90 = cross(c0, nadir);
  const float gamma = acos(clamp(dot(to_surface, nadir), -1.0, 1.0));
  float c = atan2(dot(to_surface, c90), dot(to_surface, c0));
  if (c < 0.0) c += 6.28318530717958647692;
  const float u = gamma * (128.0 / 3.14159265358979323846);  // rows, 0 to 128
  const float v = c * (128.0 / 6.28318530717958647692);       // columns, 0 to 128
  const uint r0 = min(uint(u), k_web_rows - 2u);
  const uint j0 = min(uint(v), k_web_columns - 1u);
  const uint j1 = (j0 + 1u) % k_web_columns;
  const float tr = clamp(u - float(r0), 0.0, 1.0);
  const float tc = clamp(v - float(j0), 0.0, 1.0);
  Texture2D<float4> web = g_textures[NonUniformResourceIndex(slot)];
  const float a00 = web.Load(int3(int(j0), int(r0), 0)).r;
  const float a01 = web.Load(int3(int(j1), int(r0), 0)).r;
  const float a10 = web.Load(int3(int(j0), int(r0 + 1u), 0)).r;
  const float a11 = web.Load(int3(int(j1), int(r0 + 1u), 0)).r;
  const float top = a00 + (a01 - a00) * tc;
  const float bottom = a10 + (a11 - a10) * tc;
  return max(top + (bottom - top) * tr, 0.0);
}

// **A lamp's picture** (R459; renderer.md, "A lamp's picture"; gfx::k_spec_scene_lamp_pictures): set
// true by the renderer where a lamp of the scene throws one, so a pipeline made for any other scene
// folds `lamp_picture` and every caller's footprint out.
[vk::constant_id(459)] const bool k_scene_lamp_pictures = false;
static const uint k_lamp_picture_grid = 2u;       // gfx::k_lamp_picture_*
static const uint k_lamp_picture_image = 3u;
static const uint k_lamp_picture_kind_mask = 3u;
static const uint k_lamp_picture_repeat = 4u;

// Mirrors gfx::LampPicture (64 bytes).
struct LampPicture {
  float4 u_axis;        // xyz along the picture's width, w 0.5 / tan(half angle)
  float4 v_axis;        // xyz down the picture
  float4 scale_offset;  // xy widths to periods (a pattern) or UV (an image), zw the drift's fraction
  float open;           // a pattern's lit share of a period
  uint kind;
  uint image;
  uint sampler_slot;
};

// What `light_sample` is asked with beside the light and the point: where the light's record is (its
// picture's lies a whole number of records past it, gfx/lamp_picture.h) and how far the surface moves
// under one step of the asker's grid along each of its two axes, metres, which is what the picture is
// filtered over. Every caller gives it, so none can ask without saying how wide it looks; all three
// are written and read only under `k_scene_lamp_pictures`.
static const uint64_t k_resolve_light_bytes = 64;  // sizeof(gfx::ResolveLight), and LampPicture's
struct LightAsk {
  uint64_t light;
  float3 dp_dx;
  float3 dp_dy;
};
LightAsk light_ask(uint64_t lights, uint index, float3 dp_dx, float3 dp_dy) {
  LightAsk ask;
  ask.light = uint64_t(0);
  ask.dp_dx = float3(0.0);
  ask.dp_dy = float3(0.0);
  if (k_scene_lamp_pictures) {  // the constant's fold takes the address with the rest
    ask.light = lights + uint64_t(index) * k_resolve_light_bytes;
    ask.dp_dx = dp_dx;
    ask.dp_dy = dp_dy;
  }
  return ask;
}

// The lit share of `[x - w/2, x + w/2]` under the pulse of period 1 that is lit where
// `frac(x) < open`: the pulse's integral at the window's ends over its width, exact at every width.
// Past 64 periods the share is `open` to within open (1 - open) / 64, and the window's ends would no
// longer be told apart in f32. brdf_reference.h's `picture_pulse` is the same in double.
float lamp_pulse(float x, float w, float open) {
  if (!(w < 64.0)) return open;
  const float width = max(w, 1e-3);
  const float a = frac(x - 0.5 * width);
  const float b = a + width;
  const float lit = floor(b) * open + min(frac(b), open) - min(a, open);
  return clamp(lit / width, 0.0, 1.0);
}

// The share of the light, each channel in [0, 1], that the lamp's picture lets through towards
// `position`: the slide's plane stands across the light's axis, so a point is met where its ray
// crosses the plane (tangents, not angles), and the asker's two steps are carried onto the plane by
// the projection's own derivative. brdf_reference.h's `picture_attenuation` is the same in double.
float3 lamp_picture(ResolveLight light, LightAsk ask, float3 position) {
  const uint steps = asuint(light.direction_type.w) - 0x3f800000u;
  const LampPicture picture =
      *(LampPicture*)(ask.light + uint64_t(steps) * k_resolve_light_bytes);
  const float3 axis = normalize(light.direction_type.xyz);
  const float3 p = position - light.position_radius.xyz;
  const float ahead = dot(p, axis);
  if (!(ahead > 1e-4 * length(p))) return float3(0.0);  // beside the lamp or behind it: no slide
  const float k = picture.u_axis.w;
  const float2 at = float2(dot(p, picture.u_axis.xyz), dot(p, picture.v_axis.xyz)) * (k / ahead);
  const float2 dx = (k * float2(dot(ask.dp_dx, picture.u_axis.xyz), dot(ask.dp_dx, picture.v_axis.xyz)) -
                     at * dot(ask.dp_dx, axis)) / ahead * picture.scale_offset.xy;
  const float2 dy = (k * float2(dot(ask.dp_dy, picture.u_axis.xyz), dot(ask.dp_dy, picture.v_axis.xyz)) -
                     at * dot(ask.dp_dy, axis)) / ahead * picture.scale_offset.xy;
  const float2 width = abs(dx) + abs(dy);
  const float2 q = at * picture.scale_offset.xy - picture.scale_offset.zw;
  const uint kind = picture.kind & k_lamp_picture_kind_mask;
  if (kind != k_lamp_picture_image) {
    float lit = lamp_pulse(q.x + 0.5 * picture.open, width.x, picture.open);
    if (kind == k_lamp_picture_grid)
      lit *= lamp_pulse(q.y + 0.5 * picture.open, width.y, picture.open);
    return float3(lit);
  }
  float edge = 1.0;
  if ((picture.kind & k_lamp_picture_repeat) == 0u) {
    // The slide's border: dark past it, over the asker's own width.
    const float2 inside =
        clamp((float2(0.5) - abs(q)) / max(width, float2(1e-6)) + 0.5, float2(0.0), float2(1.0));
    edge = inside.x * inside.y;
    if (edge <= 0.0) return float3(0.0);
  }
  const float3 through =
      g_textures[NonUniformResourceIndex(picture.image)]
          .SampleGrad(g_samplers[NonUniformResourceIndex(picture.sampler_slot)], q + 0.5, dx, dy)
          .rgb;
  return through * edge;
}

// The addresses of the scene both integrators read a hit through. One struct instead of eight
// arguments, because the resolve pulls them out of `ResolveParams` and the path tracer out of
// `PathTraceParams` and neither should have to spell the list twice.
struct SceneGeometry {
  uint64_t clusters;           // ClusterDesc[]
  uint64_t mesh;               // MeshDesc[]
  uint64_t triangles;          // uint[]: packed local indices
  uint64_t instances;          // InstanceDesc[]
  uint64_t attributes;         // VertexAttributes[] parallel to vertices; 0 = flat shading
  uint64_t materials;          // ResolveMaterial[]
  uint64_t cluster_materials;  // uint[cluster_count]: material index per cluster
  uint64_t visible;            // uint2[]: the cull pass's visible list; 0 reads {0, index}
  // The deformed **normal** pool, parallel to the position pool and written by the same pass;
  // 0 when the frame carries none, and every shading normal then comes off the rest attribute
  // stream as it always has. That is what keeps every picture of a scene with no morph channels
  // byte-identical (gfx.md, "What happens to the shading normal").
  uint64_t normal_pool;
  // The imported streams (scene.slang, `vertex_extra_word`; roadmap G2): VertexExtra[] parallel to
  // the attributes for its first `extra_vertices`, or 0 when no mesh of the scene carries one,
  // which reads what it always read. A vertex past the count (a terrain ring's slot) has none.
  uint64_t extra;
  uint extra_vertices;
  // The frame's origin (scene.slang): a triangle is fetched into the frame's space, whose origin is
  // the eye, so nothing here forms an absolute position.
  FrameEye eye;
};

struct Surface {
  float3 position;
  float3 normal;     // shading normal: the interpolated vertex normals, or the triangle plane
  float3 geometric;  // the triangle's own plane normal, facing the camera: what a ray offsets by
  float2 uv;
};

// One triangle of the scene, fetched once: three world-space positions and the three scene-wide
// vertex indices they came from, which is what the attributes and the tangent frame index by.
struct TriangleFetch {
  float3 p[3];
  uint local[3];
  // The pool block this triangle's vertices came out of and where they sit in their cluster, so
  // that `surface_at` can read the deformed normals beside the positions. `k_no_pool_slot` for
  // a rigid instance or a cluster the pool had no room for, which is what makes the normal read
  // fall back to the rest attribute stream for exactly the cases the position read does.
  uint pool_base;
  uint pool_local[3];
  // The corners in the mesh's own space as `load_position` gave them: the rest pose for a rigid
  // instance, **the pool's bent corners for a deformed one** (so not a rest pose: a mesh-form
  // projection on a deforming mesh is refused at the load, `gfx::set_projection`). What a material
  // projected by its surface's facing reads (R236, `project_surface`). A reader that never asks
  // costs nothing, since the driver drops a field nothing reads.
  float3 in_mesh[3];
};

float sign_or_one(float v) { return v < 0.0 ? -1.0 : 1.0; }

// Inverse of geometry::encode_normal_oct: two snorm16 in a uint.
float3 decode_normal_oct(uint packed) {
  const float x = float(int(packed << 16) >> 16) / 32767.0;
  const float y = float(int(packed) >> 16) / 32767.0;
  float3 n = float3(x, y, 1.0 - abs(x) - abs(y));
  if (n.z < 0.0) n.xy = float2((1.0 - abs(y)) * sign_or_one(x), (1.0 - abs(x)) * sign_or_one(y));
  return normalize(n);
}

float2 decode_half2(uint packed) { return float2(f16tof32(packed & 0xffffu), f16tof32(packed >> 16)); }

// Inverse of geometry::encode_tangent: the direction octahedrally like a normal, the bitangent's
// sign (glTF's w) in the first snorm16's lowest bit, and w = 0 for the word zero, "no tangent".
float4 decode_tangent(uint packed) {
  if (packed == 0u) return float4(0.0, 0.0, 0.0, 0.0);
  return float4(decode_normal_oct(packed & ~1u), (packed & 1u) != 0u ? -1.0 : 1.0);
}

// Word `word` of scene-wide vertex `vertex`'s imported record (0 the tangent, 1 the second UV, 2
// the colour), or `none` — the record's own "nothing stated" value — where the scene has no
// stream or the vertex lies past it.
uint extra_word(SceneGeometry geo, uint vertex, uint word, uint none) {
  if (geo.extra == 0 || vertex >= geo.extra_vertices) return none;
  return vertex_extra_word(geo.extra, vertex, word);
}

// The vertex colour at `b` of triangle `tri`, linear, which multiplies the material's base colour
// after its texture (R244; docs/subsystems/gfx.md, "A mesh's vertex colour"): white for an instance
// whose mesh carries none, and for a mesh or a vertex the load did not know (a tile's, a ring's).
// The table is domain/gfx/vertex_color.h's, behind the imported stream: the mesh count, a
// `VertexColorRun` a mesh, the colours. By the scene-wide vertex, so a deformed instance takes its
// rest vertices' colours. **Called only under `k_scene_vertex_color`**: with no table there is no
// count to read.
static const uint k_vertex_color_run_words = 4u;
float3 vertex_color_tint(SceneGeometry geo, InstanceDesc instance, TriangleFetch tri, float3 b) {
  uint* words = (uint*)geo.extra;
  const uint table = geo.extra_vertices * k_vertex_extra_words;
  if (instance.mesh >= words[table]) return float3(1.0);
  const uint run = table + 1u + instance.mesh * k_vertex_color_run_words;
  const uint first = words[run];
  const uint count = words[run + 1u];
  const uint at = words[run + 2u];
  const uint stride = words[run + 3u];
  float3 sum = float3(0.0);
  for (uint i = 0; i < 3; ++i) {
    // A vertex under the run's first wraps past its count, so one test holds both ends.
    const uint v = tri.local[i] - first;
    if (v >= count) return float3(1.0);
    const uint c = words[at + v * stride];
    sum += b[i] * float3(float(c & 0xffu), float((c >> 8) & 0xffu), float((c >> 16) & 0xffu));
  }
  return sum / 255.0;
}

// The three vertices of triangle `triangle` of cluster `cluster` under `instance`, in the frame's
// space, whose origin is the eye (`geo.eye`; scene.slang, `instance_point`): positions come off
// the mesh's 16-bit grid, or out of the frame's deformed-vertex pool for a deformed instance
// (load_position), and go into the frame exactly as the rasterizers and the frame's top-level
// structure moved them. No world coordinate is formed (ADR-0053).
//
// `entry` is the **visible index**: the one the pixel's pair was drawn as this frame (the resolve
// reads it out of the view's pair-to-entry table) or the one `hit_visible_entry` found for a ray's
// hit. It is how the pool block is found: the pool is suballocated per frame per visible entry, so
// the same (instance, cluster) pair drawn by two views has two blocks holding the same positions.
// **Or it is no visible index at all**: a hit on a structure of the resident cache comes back marked
// (`k_hit_cached`, scene.slang), names no entry, and has no block (R583).
TriangleFetch fetch_triangle(SceneGeometry geo, InstanceDesc instance, uint entry,
                            uint cluster_index, uint triangle) {
  ClusterDesc* clusters = (ClusterDesc*)geo.clusters;
  uint* triangles = (uint*)geo.triangles;
  MeshDesc* meshes = (MeshDesc*)geo.mesh;
  const MeshDesc mesh = meshes[instance.mesh];
  const ClusterDesc cluster = clusters[cluster_index];
  const uint packed = triangles[cluster.triangle_offset + triangle];
  // A marked index is not one into the pool's table: the instance is rigid or a field at rest, met in
  // its rest pose (R583). An `if`, so that the table's load plainly stands behind the test.
  uint base = k_no_pool_slot;
  if ((entry & k_hit_cached) == 0) base = deform_base(mesh, instance, entry);
  const float3 from_eye = instance_from_eye(instance, geo.eye);
  TriangleFetch fetched;
  fetched.pool_base = base;
  for (uint i = 0; i < 3; ++i) {
    const uint local = (packed >> (8 * i)) & 0xff;
    fetched.local[i] = cluster.vertex_offset + local;
    fetched.pool_local[i] = local;
    fetched.in_mesh[i] = load_position(mesh, base, cluster.vertex_offset, local);
    fetched.p[i] = instance_point(instance, from_eye, fetched.in_mesh[i]);
  }
  return fetched;
}

// Position, shading normal, geometric normal, and UV at barycentrics `b` of a fetched triangle.
// `towards` is the point the geometric normal is turned towards — the camera in the resolve, the
// ray's origin in the path tracer — so that offsetting a ray along it always leaves the surface
// on the side the ray came from.
Surface surface_at(SceneGeometry geo, InstanceDesc instance, TriangleFetch tri, float3 b,
                   float3 towards) {
  Surface s;
  s.position = b.x * tri.p[0] + b.y * tri.p[1] + b.z * tri.p[2];
  s.geometric = normalize(cross(tri.p[1] - tri.p[0], tri.p[2] - tri.p[0]));
  if (dot(s.geometric, towards - s.position) < 0.0) s.geometric = -s.geometric;
  if (geo.attributes != 0) {
    VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
    const VertexAttributes a0 = attributes[tri.local[0]];
    const VertexAttributes a1 = attributes[tri.local[1]];
    const VertexAttributes a2 = attributes[tri.local[2]];
    // The three vertex normals: the **deformed** ones out of the frame's normal pool when this
    // triangle came out of a pool block and the frame carries one, and the rest ones off the
    // attribute stream otherwise. The branch is on an address that is zero for every scene with
    // no morph channels, so a picture that had no normal pool reads exactly the instructions it
    // always read.
    float3 n0 = decode_normal_oct(a0.normal_oct);
    float3 n1 = decode_normal_oct(a1.normal_oct);
    float3 n2 = decode_normal_oct(a2.normal_oct);
    if (geo.normal_pool != 0 && tri.pool_base != k_no_pool_slot) {
      n0 = load_pool_normal(geo.normal_pool, tri.pool_base, tri.pool_local[0], n0);
      n1 = load_pool_normal(geo.normal_pool, tri.pool_base, tri.pool_local[1], n1);
      n2 = load_pool_normal(geo.normal_pool, tri.pool_base, tri.pool_local[2], n2);
    }
    const float3 n = b.x * n0 + b.y * n1 + b.z * n2;
    s.normal = transform_normal(instance, n);
    s.uv = b.x * decode_half2(a0.uv_half2) + b.y * decode_half2(a1.uv_half2) + b.z * decode_half2(a2.uv_half2);
  } else {
    s.normal = s.geometric;  // two-sided flat shading
    s.uv = float2(0.0, 0.0);
  }
  return s;
}

// **How far a ray leaves a surface**, along its geometric normal, before it looks for anything:
// `floor` world units plus `steps` steps of the surface's **own** 16-bit position grid, through its
// instance's largest scale (docs/subsystems/renderer.md, "Shadows").
//
// Both integrators rebuild a surface point off that grid (`fetch_triangle`), and the acceleration
// structures hold the float positions it was rounded from, half a step away on each axis at most,
// so at most √3/2 of a step along any normal: a ray started on the rebuilt surface can start behind
// the one it is traced against and hit its own triangle. That gap is a property of the receiver's
// mesh — 0.06 mm on a 4 m wall of the ashlar kit, 7.8 cm on the 5 km terrain it stands on — and
// the offset follows it, where it used to be a thousandth of the *scene's* radius: 4.1 m in that
// scene, which put every ray from the sand above every wall. `floor` is what is left, the float
// arithmetic of a position that far from the origin, which the renderer sizes from the scene's
// bounds (`renderer::FrameLighting`). A deformed instance's positions come out of the pool the
// structures were built from, so it needs no grid term; it gets its rest mesh's anyway, which only
// moves its rays a grid step further out, and covers a cluster the pool had no room for, which
// both read at rest.
float ray_offset(SceneGeometry geo, InstanceDesc instance, float floor, float steps) {
  MeshDesc* meshes = (MeshDesc*)geo.mesh;
  return floor + steps * meshes[instance.mesh].quant.w * instance.scale_max;
}

// ---- where a pixel meets its triangle ------------------------------------------------------------
//
// **The resolve's reconstruction** (docs/subsystems/gfx.md, "Where a pixel meets its triangle"). A
// rasterized pixel has no barycentrics of its own — the visibility buffer holds an id and a depth —
// so they are recovered by putting the triangle back through the view-projection the rasterizer
// drew it with and asking where the ray through the pixel's centre meets its plane.
//
// In clip space, and **without a divide by w** (2D homogeneous rasterization, Olano and Greer 1997).
// The corners' clip-space (x, y, w) are three vectors from the eye, and the pixel's centre is the
// direction p = (ndc.x, ndc.y, 1) in the same space; the point of the triangle's plane on that line
// is sum b_i c_i with
//
//   b_i = e_i / E,   e_i = dot(c_j x c_k, p)   (i, j, k in turn),   E = e_0 + e_1 + e_2,
//
// because sum e_i c_i = det(c_0, c_1, c_2) p. Clip space is an affine image of the world, so these
// are the barycentrics of the triangle's own corners: the ray against the plane, exactly, for every
// triangle the rasterizer can draw — one with a corner behind the camera, or on its plane, included.
//
// Until 2026-10-03 the corners were divided by w and the barycentrics taken in screen space, then
// **clamped into [0, 1] there** and only then made perspective-correct. The divide is not wrong by
// itself — a screen barycentric times 1/w_i is e_i up to a factor all three share, for any w that
// is not zero — but the clamp was: on a triangle whose corners have w of both signs, a pixel the
// triangle covers has screen barycentrics outside [0, 1], so the clamp moved its point onto an edge
// metres from where it looks. And the divide loses everything as w goes to zero, where a corner
// lands at infinity. The derivatives below never clamped, which is why they were right where the
// point was not.
//
// Their change per pixel is exact too: e and E are linear in p, so db_i/dp = (n_i - b_i N) / E with
// n_i = c_j x c_k and N = sum n_i, and p moves by (2 / width, -2 / height) a pixel — the viewport
// the rasterizer drew with, flipped in y.
//
// **Measured from the eye.** (Since ADR-0053 the corners are already in the frame's space, whose
// origin is the eye, and `eye` is the view's eye in it - zero for the renderer's views - so the
// subtraction below is exact and the "world position" is the frame-space one; what follows is why it
// was written this way when the corners were world coordinates, and still holds for a test that
// draws in the world's own frame.) The corners go in as their differences from the eye, through the
// matrix's linear part alone (a w of zero drops its translation column): that column is the eye's
// world position through the matrix, a number the size of the camera's distance from the origin,
// and a corner put through the whole matrix carries its rounding — millimetres of the corner fifty
// kilometres out, and different at every step the camera takes. The difference of two floats that
// close together is exact, and everything after it is on numbers the size of the triangle's
// distance from the eye. The point comes out the same way, as `from_eye`, which the view vector and
// the air's distance read as it is; the world position is `eye + from_eye`, one rounding at the
// end, which only a reader that needs the world (the lights, the shadows, the ground's detail) pays.
// `eye` must be the point the matrix's translation was made from (`ResolveParams::camera`).

// What the resolve takes at a pixel of a fetched triangle.
struct ScreenBarycentrics {
  // Where the pixel centre's ray meets the triangle — **moved onto it** when the ray lands outside:
  // a negative barycentric is zeroed and the rest renormalized. That happens where the rasterizer
  // drew a centre within its sub-pixel snap of an edge from the triangle across it, and the point
  // is then on that edge, a snap's worth of the footprint from where the ray meets the plane (past
  // a corner, the corner). A ray parallel to the plane — a triangle exactly edge-on, which only the
  // snap draws — is the same rule on the edge functions themselves, and with nothing on either side
  // of zero the centroid.
  float3 b;
  // The unclamped barycentrics' change per pixel along the picture's x and y (y down). Zero where
  // the ray is parallel to the plane.
  float3 db_dx;
  float3 db_dy;
};

ScreenBarycentrics screen_barycentrics(TriangleFetch tri, float2 pixel_center,
                                       column_major float4x4 view_proj, float3 eye, uint width,
                                       uint height) {
  // x, y and w: a pixel's ray is fixed by x / w and y / w, and z says nothing about where it goes.
  // Each corner from the eye, through the linear part: the clip-space position less the eye's.
  float3 c[3];
  for (uint i = 0; i < 3; ++i)
    c[i] = mul(view_proj, float4(tri.p[i] - eye, 0.0)).xyw;
  const float2 ndc_per_pixel = float2(2.0 / float(width), -2.0 / float(height));
  const float3 p = float3(pixel_center * ndc_per_pixel + float2(-1.0, 1.0), 1.0);
  const float3 n0 = cross(c[1], c[2]);
  const float3 n1 = cross(c[2], c[0]);
  const float3 n2 = cross(c[0], c[1]);
  const float3 e = float3(dot(n0, p), dot(n1, p), dot(n2, p));
  const float plane = e.x + e.y + e.z;
  ScreenBarycentrics s;
  // e / E, clamped, without dividing by E: the edge functions on E's side of zero, the others
  // zeroed, over their sum.
  const float3 inside = max(plane < 0.0 ? -e : e, 0.0);
  const float total = inside.x + inside.y + inside.z;
  s.b = total > 0.0 ? inside / total : float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
  s.db_dx = float3(0.0, 0.0, 0.0);
  s.db_dy = float3(0.0, 0.0, 0.0);
  if (plane != 0.0) {
    const float3 b = e / plane;
    const float3 nx = float3(n0.x, n1.x, n2.x);
    const float3 ny = float3(n0.y, n1.y, n2.y);
    s.db_dx = (nx - b * (nx.x + nx.y + nx.z)) * (ndc_per_pixel.x / plane);
    s.db_dy = (ny - b * (ny.x + ny.y + ny.z)) * (ndc_per_pixel.y / plane);
  }
  return s;
}

// The surface a pixel shows: its triangle fetched, its barycentrics (`screen_barycentrics`), and
// everything interpolated at them (`surface_at`). `from_eye` is the point less `camera`, made from
// the corners less `camera`, which is what the view vector and the air's distance are taken from;
// the surface's position in the frame is `camera + from_eye`, which for the renderer's views,
// whose `camera` is zero, is `from_eye` itself.
//
// **The triangle and its barycentrics are kept** (`tri`, `at`; R148, renderer.md, "What the resolve
// costs, term by term"): everything the resolve takes from the pixel's triangle after the surface —
// the UV's derivatives, the footprint on the ground, the tangent frame, the normal's variance — is
// arithmetic on these two, and until R148 each of those fetched the triangle again and put its
// corners through the matrix again: up to five fetches and four sets of barycentrics a pixel, in
// branches the driver's compiler does not merge. The `_at` forms below take the kept pair; the forms
// without it compute their own, for a caller with one use (the water, the half pass, the probes).
Surface reconstruct_screen_kept(SceneGeometry geo, InstanceDesc instance, uint entry,
                               uint cluster_index, uint triangle, float2 pixel_center,
                               column_major float4x4 view_proj, float3 camera, uint width,
                               uint height, out float3 from_eye, out TriangleFetch tri,
                               out ScreenBarycentrics at) {
  tri = fetch_triangle(geo, instance, entry, cluster_index, triangle);
  at = screen_barycentrics(tri, pixel_center, view_proj, camera, width, height);
  Surface surface = surface_at(geo, instance, tri, at.b, camera);
  from_eye = at.b.x * (tri.p[0] - camera) + at.b.y * (tri.p[1] - camera) +
             at.b.z * (tri.p[2] - camera);
  surface.position = camera + from_eye;
  return surface;
}

Surface reconstruct_screen(SceneGeometry geo, InstanceDesc instance, uint entry,
                          uint cluster_index, uint triangle, float2 pixel_center,
                          column_major float4x4 view_proj, float3 camera, uint width,
                          uint height, out float3 from_eye) {
  TriangleFetch tri;
  ScreenBarycentrics at;
  return reconstruct_screen_kept(geo, instance, entry, cluster_index, triangle, pixel_center,
                                 view_proj, camera, width, height, from_eye, tri, at);
}

// The UV's derivatives across the screen at `pixel_center`, taken from the triangle itself rather
// than from neighbouring fragments (docs/subsystems/texture.md, "Mip selection without quads").
// A visibility-buffer resolve is a fullscreen pass: the 2x2 quad a derivative instruction would
// difference holds pixels of *other* triangles wherever an edge crosses it — often other meshes,
// other UV islands — so ddx(uv) there is garbage and a texture fetch picks a level from it. The
// triangle's own derivatives are exact: uv = sum b_i uv_i, so duv = sum db_i uv_i, with the
// barycentrics' derivatives `screen_barycentrics` gives. They sum to zero, so the UVs enter as
// edges from the first, which keeps a UV a thousand tiles out as sharp as one at the origin.
// Zero for a triangle with no attributes or one seen exactly edge-on, which SampleGrad reads as
// level 0.
void screen_uv_gradients_at(SceneGeometry geo, TriangleFetch tri, ScreenBarycentrics s,
                            out float2 duv_dx, out float2 duv_dy) {
  duv_dx = float2(0.0, 0.0);
  duv_dy = float2(0.0, 0.0);
  if (geo.attributes == 0) return;
  VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
  const float2 uv0 = decode_half2(attributes[tri.local[0]].uv_half2);
  const float2 e1 = decode_half2(attributes[tri.local[1]].uv_half2) - uv0;
  const float2 e2 = decode_half2(attributes[tri.local[2]].uv_half2) - uv0;
  duv_dx = s.db_dx.y * e1 + s.db_dx.z * e2;
  duv_dy = s.db_dy.y * e1 + s.db_dy.z * e2;
}
void screen_uv_gradients(SceneGeometry geo, TriangleFetch tri, float2 pixel_center,
                         column_major float4x4 view_proj, float3 eye, uint width, uint height,
                         out float2 duv_dx, out float2 duv_dy) {
  duv_dx = float2(0.0, 0.0);
  duv_dy = float2(0.0, 0.0);
  if (geo.attributes == 0) return;
  screen_uv_gradients_at(geo, tri,
                         screen_barycentrics(tri, pixel_center, view_proj, eye, width, height),
                         duv_dx, duv_dy);
}

// The surface point's world-space change per pixel along the screen's two axes at `pixel_center`:
// `screen_uv_gradients` with the triangle's positions in place of its UVs — the barycentrics'
// derivatives times the three corners. It is the footprint the ground's detail is filtered by
// (ground_detail.slang), from the triangle alone for the reason the UV derivatives are: the 2x2
// quad a derivative instruction would difference straddles other triangles in a fullscreen pass.
// Zero for a triangle seen exactly edge-on, which reads as a footprint of nothing: the unfiltered
// detail.
void screen_position_gradients_at(TriangleFetch tri, ScreenBarycentrics s, out float3 dp_dx,
                                  out float3 dp_dy) {
  // The derivatives sum to zero, so the corners enter as edges from the first: a terrain's corners
  // are thousands of metres from the origin and their differences are what the answer is made of.
  const float3 e1 = tri.p[1] - tri.p[0];
  const float3 e2 = tri.p[2] - tri.p[0];
  dp_dx = s.db_dx.y * e1 + s.db_dx.z * e2;
  dp_dy = s.db_dy.y * e1 + s.db_dy.z * e2;
}
void screen_position_gradients(TriangleFetch tri, float2 pixel_center,
                               column_major float4x4 view_proj, float3 eye, uint width,
                               uint height, out float3 dp_dx, out float3 dp_dy) {
  screen_position_gradients_at(
      tri, screen_barycentrics(tri, pixel_center, view_proj, eye, width, height), dp_dx, dp_dy);
}

// Normal derivatives use the same analytic barycentrics, never a fullscreen quad that straddles
// triangles. Differentiate normalization after the instance's cofactor transform; this also
// handles nonuniform scale and deformed normals. The 2021 projected-space kernel is bounded.
float screen_geometric_alpha2_at(SceneGeometry geo, InstanceDesc instance, TriangleFetch tri,
                                 ScreenBarycentrics s) {
  if (geo.attributes == 0) return 0.0;
  VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
  const float3 c0 = float3(instance.rows[0].x, instance.rows[1].x, instance.rows[2].x);
  const float3 c1 = float3(instance.rows[0].y, instance.rows[1].y, instance.rows[2].y);
  const float3 c2 = float3(instance.rows[0].z, instance.rows[1].z, instance.rows[2].z);
  float3 normals[3];
  [unroll] for (uint i = 0; i < 3; ++i) {
    float3 n = decode_normal_oct(attributes[tri.local[i]].normal_oct);
    if (geo.normal_pool != 0 && tri.pool_base != k_no_pool_slot)
      n = load_pool_normal(geo.normal_pool, tri.pool_base, tri.pool_local[i], n);
    normals[i] = cross(c1, c2) * n.x + cross(c2, c0) * n.y + cross(c0, c1) * n.z;
  }
  const float3 mean = s.b.x * normals[0] + s.b.y * normals[1] + s.b.z * normals[2];
  const float len = length(mean);
  if (len < 1e-8) return 0.18;
  const float3 n = mean / len;
  const float3 dx = s.db_dx.y * (normals[1] - normals[0]) + s.db_dx.z * (normals[2] - normals[0]);
  const float3 dy = s.db_dy.y * (normals[1] - normals[0]) + s.db_dy.z * (normals[2] - normals[0]);
  return brdf_geometric_alpha2((dx - n * dot(n, dx)) / len, (dy - n * dot(n, dy)) / len);
}

// The hit triangle's tangent frame, from its own positions and UVs: with dp1 = T du1 + B dv1 and
// dp2 = T du2 + B dv2, the two edge deltas and the two UV deltas solve for T and B, which are
// then Gram-Schmidt orthonormalized against the shading normal so the frame is orthonormal and
// keeps the UV parameterization's handedness (a mirrored UV island gives a mirrored bitangent,
// which is what a normal map authored on it expects). **The bitangent is turned over**, -dP/dv:
// a normal map's +Y is up the image and v runs down it (glTF 2.0's top-left UV origin), which is
// the convention of every map the engine draws — glTF's, `engine-content matgen`'s and the
// material pack's — and the frame an exporter writes into a glTF file's TANGENT for an unmirrored
// island (roadmap G2; docs/experiments/tangent-space-convention.md). The positions are the ones
// the surface was interpolated from, so the frame is in world space like the normal it perturbs
// and an instance's scale or rotation carries into it — and a deformed instance's are its pool's,
// so its frame follows its skin. Returns false when there is no frame to build — no vertex
// attributes, or a triangle whose UV area is degenerate, seam-collapsed or simply absent — and
// the caller then leaves the normal alone rather than perturbing it by a frame it invented.
//
// **The author's frame first** (roadmap G2; docs/subsystems/gfx.md, "The author's tangent frame"):
// where the scene carries imported streams, the instance is rigid and all three corners have a
// tangent, the frame is the asset's — the three tangents interpolated at `b`, through the
// instance's linear part, made orthogonal to the shading normal, and the bitangent
// `cross(normal, tangent) * w` exactly as glTF defines it. That is the frame a normal map baked
// against the asset's tangents (MikkTSpace) expects: smooth across the vertices where the derived
// one is flat across each triangle, and with the handedness the file states. The normal is the
// outward one (`transform_normal`) and the tangent the asset's moved by the linear part, so under a
// mirroring instance `cross(normal, tangent)` is the mirror image of the asset's bitangent turned
// over: the product takes the instance's handedness too (`instance_handedness`; R202,
// docs/subsystems/gfx.md, "A mirroring instance"). The derived frame below needs none, since its
// bitangent comes from the positions and only its length is taken against the normal. A corner
// without a tangent sends the triangle to the derived frame below, and so does a
// **deformed** instance (`deform` not `k_invalid_deform`): its stream holds rest tangents, which
// no bone has turned — a 90 degree bend leaves the rest tangent along the new normal — and no
// deformed tangent is carried, so the frame derived from the deformed positions is the one that
// follows the surface.
bool tangent_frame(SceneGeometry geo, InstanceDesc instance, TriangleFetch tri, float3 b,
                   float3 normal, out float3 tangent, out float3 bitangent) {
  tangent = float3(1.0, 0.0, 0.0);
  bitangent = float3(0.0, 0.0, 1.0);
  if (geo.attributes == 0) return false;
  if (geo.extra != 0 && instance.deform == k_invalid_deform) {
    const float4 t0 = decode_tangent(extra_word(geo, tri.local[0], 0, 0u));
    const float4 t1 = decode_tangent(extra_word(geo, tri.local[1], 0, 0u));
    const float4 t2 = decode_tangent(extra_word(geo, tri.local[2], 0, 0u));
    if (t0.w != 0.0 && t1.w != 0.0 && t2.w != 0.0) {
      float3 t = instance_direction(instance, b.x * t0.xyz + b.y * t1.xyz + b.z * t2.xyz);
      t -= normal * dot(normal, t);
      const float t_length = length(t);
      if (t_length >= 1e-12) {
        tangent = t / t_length;
        const float w = b.x * t0.w + b.y * t1.w + b.z * t2.w;
        bitangent = cross(normal, tangent) * ((w < 0.0 ? -1.0 : 1.0) * instance_handedness(instance));
        return true;
      }
    }
  }
  VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
  float2 uv[3];
  for (uint i = 0; i < 3; ++i)
    uv[i] = decode_half2(attributes[tri.local[i]].uv_half2);
  const float3 edge1 = tri.p[1] - tri.p[0];
  const float3 edge2 = tri.p[2] - tri.p[0];
  const float2 duv1 = uv[1] - uv[0];
  const float2 duv2 = uv[2] - uv[0];
  const float area = duv1.x * duv2.y - duv2.x * duv1.y;
  if (abs(area) < 1e-12) return false;  // degenerate UVs: no frame, no perturbation
  const float r = 1.0 / area;
  float3 t = (edge1 * duv2.y - edge2 * duv1.y) * r;
  float3 b = (edge2 * duv1.x - edge1 * duv2.x) * r;
  t -= normal * dot(normal, t);
  const float t_length = length(t);
  if (t_length < 1e-12) return false;
  tangent = t / t_length;
  b -= normal * dot(normal, b) + tangent * dot(tangent, b);
  const float b_length = length(b);
  if (b_length < 1e-12) return false;
  bitangent = b * (-1.0 / b_length);
  return true;
}

// The material of a hit: the cluster's entry of the table plus the instance's base.
ResolveMaterial material_of(SceneGeometry geo, InstanceDesc instance, uint cluster_index) {
  ResolveMaterial* materials = (ResolveMaterial*)geo.materials;
  uint* cluster_materials = (uint*)geo.cluster_materials;
  return materials[cluster_materials[cluster_index] + instance.material_base];
}

// A material's factors after its textures: the albedo texture multiplies the base color, and a
// glTF metallic-roughness map multiplies both factors out of G and B. Sampled at level 0, which
// is what a compute stage with no derivatives can do (the reference path tracer) and all a texture
// decoded at one level has; the resolve samples a mipmapped material through
// `sample_material_grad` below.
struct MaterialSample {
  float3 albedo;
  float roughness;
  float metallic;
  float3 emissive;
  // The metallic-roughness map's alpha, 1 without the map: a `k_material_ground_detail` material's
  // sand share, which its detail is weighted by. Every other material ignores it (glTF gives the
  // map's alpha no meaning, and an image without one reads 1).
  float detail_mask;
  bool normal_filter;
};

//
// The emissive factor is multiplied by the emissive texture where the material has one — sRGB
// colour, so it samples linear — and the sum is **radiance leaving the surface**, which both
// integrators add as it is: the resolve to the pixel, the path tracer wherever a ray lands on it
// (docs/subsystems/renderer.md, "Materials").
MaterialSample sample_material_plain(ResolveMaterial material, float2 uv) {
  MaterialSample sampled;
  sampled.normal_filter = (material.flags & k_material_normal_variance) != 0;
  sampled.albedo = material.albedo.rgb;
  if (material.albedo_texture != k_no_texture) {
    sampled.albedo *= g_textures[NonUniformResourceIndex(material.albedo_texture)]
                          .SampleLevel(g_samplers[NonUniformResourceIndex(material.sampler)], uv, 0)
                          .rgb;
  }
  sampled.roughness = material.albedo.w;
  sampled.metallic = material.emissive.w;
  sampled.detail_mask = 1.0;
  if (material.metallic_roughness_texture != k_no_texture) {
    const uint s = slot_sampler(material, material.samplers_mr_normal, 0);
    const float4 mr = g_textures[NonUniformResourceIndex(material.metallic_roughness_texture)]
                          .SampleLevel(g_samplers[NonUniformResourceIndex(s)], uv, 0);
    sampled.roughness *= mr.g;
    sampled.metallic *= mr.b;
    sampled.detail_mask = mr.a;
  }
  sampled.emissive = material.emissive.rgb;
  if (material.emissive_texture != k_no_texture) {
    const uint s = slot_sampler(material, material.samplers_occlusion_emissive, 16);
    sampled.emissive *= g_textures[NonUniformResourceIndex(material.emissive_texture)]
                            .SampleLevel(g_samplers[NonUniformResourceIndex(s)], uv, 0)
                            .rgb;
  }
  return sampled;
}

// `sample_material` for the resolve, which knows the UV's derivatives (`screen_uv_gradients`): a
// material whose textures are the content build's mipmapped ones samples them at the level and
// with the anisotropy those derivatives select; every other material is exactly
// `sample_material`, level 0, the reads it always made.
MaterialSample sample_material_plain_grad(ResolveMaterial material, float2 uv, float2 duv_dx,
                                          float2 duv_dy) {
  if ((material.flags & k_material_mipped) == 0) return sample_material_plain(material, uv);
  MaterialSample sampled;
  sampled.normal_filter = (material.flags & k_material_normal_variance) != 0;
  sampled.albedo = material.albedo.rgb;
  if (material.albedo_texture != k_no_texture) {
    sampled.albedo *= g_textures[NonUniformResourceIndex(material.albedo_texture)]
                          .SampleGrad(g_samplers[NonUniformResourceIndex(material.sampler)], uv,
                                      duv_dx, duv_dy)
                          .rgb;
  }
  sampled.roughness = material.albedo.w;
  sampled.metallic = material.emissive.w;
  sampled.detail_mask = 1.0;
  if (material.metallic_roughness_texture != k_no_texture) {
    const uint s = slot_sampler(material, material.samplers_mr_normal, 0);
    const float4 mr =
        g_textures[NonUniformResourceIndex(material.metallic_roughness_texture)].SampleGrad(
            g_samplers[NonUniformResourceIndex(s)], uv, duv_dx, duv_dy);
    sampled.roughness *= mr.g;
    sampled.metallic *= mr.b;
    sampled.detail_mask = mr.a;
  }
  if ((material.flags & k_material_normal_variance) != 0 &&
      material.normal_texture != k_no_texture) {
    const uint s = slot_sampler(material, material.samplers_mr_normal, 16);
    const float loss = g_textures[NonUniformResourceIndex(material.normal_texture + 1u)].SampleGrad(
        g_samplers[NonUniformResourceIndex(s)], uv, duv_dx, duv_dy).r;
    sampled.roughness = brdf_filter_roughness(
        sampled.roughness, brdf_normal_variance(loss, material.normal_scale), 0.0);
  }
  sampled.emissive = material.emissive.rgb;
  if (material.emissive_texture != k_no_texture) {
    const uint s = slot_sampler(material, material.samplers_occlusion_emissive, 16);
    sampled.emissive *= g_textures[NonUniformResourceIndex(material.emissive_texture)]
                            .SampleGrad(g_samplers[NonUniformResourceIndex(s)], uv, duv_dx, duv_dy)
                            .rgb;
  }
  return sampled;
}

// The material's ambient occlusion at `uv`: glTF's `1 + strength * (texel.r - 1)`, and exactly 1
// for a material with no occlusion map. **The resolve's alone**, and only ever a factor on its
// indirect term (the sky-and-ground hemisphere today, Phase 2's indirect lighting when it
// exists): an occlusion map is a baked estimate of how much of the hemisphere a point sees, which
// is what direct light's shadows and a path tracer's bounces already compute, so applying it to
// either would count the same occlusion twice (docs/subsystems/texture.md, "Occlusion").
float sample_occlusion_plain(ResolveMaterial material, float2 uv, float2 duv_dx, float2 duv_dy) {
  if (material.occlusion_texture == k_no_texture) return 1.0;
  const uint s = slot_sampler(material, material.samplers_occlusion_emissive, 0);
  float texel;
  if ((material.flags & k_material_mipped) != 0) {
    texel = g_textures[NonUniformResourceIndex(material.occlusion_texture)]
                .SampleGrad(g_samplers[NonUniformResourceIndex(s)], uv, duv_dx, duv_dy)
                .r;
  } else {
    texel = g_textures[NonUniformResourceIndex(material.occlusion_texture)]
                .SampleLevel(g_samplers[NonUniformResourceIndex(s)], uv, 0)
                .r;
  }
  return 1.0 + material.occlusion_strength * (texel - 1.0);
}

// A normal-map texel to the tangent-space vector, before `normal_scale`: xyz remapped from 0..1,
// or — for a two-channel map, which the content build stores as BC5 and which samples blue as
// zero — x and y remapped and z rebuilt as the unit vector's third component.
float3 normal_map_vector(ResolveMaterial material, float4 texel) {
  if ((material.flags & k_material_normal_rg) == 0) return texel.xyz * 2.0 - 1.0;
  const float2 xy = texel.xy * 2.0 - 1.0;
  return float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
}

// The normal map: a UNORM texture whose xyz are a unit vector remapped to 0..1 in the triangle's
// own tangent frame. `normal_scale` widens or flattens the tangential part before the vector is
// renormalized, so 0 gives the interpolated normal back exactly.
float3 apply_normal_map_plain(ResolveMaterial material, float2 uv, float3 normal, float3 tangent,
                              float3 bitangent) {
  const uint s = slot_sampler(material, material.samplers_mr_normal, 16);
  float3 tangent_normal = normal_map_vector(
      material, g_textures[NonUniformResourceIndex(material.normal_texture)].SampleLevel(
                    g_samplers[NonUniformResourceIndex(s)], uv, 0));
  tangent_normal.xy *= material.normal_scale;
  const float length_sq = dot(tangent_normal, tangent_normal);
  if (length_sq <= 1e-12) return normal;
  tangent_normal *= rsqrt(length_sq);
  return normalize(tangent * tangent_normal.x + bitangent * tangent_normal.y +
                   normal * tangent_normal.z);
}

// `apply_normal_map` with the UV's derivatives, as `sample_material_grad` is to `sample_material`.
float3 apply_normal_map_plain_grad(ResolveMaterial material, float2 uv, float2 duv_dx,
                                   float2 duv_dy, float3 normal, float3 tangent, float3 bitangent) {
  if ((material.flags & k_material_mipped) == 0) {
    return apply_normal_map_plain(material, uv, normal, tangent, bitangent);
  }
  const uint s = slot_sampler(material, material.samplers_mr_normal, 16);
  float3 tangent_normal = normal_map_vector(
      material, g_textures[NonUniformResourceIndex(material.normal_texture)].SampleGrad(
                    g_samplers[NonUniformResourceIndex(s)], uv, duv_dx, duv_dy));
  tangent_normal.xy *= material.normal_scale;
  const float length_sq = dot(tangent_normal, tangent_normal);
  if (length_sq <= 1e-12) return normal;
  tangent_normal *= rsqrt(length_sq);
  return normalize(tangent * tangent_normal.x + bitangent * tangent_normal.y +
                   normal * tangent_normal.z);
}

#ifdef MATERIAL_STOCHASTIC
// ---- Stochastic mesh materials (R131) -----------------------------------------------------------
// A material flagged `k_material_stochastic` reads every map at three tiles of the hex lattice in
// its own UV plane (hex_lattice.slang, the terrain's R96 lattice and operator, shared): each tile
// its own random offset, the UV derivatives turned with the tile, and the colour and roughness
// blended by the variance-preserving operator about the material's means, so one small PBR set
// over a 40 m cliff stops repeating without washing out (renderer.md, "Stochastic mesh
// materials"). The lattice is a function of the UV alone — the mesh's own coordinate, never a
// world position — so every frame, view and cut reads the same tiles. Offsets only: a mesh
// material takes no turn, so a bedded or streaked set keeps its direction.
//
// The means (gfx::set_stochastic): `uv_offset.z`'s bits, four bytes of the square root of the
// linear mean colour's r, g, b and the mean roughness, factors included. That word is an
// alpha-tested material's cutoff, so the flag is refused on one (the helper refuses it, and this
// test reads it as plain if a row carried both); a water or terrain root's `uv_offset` is theirs too.
bool material_stochastic(ResolveMaterial material) {
  return (material.flags & k_material_stochastic) != 0 &&
         (material.flags & (k_material_masked | k_material_water | 512u)) == 0;
}

float4 material_stochastic_means(ResolveMaterial material) {
  const uint w = asuint(material.uv_offset.z);
  const float4 root = float4(float(w & 0xffu), float((w >> 8) & 0xffu), float((w >> 16) & 0xffu),
                             float(w >> 24)) * (1.0 / 255.0);
  return root * root;
}

// The lattice at a UV (in repeats, after the material's transform). The skew of a UV point is
// split into its floor and fraction in floats: a mesh's UVs are small numbers of repeats.
HexTiles material_hex(float2 uv) {
  const float2 t = float2((97.0 / 28.0) * uv.x - 2.0 * uv.y, 4.0 * uv.y);
  const float2 whole = floor(t);
  return hex_tiles(uint(int(whole.x)), uint(int(whole.y)), t - whole,
                   hex_hash(0x6d657368u ^ 0x9e3779b9u), 0.0);
}

// `sample_material_grad` at the three tiles. The colour and roughness blend about the material's
// means; metallic, emissive and the detail mask are the tiles' weighted mean (no mean is carried
// for them, and a rock's metallic is a constant 0). As the terrain does (R97), each tile's
// roughness is read unwidened and the normal-variance widening applied once to the blend.
MaterialSample sample_material_stochastic(ResolveMaterial material, float2 uv, float2 duv_dx,
                                          float2 duv_dy, bool filtered) {
  const HexTiles hex = material_hex(uv);
  const bool grads = filtered && (material.flags & k_material_mipped) != 0;
  const bool variance = grads && (material.flags & k_material_normal_variance) != 0 &&
                        material.normal_texture != k_no_texture;
  ResolveMaterial plain = material;
  plain.flags &= ~(k_material_stochastic | k_material_normal_variance);
  const uint normal_slot = slot_sampler(material, material.samplers_mr_normal, 16);
  float3 c[3];
  float r[3];
  float loss = 0.0;
  MaterialSample sampled;
  sampled.normal_filter = (material.flags & k_material_normal_variance) != 0;
  sampled.metallic = 0.0;
  sampled.emissive = float3(0.0);
  sampled.detail_mask = 0.0;
  [unroll] for (uint k = 0; k < 3; ++k) {
    const float2 p = uv + hex.shift[k];
    const float2 dx = hex_turn(hex, k, duv_dx);
    const float2 dy = hex_turn(hex, k, duv_dy);
    const MaterialSample s =
        grads ? sample_material_plain_grad(plain, p, dx, dy) : sample_material_plain(plain, p);
    if (variance)
      loss += hex.weight[k] *
              g_textures[NonUniformResourceIndex(material.normal_texture + 1u)]
                  .SampleGrad(g_samplers[NonUniformResourceIndex(normal_slot)], p, dx, dy)
                  .r;
    c[k] = s.albedo;
    r[k] = s.roughness;
    sampled.metallic += hex.weight[k] * s.metallic;
    sampled.emissive += hex.weight[k] * s.emissive;
    sampled.detail_mask += hex.weight[k] * s.detail_mask;
  }
  const float4 means = material_stochastic_means(material);
  sampled.albedo = saturate(hex_blend(hex, means.rgb, c[0], c[1], c[2]));
  sampled.roughness =
      saturate(hex_blend(hex, float3(means.a), float3(r[0]), float3(r[1]), float3(r[2])).x);
  if (loss > 0.0)
    sampled.roughness = brdf_filter_roughness(
        sampled.roughness, brdf_normal_variance(loss, material.normal_scale), 0.0);
  return sampled;
}

// The normal map at the three tiles: each tile's slope pair (x/z, y/z) turned with its tile and
// blended about zero, the mean slope of any tileable height field, by the same operator — so the
// relief keeps its strength where the weights fall between tiles instead of flattening there —
// then scaled and rebuilt as `apply_normal_map` builds one (for a single tile the two agree).
float3 apply_normal_map_stochastic(ResolveMaterial material, float2 uv, float2 duv_dx,
                                   float2 duv_dy, bool filtered, float3 normal, float3 tangent,
                                   float3 bitangent) {
  const HexTiles hex = material_hex(uv);
  const bool grads = filtered && (material.flags & k_material_mipped) != 0;
  const uint s = slot_sampler(material, material.samplers_mr_normal, 16);
  float2 slope = float2(0.0);
  [unroll] for (uint k = 0; k < 3; ++k) {
    const float2 p = uv + hex.shift[k];
    float4 texel;
    if (grads)
      texel = g_textures[NonUniformResourceIndex(material.normal_texture)].SampleGrad(
          g_samplers[NonUniformResourceIndex(s)], p, hex_turn(hex, k, duv_dx),
          hex_turn(hex, k, duv_dy));
    else
      texel = g_textures[NonUniformResourceIndex(material.normal_texture)].SampleLevel(
          g_samplers[NonUniformResourceIndex(s)], p, 0);
    const float3 v = normal_map_vector(material, texel);
    slope += hex.weight[k] * hex_turn(hex, k, v.xy / max(v.z, 0.01));
  }
  float3 tangent_normal = float3(hex.gain * slope * material.normal_scale, 1.0);
  tangent_normal *= rsqrt(dot(tangent_normal, tangent_normal));
  return normalize(tangent * tangent_normal.x + bitangent * tangent_normal.y +
                   normal * tangent_normal.z);
}

// The occlusion map at the three tiles, the weighted mean of `sample_occlusion_plain` (linear in
// the texel, so the strength is applied once): a factor on the indirect term, which a widened
// contrast would darken where the tiles part.
float sample_occlusion_stochastic(ResolveMaterial material, float2 uv, float2 duv_dx,
                                  float2 duv_dy) {
  const HexTiles hex = material_hex(uv);
  ResolveMaterial plain = material;
  plain.flags &= ~k_material_stochastic;
  float o = 0.0;
  [unroll] for (uint k = 0; k < 3; ++k)
    o += hex.weight[k] * sample_occlusion_plain(plain, uv + hex.shift[k],
                                                hex_turn(hex, k, duv_dx), hex_turn(hex, k, duv_dy));
  return o;
}

// ---- what both integrators call -----------------------------------------------------------------
// The plain reads above, or the stochastic ones for a material that asks for them. The reference
// path tracer calls the level-0 forms, so a stochastic material reads the same three tiles there
// at level 0, as every material does in it.
MaterialSample sample_material(ResolveMaterial material, float2 uv) {
  if (material_stochastic(material))
    return sample_material_stochastic(material, uv, float2(0.0), float2(0.0), false);
  return sample_material_plain(material, uv);
}

MaterialSample sample_material_grad(ResolveMaterial material, float2 uv, float2 duv_dx,
                                    float2 duv_dy) {
  if (material_stochastic(material))
    return sample_material_stochastic(material, uv, duv_dx, duv_dy, true);
  return sample_material_plain_grad(material, uv, duv_dx, duv_dy);
}

float sample_occlusion(ResolveMaterial material, float2 uv, float2 duv_dx, float2 duv_dy) {
  if (material.occlusion_texture != k_no_texture && material_stochastic(material))
    return sample_occlusion_stochastic(material, uv, duv_dx, duv_dy);
  return sample_occlusion_plain(material, uv, duv_dx, duv_dy);
}

float3 apply_normal_map(ResolveMaterial material, float2 uv, float3 normal, float3 tangent,
                        float3 bitangent) {
  if (material_stochastic(material))
    return apply_normal_map_stochastic(material, uv, float2(0.0), float2(0.0), false, normal,
                                       tangent, bitangent);
  return apply_normal_map_plain(material, uv, normal, tangent, bitangent);
}

float3 apply_normal_map_grad(ResolveMaterial material, float2 uv, float2 duv_dx, float2 duv_dy,
                             float3 normal, float3 tangent, float3 bitangent) {
  if (material_stochastic(material))
    return apply_normal_map_stochastic(material, uv, duv_dx, duv_dy, true, normal, tangent,
                                       bitangent);
  return apply_normal_map_plain_grad(material, uv, duv_dx, duv_dy, normal, tangent, bitangent);
}
#endif  // MATERIAL_STOCHASTIC

// ---- an instance's tint (R261) ------------------------------------------------------------------
//
// **A linear factor an instance puts on its material's base colour factor** (renderer.md, "An
// instance's tint"; gfx::k_band_tint_mask). Applied to the row as it is read, so everything made
// from the base colour follows it with no line of its own: the albedo map's product, a metal's F0,
// a pane's colour, a projected material's three planes, the stochastic blend, whose means carry the
// factor and are scaled with it. Emissive, roughness, metallic and the normal are the material's.
//
// **Every reader that shades a surface's colour takes its row from here** (the resolve, a traced
// hit, the bounce, the ray through water, the pane's tint, the reference path tracer), so the
// picture and what reflects it cannot differ; a reader that asks the row for its flags alone keeps
// `material_of`. A water material's and a terrain root's `albedo` are not a base colour (their
// own classes read them), so neither takes a tint.
//
// `k_scene_tint` (gfx::k_spec_scene_tint) is set true only where an instance of the scene declares
// one: every other pipeline is `material_of` and nothing else.
[vk::constant_id(261)] const bool k_scene_tint = false;
// **Whether the scene lays its snow on things** (gfx::k_spec_scene_snow, W410; snow_cover.slang):
// set true only where a scene's ground asks for it, so every other pipeline folds the cover away.
// Here rather than there, because the sun pass, which includes no ground, asks it too.
[vk::constant_id(410)] const bool k_scene_snow = false;
ResolveMaterial tinted_material_of(SceneGeometry geo, InstanceDesc instance, uint cluster_index) {
  ResolveMaterial material = material_of(geo, instance, cluster_index);
  if (!k_scene_tint) return material;
  const uint code = instance_tint_code(instance);
  if (code == 0u || (material.flags & (k_material_water | 512u)) != 0u) return material;
  // gfx::unpack_instance_tint, operation for operation.
  const float3 root = float3(float(255u - ((code >> 16) & 0xffu)), float(255u - (code >> 24)),
                             float(255u - (code & 0xffu))) *
                      (1.0 / 255.0);
  material.albedo.rgb *= root * root;
#ifdef MATERIAL_STOCHASTIC
  // The means are the square roots of the mean colour, factor included
  // (gfx::pack_stochastic_means), so they scale by the tint's root; the top byte is a roughness.
  if (material_stochastic(material)) {
    const uint w = asuint(material.uv_offset.z);
    const uint3 mean = uint3(
        float3(float(w & 0xffu), float((w >> 8) & 0xffu), float((w >> 16) & 0xffu)) * root + 0.5);
    material.uv_offset.z = asfloat(mean.x | (mean.y << 8) | (mean.z << 16) | (w & 0xff000000u));
  }
#endif
  return material;
}

// ---- a surface the rain has wet (W408) ----------------------------------------------------------
//
// `k_scene_wet` (gfx::k_spec_scene_wet) is set true only where the scene states a wetness and a
// material that takes it (docs/subsystems/materials.md, "A wet surface"): every other pipeline has
// none of these reads. **Every reader that shades a surface's colour asks here**, last of what the
// material gives and before the lighting, so a picture and what reflects it are wet alike. The
// ground is not asked: its own wetness is terrain_material.slang's, by the same rule.
[vk::constant_id(408)] const bool k_scene_wet = false;
WetSurface wet_surface_of(SceneGeometry geo, InstanceDesc instance, uint cluster_index,
                          TriangleFetch tri, float3 b, float3 from_eye, float3 albedo,
                          float roughness, float metallic) {
  WetSurface dry;
  dry.albedo = albedo;
  dry.roughness = roughness;
  dry.topped = 0.0;
  const uint row = ((uint*)geo.cluster_materials)[cluster_index] + instance.material_base;
  const float porosity = wet_surface_porosity(geo.materials, row);
  if (porosity < 0.0) return dry;
  const float3 in_mesh = b.x * tri.in_mesh[0] + b.y * tri.in_mesh[1] + b.z * tri.in_mesh[2];
  return wet_surface_term(albedo, roughness, metallic,
                          wet_surface_saturation(geo.materials, instance, in_mesh, from_eye),
                          porosity);
}

// ---- a material mapped by its surface's own facing (R236) ----------------------------------------
//
// **Three planes by the normal** (docs/subsystems/renderer.md, "A material mapped by its surface's
// facing"; gfx::k_material_projected). A material that asks reads every map not at the mesh's UVs
// but on the three axis planes of a space — the mesh's own, or the world's — each at the point's
// two coordinates across it, and blends the three by the normal's components to the fourth power,
// so a face that looks along an axis reads that axis's plane alone and a turn between two blends
// them (the triplanar mapping of Geiss 2007 and Golus 2017; the sharpness is theirs). A plane whose
// weight is under a 256th is not read: an upright wall pays one read a map, a chamfer or a roof two,
// a corner where all three meet three. The coordinates are in tiles (`uv_scale` holds metres a
// tile) and go through the material's own UV transform after it, as the UVs would have.
//
// The planes' axes are chosen so the image's up is the space's +y on the four walls and its -z on a
// roof, and so each looks right way round from outside: u runs to the right of a viewer facing the
// face (the sign of the normal's component picks it). The tangent frame a normal map is read in is
// the same plane's u and image-up, through the instance's linear part in the mesh form, made
// orthonormal against the shading normal: right-handed with it on every plane, so a map authored for
// glTF's convention (v down the image, +Y up it) tilts the way it was drawn.
//
// **The world's form holds no absolute position** (ADR-0053): the point is the instance's cell's
// frame (`instance_cell_point`) plus each axis's phase, the cell's corner modulo the tile, found in
// 32-bit integers from the cell (`projection_phase_mm`). A scene moved by a whole number of tiles'
// worth of cells draws the same bytes, and a course runs on from one instance to the next.
//
// Every reader calls these: the resolve with the derivatives of its pixel's own ray (the triangle's,
// as `screen_uv_gradients_at` takes them, here of the position), a traced hit and the water's view
// with an isotropic footprint, the bounce and the reference path tracer at level 0.
static const uint k_material_projected = 4194304u;        // gfx::k_material_projected, bit 22
static const uint k_material_projected_world = 8388608u;  // gfx::k_material_projected_world, 23
// gfx::k_spec_scene_projection: false where no material of the scene is projected, so every line
// below a `material_projected` folds out at the driver's compile. Unset (the path tracer), true.
[vk::constant_id(236)] const bool k_scene_projection = true;
static const float k_projection_least_weight = 1.0 / 256.0;

// The surface class (gfx::material_surface_class: not water, not a terrain root (512), no foliage
// byte) with the bit, under the scene's constant.
bool material_projected(ResolveMaterial material) {
  return k_scene_projection && (material.flags & k_material_projected) != 0u &&
         (material.flags & (k_material_water | 512u | 0xff000000u)) == 0u;
}

// (cell * 64000) modulo the tile on one axis, in [0, tile): the cell's corner's phase in whole
// millimetres. Both factors are under the tile, at most 65535, so their product fits 32 bits.
// In unsigned arithmetic throughout. The first form, a signed `%` and a fix-up of its sign, drew
// a scene three cells out and one 3000 out with the same wrong phase in the cells case, which is
// what an unsigned remainder of the cells' two's complement gives (-3 and -3000 modulo 750 are
// then 43 and 46, a third of a tile each) and a signed one does not: the cell's magnitude is
// reduced here and a negative one's remainder turned over by hand. Not traced into the SPIR-V.
// Mirrored operation for operation by gfx::projection_phase_mm (visibility_resolve.h), to which
// world_eye_tests.cpp holds this bit for bit over the cells and tiles it names.
uint projection_phase_mm(int cell, uint tile_mm) {
  const uint magnitude = cell < 0 ? 0u - uint(cell) : uint(cell);
  const uint m = magnitude % tile_mm;
  const uint c = cell < 0 && m != 0u ? tile_mm - m : m;
  return (c * (64000u % tile_mm)) % tile_mm;
}

struct Projection {
  float3 q;      // the point in the projection's space, in tiles
  float3 dq_dx;  // its change per pixel along the picture's x and y, in tiles (zero: none)
  float3 dq_dy;
  float width;   // or an isotropic footprint, in tiles (a traced hit's), where those are zero
  float3 n;      // the shading normal in the projection's space
  float3 w;      // the planes' weights: x, y and z facing, summing to 1
  bool world;
};

Projection projection_none() {
  Projection p;
  p.q = float3(0.0, 0.0, 0.0);
  p.dq_dx = float3(0.0, 0.0, 0.0);
  p.dq_dy = float3(0.0, 0.0, 0.0);
  p.width = 0.0;
  p.n = float3(0.0, 1.0, 0.0);
  p.w = float3(0.0, 1.0, 0.0);
  p.world = false;
  return p;
}

// The projected point at barycentrics `b` of a fetched triangle, `normal` the shading normal in the
// frame (whose axes are the world's).
Projection project_surface(InstanceDesc instance, ResolveMaterial material, TriangleFetch tri,
                           float3 b, float3 normal) {
  Projection p = projection_none();
  const float tile = material.uv_scale;
  p.world = (material.flags & k_material_projected_world) != 0u;
  const float3 in_mesh = b.x * tri.in_mesh[0] + b.y * tri.in_mesh[1] + b.z * tri.in_mesh[2];
  if (p.world) {
    const uint tile_mm = uint(round(tile * 1000.0));
    const float3 phase = float3(float(projection_phase_mm(instance.cell.x, tile_mm)),
                                float(projection_phase_mm(instance.cell.y, tile_mm)),
                                float(projection_phase_mm(instance.cell.z, tile_mm))) *
                         0.001;
    p.q = (phase + instance_cell_point(instance, in_mesh)) / tile;
    p.n = normal;
  } else {
    p.q = in_mesh / tile;
    // Into the mesh's space by the transpose of the linear part: the normal went out by its
    // cofactor, which is the inverse transpose up to a scale the normalize removes.
    p.n = normalize(float3(
        instance.rows[0].x * normal.x + instance.rows[1].x * normal.y + instance.rows[2].x * normal.z,
        instance.rows[0].y * normal.x + instance.rows[1].y * normal.y + instance.rows[2].y * normal.z,
        instance.rows[0].z * normal.x + instance.rows[1].z * normal.y +
            instance.rows[2].z * normal.z));
  }
  const float3 sq = p.n * p.n;
  float3 w = sq * sq;
  w /= max(w.x + w.y + w.z, 1e-20);
  w = float3(w.x < k_projection_least_weight ? 0.0 : w.x, w.y < k_projection_least_weight ? 0.0 : w.y,
             w.z < k_projection_least_weight ? 0.0 : w.z);
  p.w = w / (w.x + w.y + w.z);  // the largest is at least a third, never dropped
  return p;
}

// An isotropic footprint of `footprint_m` world metres (a traced hit's, the water's view) in the
// projection's tiles. The mesh form's coordinates are the mesh's units, so a footprint in the
// world's is divided by the instance's largest axis scale too: an instance scaled ten times then
// reads the level its footprint on the mesh asks, not 3.3 levels too sharp. A non-uniform scale
// stretches the mesh form's pattern with the mesh, and the footprint is then the longest axis's.
float projection_footprint(Projection p, InstanceDesc instance, float footprint_m, float tile) {
  return p.world ? footprint_m / tile : footprint_m / (tile * max(instance.scale_max, 1e-20));
}

// The resolve's derivatives: the barycentrics' change per pixel times the corners, as
// `screen_position_gradients_at` takes them, in the projection's space.
void projection_screen_gradients(inout Projection p, TriangleFetch tri, ScreenBarycentrics s,
                                 float tile) {
  const float3 e1 = p.world ? tri.p[1] - tri.p[0] : tri.in_mesh[1] - tri.in_mesh[0];
  const float3 e2 = p.world ? tri.p[2] - tri.p[0] : tri.in_mesh[2] - tri.in_mesh[0];
  p.dq_dx = (s.db_dx.y * e1 + s.db_dx.z * e2) / tile;
  p.dq_dy = (s.db_dy.y * e1 + s.db_dy.z * e2) / tile;
}

// Plane k's coordinates of a point (or, linear, of a change of one): 0 faces x, 1 y, 2 z.
float2 projection_plane_uv(float3 q, float3 n, uint k) {
  if (k == 0u) return float2(-sign_or_one(n.x) * q.z, -q.y);
  if (k == 1u) return float2(q.x, sign_or_one(n.y) * q.z);
  return float2(sign_or_one(n.z) * q.x, -q.y);
}

void projection_plane_duv(Projection p, uint k, out float2 dx, out float2 dy) {
  if (p.width > 0.0) {
    dx = float2(p.width, 0.0);
    dy = float2(0.0, p.width);
  } else {
    dx = projection_plane_uv(p.dq_dx, p.n, k);
    dy = projection_plane_uv(p.dq_dy, p.n, k);
  }
}

// The material's factors after its textures, read on the planes and blended. `grad` reads at the
// level the derivatives or the footprint select, else at level 0. A stochastic material reads each
// plane at its three tiles (the two combine: nine reads a map where three planes are read).
MaterialSample sample_material_projected(ResolveMaterial material, Projection p, bool grad) {
  MaterialSample out;
  out.albedo = float3(0.0, 0.0, 0.0);
  out.roughness = 0.0;
  out.metallic = 0.0;
  out.emissive = float3(0.0, 0.0, 0.0);
  out.detail_mask = 0.0;
  out.normal_filter = (material.flags & k_material_normal_variance) != 0;
  [unroll] for (uint k = 0; k < 3; ++k) {
    const float wk = p.w[k];
    if (wk == 0.0) continue;
    const float2 uv = material_uv(material, projection_plane_uv(p.q, p.n, k));
    MaterialSample s;
    if (grad) {
      float2 dx;
      float2 dy;
      projection_plane_duv(p, k, dx, dy);
      s = sample_material_grad(material, uv, material_duv(material, dx), material_duv(material, dy));
    } else {
      s = sample_material(material, uv);
    }
    out.albedo += wk * s.albedo;
    out.roughness += wk * s.roughness;
    out.metallic += wk * s.metallic;
    out.emissive += wk * s.emissive;
    out.detail_mask += wk * s.detail_mask;
  }
  return out;
}

float sample_occlusion_projected(ResolveMaterial material, Projection p) {
  if (material.occlusion_texture == k_no_texture) return 1.0;
  float o = 0.0;
  [unroll] for (uint k = 0; k < 3; ++k) {
    const float wk = p.w[k];
    if (wk == 0.0) continue;
    float2 dx;
    float2 dy;
    projection_plane_duv(p, k, dx, dy);
    o += wk * sample_occlusion(material, material_uv(material, projection_plane_uv(p.q, p.n, k)),
                               material_duv(material, dx), material_duv(material, dy));
  }
  return o;
}

// The normal map on each plane in that plane's frame (above), the three perturbed normals blended
// by the weights. `normal` is the shading normal in the frame.
float3 apply_normal_map_projected(ResolveMaterial material, InstanceDesc instance, Projection p,
                                  bool grad, float3 normal) {
  float3 sum = float3(0.0, 0.0, 0.0);
  [unroll] for (uint k = 0; k < 3; ++k) {
    const float wk = p.w[k];
    if (wk == 0.0) continue;
    // dP/du and -dP/dv of plane k's coordinates (`projection_plane_uv`).
    float3 t = k == 0u ? float3(0.0, 0.0, -sign_or_one(p.n.x))
                       : (k == 1u ? float3(1.0, 0.0, 0.0) : float3(sign_or_one(p.n.z), 0.0, 0.0));
    float3 bt = k == 1u ? float3(0.0, 0.0, -sign_or_one(p.n.y)) : float3(0.0, 1.0, 0.0);
    if (!p.world) {
      t = instance_direction(instance, t);
      bt = instance_direction(instance, bt);
    }
    t = normalize(t - normal * dot(normal, t));
    bt = normalize(bt - normal * dot(normal, bt) - t * dot(t, bt));
    const float2 uv = material_uv(material, projection_plane_uv(p.q, p.n, k));
    float3 nk;
    if (grad) {
      float2 dx;
      float2 dy;
      projection_plane_duv(p, k, dx, dy);
      nk = apply_normal_map_grad(material, uv, material_duv(material, dx),
                                 material_duv(material, dy), normal, t, bt);
    } else {
      nk = apply_normal_map(material, uv, normal, t, bt);
    }
    sum += wk * nk;
  }
  const float len = length(sum);
  return len > 1e-8 ? sum / len : normal;
}

// One analytic light at a surface point: the direction towards it, the radiance that arrives,
// and how far away it is, with the windowed inverse square and the spot cone already in the
// radiance. False when the light contributes nothing at all, which is what lets both integrators
// skip it before they trace a shadow ray. `ask` is what a lamp's picture is read with (R459).
bool light_sample(ResolveLight light, LightAsk ask, float3 position, out float3 direction,
                  out float3 radiance, out float distance) {
  // A light at infinity (gfx::k_light_directional): its direction is `position_radius.xyz`, and it
  // arrives everywhere with its colour and no falloff; its shadow ray runs to infinity. What a sky
  // does to it on the way — the air's transmittance — is the caller's (sky.slang, `sky_light_at`).
  if (light.direction_type.w >= 1.5) {
    direction = normalize(light.position_radius.xyz);
    radiance = light.color_intensity.rgb * light.color_intensity.w;
    distance = 1e30;
    return true;
  }
  const float3 to_light = light.position_radius.xyz - position;
  const float distance_sq = dot(to_light, to_light);
  float attenuation = brdf_distance_attenuation(distance_sq, light.position_radius.w);
  direction = float3(0.0, 1.0, 0.0);
  radiance = float3(0.0);
  distance = 0.0;
  if (attenuation <= 0.0) return false;
  direction = normalize(to_light);
  if (light.direction_type.w >= 0.5) {
    // R389: a spot with a web reads it in place of its cone, so the cap's ranking, the faint
    // light's test, the shadow ray and the traced hits, which all take their light from here, see
    // the web. Without `k_scene_webs` the cone stands, which for a webbed lamp bounds its web.
    if (k_scene_webs && asuint(light.spot.w) != 0u) {
      attenuation *= light_web(light, -direction);
    } else {
      attenuation *= brdf_spot_attenuation(-direction, normalize(light.direction_type.xyz),
                                           light.spot.x, light.spot.y);
    }
  }
  radiance = light.color_intensity.rgb * (light.color_intensity.w * attenuation);
  distance = sqrt(distance_sq);
  // R459: the picture multiplies what the cone or the web let through. A point it leaves dark is lit
  // by nothing, so its caller traces no ray for it.
  if (k_scene_lamp_pictures && light.direction_type.w > 1.0) {
    if (attenuation <= 0.0) return false;  // outside the cone: the picture is not read
    radiance *= lamp_picture(light, ask, position);
    if (!(max(radiance.x, max(radiance.y, radiance.z)) > 0.0)) return false;
  }
  return true;
}

// ---- lights by reach (R87; renderer.md, "Lights by reach"; gfx/light_grid.h) -------------------
//
// Mirrors gfx::LightGrid (48 bytes); its cells follow it, `uint[cells * words]`. A light's
// windowed inverse square is exactly zero past its reach, so a walk that visits the array's leading
// lights (`[0, first)`, the ones with no reach) and then the set bits of the point's cell in
// increasing order adds the very terms the whole walk adds, in the same order. Any point — a pixel,
// a reflection's hit, a bounce's hit — asks with its own position in the frame's space.
struct LightGrid {
  float4 origin_inv_cell;  // xyz the grid's low corner, w 1 / the cell's edge
  uint4 dims_words;        // xyz cells along each axis, w u32 words a cell
  uint first;              // lights [0, first) are walked everywhere
  uint count;              // the light count it was built for
  uint refs;               // statistics; no shader reads it
  uint cells;
};
static const uint64_t k_light_grid_header_bytes = 48;

struct LightWalk {
  uint next;   // the next leading light
  uint first;  // where the leading lights end and the cell's bits begin
  uint word;   // the cell's word being walked
  uint words;  // 0 outside the grid: no light past `first` reaches the point
  uint bits;   // what is left of `word`
  uint64_t cell;
};

// `grid` 0: no grid, the whole array of `light_count` is walked as it always was.
LightWalk light_walk_begin(uint64_t grid, uint light_count, float3 position) {
  LightWalk w;
  w.next = 0;
  w.first = light_count;
  w.word = 0;
  w.words = 0;
  w.bits = 0;
  w.cell = 0;
  if (grid == 0) return w;
  LightGrid* g = (LightGrid*)grid;
  w.first = min(g->first, light_count);
  const float3 c = (position - g->origin_inv_cell.xyz) * g->origin_inv_cell.w;
  const uint3 dims = g->dims_words.xyz;
  if (all(c >= float3(0.0)) && all(c < float3(dims))) {
    const uint3 i = min(uint3(c), dims - uint3(1));
    w.words = g->dims_words.w;
    w.cell = grid + k_light_grid_header_bytes +
             uint64_t(((i.z * dims.y + i.y) * dims.x + i.x) * w.words) * 4;
    w.bits = ((uint*)w.cell)[0];
  }
  return w;
}

// How many lights a fresh walk will visit: the leading ones and the cell's set bits (R213, the cap
// on the shadow rays: a point no more lights reach than the cap takes R87's walk unchanged).
uint light_walk_count(LightWalk w) {
  uint n = w.first - w.next;
  for (uint k = 0; k < w.words; ++k)
    n += countbits(((uint*)w.cell)[k]);
  return n;
}

// The next light to visit, in the array's order; false when the walk is over.
bool light_walk_next(inout LightWalk w, out uint index) {
  index = 0;
  if (w.next < w.first) {
    index = w.next;
    w.next += 1;
    return true;
  }
  while (w.bits == 0) {
    w.word += 1;
    if (w.word >= w.words) return false;
    w.bits = ((uint*)w.cell)[w.word];
  }
  const uint b = firstbitlow(w.bits);
  w.bits &= w.bits - 1u;
  index = w.first + w.word * 32u + b;
  return true;
}

// ---- the environment: the sky above the horizon, the ground below it ---------------------------
//
// What the resolve's indirect term stands for and what the path tracer's escaped rays pick up, so
// that the two agree in the limit as far as the model allows (docs/subsystems/renderer.md, "The sky
// above, the ground below"): two **uniform** halves. Uniform is what makes the resolve's blend
// exact — for two uniform halves the cosine-weighted mean a Lambertian surface of normal n sees is
// the lerp `brdf_hemisphere_ambient` computes, at every n — so in open space the two integrators'
// diffuse ambient is one number and what is left between them is occlusion, interreflection and the
// specular lobe's shape.
//
// Until 2026-09-25 the environment was one ramp over the whole sphere, `sky * lerp(0.15, 0.35,
// d.y / 2 + 1/2)`, which the resolve evaluated at the normal: 0.35 of the sky colour facing up,
// 0.15 facing down. Its cosine-weighted mean is `sky * (0.25 + 0.067 n.y)`, so the resolve was 10%
// bright facing up and 18% dark facing down against its own reference, exact only facing sideways.
// The upper half keeps the old top, 0.35, so every surface that faces up draws what it always drew.

// The sky's radiance, the same in every direction above the horizon: 0.35 of the sky colour, the
// ambient an up-facing surface takes and the sky's share of the light on the ground.
float3 sky_radiance(float3 sky) { return sky * 0.35; }

// The ground below the horizon (`brdf_ground_radiance`): the scene's ground albedo under this
// frame's sun and sky. Both integrators compute it from the same three numbers, so the resolve's
// lower half and the reference's are one radiance.
float3 ground_radiance(float3 sky, float3 ground_albedo, float4 sun) {
  return brdf_ground_radiance(ground_albedo, sun.xyz, sun.w, sky_radiance(sky));
}

// The environment an escaped ray sees in the reference: the sky above the horizon and the ground
// below it.
float3 environment_radiance(float3 sky, float3 ground, float3 direction) {
  return direction.y >= 0.0 ? sky_radiance(sky) : ground;
}

// The resolve's indirect light at a shading normal: that environment's cosine-weighted mean, the
// sky and the ground blended by the share of the normal's cosine lobe each half fills
// (`brdf_hemisphere_ambient`).
float3 ambient_radiance(float3 sky, float3 ground, float3 normal) {
  return brdf_hemisphere_ambient(sky_radiance(sky), ground, normal.y);
}

// **The resolve's ambient** (R69 stage 1; renderer.md, "Indirect light: the world-space cache"):
// the hemisphere `harmonics` stands for — the sky's nine harmonics at the normal, or the stand-in's
// two halves — or, where the frame's cache is read (`k_gi_read`) and holds the point's cells, what
// the frame's structures let through of it: the cells' ratio to the environment's ambient, times
// that ambient's luminance here. The ratio keeps the colour of the light the surface actually sees
// (a gap towards the horizon is the horizon's, not the zenith's) while the harmonics' luminance
// carries the hour, so a sky that changes reaches the cached cells in the same frame. Without the
// bit, with no cache, or where none of the point's levels has a sample, it is `harmonics`, to
// the bit. `from_eye` is the point less the frame's eye, `distance` its distance from this view's
// eye (the level), `normal` the surface's interpolated normal (the face, and near a face's edge
// the next one: stage 2). The walk up the ladder (stage 5, `gi_read_face`): the point's own level
// and the three coarser, each taking the share its cells' sample counts give it, so what is shown
// is the finest light the cache already holds quietly, and the harmonics only in proportion where
// even the coarsest level holds a handful of samples.
//
// **Foliage** (stage 7, `crown`; renderer.md, "Indirect light", "Stage 7"): a positive `crown` is
// the point's own prior (`gi_crown_prior`: what its tree's own leaves let through of the diffuse
// light), and its cells hold the light over that prior. The read is then one face and one level —
// two up from the point's own, and the one above it only while that one is young — times the
// prior; and where no level has a sample, the harmonics times the prior, which is the tree's own
// shade under an open sky. Negative (the default): anything else, read as ever.
//
// **One probe a level** (R585, `renderer.gi.resolve_read_one`, off; renderer.md, "One probe a
// level"): under `k_gi_resolve_read_one` the cells are read by `gi_read_one` (gi_read_one.slang) in
// the place of `gi_read`, from the state `seed` starts. **Every caller makes the seed where it
// reads**, by one of the two functions below, from integers that are the same in every program that
// reads the same point: a hit of the water's reflection is read by the resolve in one form and by a
// pass of its own in the other, and the two draw the same cells. Unset, both functions are 0 and the
// constant leaves neither the hashes nor the read in the program. gfx::k_spec_gi_resolve_read_one
//
// Only the modules that trace hold it. The cache is filled by traced rays, so where nothing is
// traced there is none (`ResolvedSettings::gi_mode`) and `scene_ambient` returns before either read:
// a constant there would add a read nobody reaches to what the module costs to compile.
#ifdef RESOLVE_RAY_SHADOWS
[vk::constant_id(585)] const bool k_gi_resolve_read_one = false;
#else
static const bool k_gi_resolve_read_one = false;
#endif
static const uint k_ambient_seed_surface = 0x3c6ef372u;  // the pixel's own surface
static const uint k_ambient_seed_water = 0xa54ff53au;    // the water's surface over it
// A read at the view's pixel: `frame` is the cache's (`ResolveParams::gi_frame`), so a pixel's draws
// differ from frame to frame and the accumulation averages them.
uint scene_ambient_seed(uint2 pixel, uint frame, uint salt) {
  if (!k_gi_resolve_read_one) return 0u;
  return rng_seed(pixel, frame, salt);
}
// A read at what the pixel's ray met: the triangle, by the instance, its cluster and the triangle in
// it. Not the hit's entry in the frame's visible list, whose order is no frame's twice, and not the
// ray's floats, which two programs may round apart.
uint scene_ambient_hit_seed(uint2 pixel, uint frame, uint2 entry, uint triangle) {
  if (!k_gi_resolve_read_one) return 0u;
  return rng_seed(pixel, frame, pcg_hash(entry.x ^ pcg_hash(entry.y * 256u + triangle)));
}

// **A diagnosis's tool** (R576; gfx::k_spec_dark_room_terms; renderer.md, "A sealed room, reported
// term by term"): what lights a room with no opening and no lamp, one term out at a time, each bit
// one term and a wrong picture by design. 0, the module's default, leaves every line below as it
// was once the pipeline folds it. Bits 2 and 8 are this function's, bit 1 the resolve's air
// (visibility_resolve.slang), bit 4 the bounce's hit (gi_update.slang). `kOwn` 1 is the resolve's
// own surface, the one call the bits reach; the hits and the water call `scene_ambient`, which is
// `kOwn` 0. It is a compile-time argument, as water_waves.slang's `kCapillary` is, because this
// text is written out at every call: under 0 each test below is a constant false, which slangc is
// expected to leave out. What the modules weigh with it is to be measured (`build.shader_pool`).
[vk::constant_id(576)] const uint k_dark_room_terms = 0u;
static const uint k_dark_room_air = 1u;       // the air's in-scatter over the resolve's surface
static const uint k_dark_room_lean = 2u;      // a pixel's lean on the sky where its cells hold few
static const uint k_dark_room_fallback = 4u;  // the hit fallback's sky share, the ladder kept
static const uint k_dark_room_ambient = 8u;   // the open sky's ambient where no cache is read
bool dark_room_out(uint term) { return (k_dark_room_terms & term) != 0u; }

float3 scene_ambient_of<let kOwn : int>(uint64_t gi_cells, uint gi_flags, uint gi_count,
                                        float gi_cell_scale, FrameEye eye, float3 from_eye,
                                        float distance, float3 normal, float3 harmonics,
                                        uint seed, float crown) {
  if (kOwn != 0 && dark_room_out(k_dark_room_ambient) &&
      ((gi_flags & k_gi_read) == 0u || gi_cells == 0))
    return float3(0.0);
  if ((gi_flags & k_gi_read) == 0u || gi_cells == 0) return harmonics;
  float3 ratio;
  uint level = gi_level(distance, gi_cell_scale);
  const bool foliage = crown > 0.0;
  if (foliage) harmonics *= crown;
  // Stage 6's diagnostic (`k_gi_show`, `renderer.gi.show_level`): one level of the ladder read
  // whole, the cache filled as ever — how the count by level is made.
  uint levels = foliage ? k_gi_crown_read_levels : k_gi_ladder;
  if ((gi_flags & k_gi_show) != 0u) {
    level = min(level + ((gi_flags >> k_gi_show_shift) & 3u), k_gi_levels - 1u);
    levels = 1u;
    gi_flags = (gi_flags & ~0xff00u) | 0x100u;
  } else if (foliage) {
    level = min(level + k_gi_crown_read, k_gi_levels - 1u);
  }
  float taken;
  if (k_gi_resolve_read_one) {
    uint rng = seed;
    taken = gi_read_one(gi_cells, gi_count, gi_flags, eye, from_eye, level, levels, normal, foliage,
                        !foliage && (gi_flags & k_gi_reveal) != 0u, rng, ratio);
  } else {
    taken =
        gi_read(gi_cells, gi_count, gi_flags, eye, from_eye, level, levels, normal, ratio, foliage);
  }
  if (kOwn != 0 && dark_room_out(k_dark_room_lean) && !(taken > 0.0)) return float3(0.0);
  if (!(taken > 0.0)) return harmonics;
  // **The far lift** (stage 2, `renderer.gi.far_lift`, a stated lever): a coarse cell (1.6 m at
  // level 6 to 6.4 m at 8, past 400 m) averages a crown's lit and shaded leaves into one value the
  // eye cannot resolve at that distance; its read is lifted towards the harmonics by the lever
  // times a third a level past the fifth. 0 (the default) leaves it as the cache holds it.
  const float lift = gi_far_lift(gi_flags) * saturate((float(level) - 5.0) / 3.0);
  const float keep = gi_confidence_weight(taken) * (1.0 - lift);
  // R576: the line below less its harmonics, so what the cells hold keeps the weight it has there.
  if (kOwn != 0 && dark_room_out(k_dark_room_lean)) return ratio * gi_luminance(harmonics) * keep;
  return lerp(harmonics, ratio * gi_luminance(harmonics), keep);
}

// The ambient of a hit and of the water, which no bit of R576's mask reaches.
float3 scene_ambient(uint64_t gi_cells, uint gi_flags, uint gi_count, float gi_cell_scale,
                     FrameEye eye, float3 from_eye, float distance, float3 normal,
                     float3 harmonics, uint seed, float crown = -1.0) {
  return scene_ambient_of<0>(gi_cells, gi_flags, gi_count, gi_cell_scale, eye, from_eye, distance,
                             normal, harmonics, seed, crown);
}

// Linear to what a UNORM target holds is `display_encode` in display.slang, included above: both
// integrators end on it (through `display_output`, with the dither), so a reference image and a
// real-time image are in the same space and FLIP compares pictures rather than transfer curves.

#ifdef MATERIAL_TERRAIN
#include "terrain_material.slang"
#include "snow_cover.slang"
#endif
#endif  // ENGINE_MATERIAL_SLANG
