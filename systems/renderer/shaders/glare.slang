// **Glare: a lens's scattered light** (roadmap R473; systems/renderer/glare.h, src/glare_pass.h;
// docs/subsystems/renderer.md, "Glare"). The finished linear picture is halved again and again, each
// image is weighed by the share of the light the lens's law puts at its width, and the images are
// doubled back and added into what is left of the picture. No threshold: a dim pixel gives the same
// share of its light as a bright one, and only a bright one's is seen.
//
// **The light is kept to the rounding.** A texel of an image stands for an area, 1 inside the
// picture and less where the picture's edge crosses it (`area`), so any size of view is handled and
// none is padded. Between a finer image and the next, a pixel gives a quarter of its weight a
// direction to the nearer neighbour, times the area of the pixel on the other side of the line
// between the two: what crosses the line one way then equals what crosses it the other. So the
// weights a pixel gives add up to its area and the weights a pixel reads add up to 1: an even
// picture stays even up to its edges, and the picture's sum does not move. Halving and doubling use
// the same weights. tests/glare_reference.h is these functions in double precision: change one and
// the other in the same commit.
//
// Every texel is a `uint2` of three halves in one buffer, a view's images one after another.

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];
[[vk::binding(1, 0)]] RWTexture2D<float4> g_storage_images[];

static const uint k_glare_max_levels = 9u;
static const float k_half_max = 65504.0;

// Mirrors renderer::GlareLevel (glare.h).
struct GlareLevel {
  uint offset;
  uint width;
  uint height;
  float share;
};

// Mirrors renderer::GlareView (glare.h; 192 bytes).
struct GlareView {
  uint64_t chain;
  uint x;
  uint y;
  uint width;
  uint height;
  uint source;
  uint output;
  uint in_place;
  uint levels;
  float kept;
  uint pad;
  GlareLevel level[k_glare_max_levels];
};

// Mirrors glare_pass.cpp's `Push` (16 bytes).
struct GlarePush {
  uint64_t view;  // GlareView*
  uint level;     // the image a dispatch writes, 1 the first; the last dispatch's is 0
  uint pad;
};

[[vk::push_constant]] ConstantBuffer<GlarePush> g_push;

// The picture's extent in the texels of image `level` (0 the picture itself), not rounded.
float2 extent_of(GlareView* v, uint level) {
  return float2(float(v->width), float(v->height)) / float(1u << level);
}

// The part of texel `i` of a row that lies in the picture: 1 inside, 0 outside.
float area(float extent, int i) { return i < 0 ? 0.0 : clamp(extent - float(i), 0.0, 1.0); }

// The picture's light at a pixel of the view, with what is no light (a NaN, a negative) as none.
float3 read_picture(GlareView* v, int2 at) {
  const int2 pixel = int2(int(v->x), int(v->y)) + at;
  float3 c;
  if (v->in_place != 0u) {
    c = g_storage_images[v->source][pixel].rgb;
  } else {
    c = g_textures[v->source].Load(int3(pixel, 0)).rgb;
  }
  if (any(isnan(c))) return float3(0.0);  // else one bad pixel is a bad picture
  return clamp(c, float3(0.0), float3(k_half_max));
}

float3 read_level(GlareView* v, uint level, int2 at) {
  const GlareLevel image = v->level[level - 1u];
  const uint2 w = ((uint2*)v->chain)[image.offset + uint(at.y) * image.width + uint(at.x)];
  return float3(f16tof32(w.x & 0xffffu), f16tof32(w.x >> 16), f16tof32(w.y & 0xffffu));
}

void write_level(GlareView* v, uint level, int2 at, float3 value) {
  const GlareLevel image = v->level[level - 1u];
  const float3 c = min(value, k_half_max);
  ((uint2*)v->chain)[image.offset + uint(at.y) * image.width + uint(at.x)] =
      uint2((f32tof16(c.r) & 0xffffu) | (f32tof16(c.g) << 16), f32tof16(c.b) & 0xffffu);
}

// What texel `j` of the coarser image takes of texels 2j - 1 to 2j + 2 of the finer, along one axis.
float4 halve_weights(float extent, int j) {
  const int i = 2 * j;
  const float a0 = area(extent, i - 1);
  const float a1 = area(extent, i);
  const float a2 = area(extent, i + 1);
  const float a3 = area(extent, i + 2);
  return float4(0.25 * a1 * a0, (1.0 - 0.25 * a0) * a1, (1.0 - 0.25 * a3) * a2, 0.25 * a2 * a3) /
         (a1 + a2);
}

// The image `level` read at the finer image's texel `at`, the finer one's extent `extent`.
float3 doubled(GlareView* v, uint level, float2 extent, int2 at) {
  const GlareLevel image = v->level[level - 1u];
  const int2 last = int2(int(image.width), int(image.height)) - 1;
  const int2 own = at >> 1;
  const int2 side = int2((at.x & 1) != 0 ? 1 : -1, (at.y & 1) != 0 ? 1 : -1);
  const float2 over = float2(0.25 * area(extent.x, at.x + side.x),
                             0.25 * area(extent.y, at.y + side.y));
  const int2 other = clamp(own + side, int2(0, 0), last);
  const float3 row = read_level(v, level, own) * (1.0 - over.x) +
                     read_level(v, level, int2(other.x, own.y)) * over.x;
  const float3 beside = read_level(v, level, int2(own.x, other.y)) * (1.0 - over.x) +
                        read_level(v, level, other) * over.x;
  return row * (1.0 - over.y) + beside * over.y;
}

// Image `g_push.level` from the one before it. The first is made from the picture.
[numthreads(8, 8, 1)]
void glare_halve_main(uint3 id : SV_DispatchThreadID) {
  GlareView* v = (GlareView*)g_push.view;
  const uint level = g_push.level;
  const GlareLevel image = v->level[level - 1u];
  if (id.x >= image.width || id.y >= image.height) return;
  const float2 extent = extent_of(v, level - 1u);
  const int2 at = int2(id.xy);
  const float4 wx = halve_weights(extent.x, at.x);
  const float4 wy = halve_weights(extent.y, at.y);
  const bool first = level == 1u;
  int2 last = int2(int(v->width), int(v->height)) - 1;
  if (!first) {
    const GlareLevel finer = v->level[level - 2u];
    last = int2(int(finer.width), int(finer.height)) - 1;
  }
  float3 sum = float3(0.0);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      // A texel outside the image weighs nothing and is read as its nearest.
      const int2 from = clamp(at * 2 + int2(x, y) - 1, int2(0, 0), last);
      float3 c;
      if (first) {
        c = read_picture(v, from);
      } else {
        c = read_level(v, level - 1u, from);
      }
      sum += c * (wx[x] * wy[y]);
    }
  }
  write_level(v, level, at, sum);
}

// Image `g_push.level` weighed by its share, with what the images past it add up to doubled into it:
// in place, coarsest first. The coarsest itself is only weighed.
[numthreads(8, 8, 1)]
void glare_double_main(uint3 id : SV_DispatchThreadID) {
  GlareView* v = (GlareView*)g_push.view;
  const uint level = g_push.level;
  const GlareLevel image = v->level[level - 1u];
  if (id.x >= image.width || id.y >= image.height) return;
  const int2 at = int2(id.xy);
  float3 sum = read_level(v, level, at) * image.share;
  if (level < v->levels) sum += doubled(v, level + 1u, extent_of(v, level), at);
  write_level(v, level, at, sum);
}

// The picture: what the lens left of it, and what every image puts back. A pixel no surface and no
// sky wrote (alpha 0, the stand-in's clear) holds the clear's light, gives and takes its share like
// any other, and is a drawn pixel from here on.
[numthreads(8, 8, 1)]
void glare_main(uint3 id : SV_DispatchThreadID) {
  GlareView* v = (GlareView*)g_push.view;
  if (id.x >= v->width || id.y >= v->height) return;
  const int2 at = int2(id.xy);
  float3 light = read_picture(v, at) * v->kept;
  if (v->levels != 0u) light += doubled(v, 1u, extent_of(v, 0u), at);
  g_storage_images[v->output][int2(int(v->x), int(v->y)) + at] =
      float4(min(light, k_half_max), 1.0);
}
