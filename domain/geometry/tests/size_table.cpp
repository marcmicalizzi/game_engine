// Size table for domain/geometry (ADR-0019). ClusterDesc is read by the GPU through a device
// address, so its layout is part of the shader contract as well as the footprint budget.
#include <core/base/size_table.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/geometry/flora_species.h>
#include <domain/geometry/mesh_surface.h>
#include <domain/geometry/shape_masks.h>
#include <domain/geometry/surface_binding.h>

using namespace engine;

ENGINE_EXPECT_SIZE(48, 4, geometry::ClusterDesc);

ENGINE_EXPECT_SIZE(48, 4, geometry::ClusterLodDesc);

// A page descriptor travels to the GPU with the cluster it names, so its layout is the streaming
// contract as well as the footprint: twelve words, no padding, a multiple of sixteen bytes.
ENGINE_EXPECT_SIZE(48, 4, geometry::ClusterPageDesc);

// One page request, which the cull pass will write to a feedback buffer once §4.9's GPU half
// exists: three words, so a lane emits one and the CPU reads it back without a conversion.
ENGINE_EXPECT_SIZE(12, 4, geometry::PageRequest);

ENGINE_EXPECT_SIZE(8, 4, geometry::VertexAttributes);

// The far form's records (G198; far_form.h) are laid over a container's bytes (sections 44 to 47),
// so their layout is the file format: a vertex is a position and the two GPU attribute words, a
// part and a level are whole words, the header one record of twelve.
ENGINE_EXPECT_SIZE(20, 4, geometry::FarFormVertex);
ENGINE_EXPECT_SIZE(16, 4, geometry::FarFormPart);
ENGINE_EXPECT_SIZE(32, 4, geometry::FarFormLevel);
ENGINE_EXPECT_SIZE(48, 4, geometry::FarFormHeader);

// The skin binding is the same eight bytes a vertex as the attributes, and it is read by the
// deform pass through a device address, so its layout is the shader contract too: four u8 joint
// indices then four u8 weights, no padding, alignment 1 so the stream is a plain byte array.
ENGINE_EXPECT_SIZE(8, 1, geometry::SkinBinding);

// A morph channel record: four floats the deform chain and the renderer read through a device
// address — the two quantization scales, the displacement bound an instance's `bounds_padding`
// is summed from, and the source's default weight. Sixteen bytes is a whole float4 load, and
// there is deliberately no name in it: names are a host-side array, because a shader has no use
// for one and putting it here would make the record a variable-length thing.
ENGINE_EXPECT_SIZE(16, 4, geometry::MorphChannel);

// One channel's run of deltas inside one cluster, read by the deform chain: three words, no
// padding. The count is stored rather than derived from the next slice's `first_delta` because a
// slice is also the unit the page layout moves, and an explicit count is one fewer invariant for
// a permutation to break.
ENGINE_EXPECT_SIZE(12, 4, geometry::MorphSlice);

// The .clusters container: these three are the file itself, so their size is the format.
ENGINE_EXPECT_SIZE(32, 8, geometry::ClusterFileHeader);

ENGINE_EXPECT_SIZE(24, 8, geometry::ClusterFileSection);

ENGINE_EXPECT_SIZE(32, 4, geometry::ClusterFileScalars);

ENGINE_EXPECT_SIZE(64, 4, geometry::ClusterFileMaterial);

// The image record is the format too: three words of range and identity plus the one-based media
// type, with no padding to leave a later field room in.
ENGINE_EXPECT_SIZE(24, 8, geometry::ClusterFileImage);

// The built-texture record (section 32): the key and the source hash it was taken over, the packed
// build options and the roles, with no padding — the same size as the image record it sits beside.
ENGINE_EXPECT_SIZE(24, 8, geometry::ClusterFileTexture);

// The motion contract (sections 35 and 36): a part is a pivot, a direction, a length and a parent
// with no padding; a vertex is its part and its 16-bit bend weight.
ENGINE_EXPECT_SIZE(32, 4, geometry::ClusterFileMotionPart);
ENGINE_EXPECT_SIZE(4, 2, geometry::ClusterFileMotionVertex);

// How a material samples its images (section 33): per slot the packed sampler word and the
// transform's five floats, and per material five slots, the occlusion strength and one word of
// padding that keeps the record a power of two.
ENGINE_EXPECT_SIZE(24, 4, geometry::ClusterFileSlotSampling);

ENGINE_EXPECT_SIZE(128, 4, geometry::ClusterFileMaterialSampling);

// A tree's seat (section 42, G201): the foot's radius, the collar's height and the skirt's bottom,
// three floats laid over the file's bytes.
ENGINE_EXPECT_SIZE(12, 4, geometry::ClusterFileSeat);

// A stand's leaf area (section 59, G304): the drawn and the canopy index in hundredths, two u16
// laid over the file's bytes.
ENGINE_EXPECT_SIZE(4, 2, geometry::ClusterFileLeafArea);

// A perch a mesh declares (section 43, A43): the point, the up direction, the foot's size and a
// zero word for the next field, laid over the file's bytes.
ENGINE_EXPECT_SIZE(32, 4, geometry::ClusterFilePerch);
ENGINE_EXPECT_SIZE(48, 4, geometry::ClusterFileDoor);

// What an imported glTF says beyond the metallic-roughness core (G2), laid over a container's bytes
// (sections 49 to 52): a vertex's tangent, second UV and colour in three words, parallel to the
// vertices; a material's five second-UV slots and a flags word; a punctual light; a camera.
ENGINE_EXPECT_SIZE(12, 4, geometry::VertexExtra);
ENGINE_EXPECT_SIZE(24, 4, geometry::ClusterFileUv1Slots);
// R234: section 55, a material's stated IOR, specular factor and colour, and which it stated.
ENGINE_EXPECT_SIZE(32, 4, geometry::ClusterFileMaterialSpecular);
// G335: what a material asks of its mesh's shape, laid over the container's bytes; and the masks'
// own file header, laid over theirs.
ENGINE_EXPECT_SIZE(16, 4, geometry::ClusterFileMaterialShape);
ENGINE_EXPECT_SIZE(40, 8, geometry::ShapeMaskFileHeader);
// The surface a mesh is queried as (mesh_surface.h): a point is three doubles, and one is kept per
// vertex, per triangle and per welded vertex.
ENGINE_EXPECT_SIZE(24, 8, geometry::P3);
ENGINE_EXPECT_SIZE(80, 4, geometry::ClusterFileLight);
ENGINE_EXPECT_SIZE(80, 4, geometry::ClusterFileCamera);

// The surface binding record (surface_binding.h; plan 07 §7.11's proposed packing): a u16 refined
// triangle, two u16 barycentrics, a half-float normal offset and a u16 blend weight, five u16 and
// no padding. It is stored once per bound render vertex and read once per frame by the transfer,
// so its ten bytes are the per-vertex cost of a region; the plan budgets 10, 12 with a region id.
ENGINE_EXPECT_SIZE(10, 2, geometry::SurfaceBinding);

// The flora catalogue (R95): a species' caster policy is three bytes of flags, alignment 1, and a
// catalogue row carries it with its motion kind after the compliance, 52 bytes with the name's
// view and its padding (56). Neither reaches the GPU; the renderer turns the policy into
// InstanceDesc flag bits.
ENGINE_EXPECT_SIZE(3, 1, geometry::FloraCasterPolicy);
ENGINE_EXPECT_SIZE(56, 8, geometry::FloraSpeciesInfo);
