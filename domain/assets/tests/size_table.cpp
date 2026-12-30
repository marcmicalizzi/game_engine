// Size table for domain/assets (ADR-0019). Primitive is one entry per draw range of an imported
// mesh, so it is pinned exactly. Material holds a std::string, whose size moves with the
// standard library's debug settings, so its entry pins everything around the name instead.
#include <core/base/size_table.h>
#include <domain/assets/gltf.h>

#include <string>

using namespace engine;

// 16, not 12: a primitive now records which skin its node had, which is also what says whether
// its vertices were left in bind space or flattened to world space.
// 20, not 16: whether its node asked for its open borders to be held (G348). The four words before
// it have no spare bit, -1 being an answer of the last two, and there is one record a draw range,
// read at import alone.
ENGINE_EXPECT_SIZE(20, 4, assets::Primitive);

// 216 around the name, not 72: the occlusion strength and how each of the five slots samples its
// image (a 5-byte sampler and a 20-byte transform, 28 bytes a slot with alignment) came with the
// samplers and KHR_texture_transform. Import-time data, never per frame, so the growth is not a
// hot path's. 224, not 216: a two-sided material's foliage optics (R164), two f32 shares. 272, not
// 224 (G2): the five images read through the second UV set, the extensions word and the seven
// factors of the material extensions the BSDF does not draw yet (52 bytes into the 4 of padding
// there were). Import-time data still. 288, not 272 (R234): KHR_materials_specular's colour factor,
// three floats, now that the IOR and the specular factors are drawn. 304, not 288 (G335): what the
// material asks of its mesh's shape, the container's own 16-byte record.
ENGINE_EXPECT_SIZE(sizeof(std::string) + 304, 8, assets::Material);
