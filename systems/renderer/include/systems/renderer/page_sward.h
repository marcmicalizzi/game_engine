#pragma once

// **A sward vertex's record in a scene streamed in pages** (roadmap G313; docs/subsystems/renderer.md,
// "A page carries its vertices' shade"): the container's section 41 records, which the resolve reads
// for a vertex's shade (`renderer.sward.vertex_shade`, G245) and to tell a sward's card
// (`renderer.sward.card_law`, G305).
//
// The resolve asks for a record by the vertex its triangle names. Of a scene held whole that is the
// scene-wide vertex; of a streamed one it is a vertex of the page pool, since the streamer points a
// resident cluster at its page's slot. So a streamed scene's records are laid out by pool vertex and
// arrive with the page they belong to, in the same copy as its positions, attributes and descriptors.
// A record's place is then a function of the page and its slot, whatever arrived before.

#include <core/base/types.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <systems/renderer/scene.h>

#include <span>

namespace engine::renderer {

// Whether the load kept any mesh's records: with neither switch on it keeps none, and nothing below
// takes a byte.
bool has_sward_records(std::span<const SourceMesh> sources) noexcept;

// Moves a mesh's records with its vertices when the load lays the mesh out in pages, as it does a
// container's that has no page table: `before` are its clusters as they were, and
// `source_of_cluster` the old index of each new one (`geometry::build_cluster_pages`, which moves
// each cluster's vertices as one run, in the new order). A mesh with no records is left with none.
void move_sward_records(std::span<const geometry::ClusterDesc> before,
                        std::span<const u32> source_of_cluster,
                        Vector<geometry::ClusterFileSwardVertex>& records);

// The records of the merged scene's vertices `[first_vertex, first_vertex + count)`, one each, into
// `out`: a mesh's own where it has one, and the neutral record everywhere else (a mesh without
// records, a vertex past them). Every one of the `count` is written, so a slot that is filled again
// keeps nothing of the page it held. `parts` are in the merge's order, their vertices rising.
void copy_sward_records(std::span<const geometry::ClusterMeshPart> parts,
                        std::span<const SourceMesh> sources, u32 first_vertex, u32 count,
                        geometry::ClusterFileSwardVertex* out) noexcept;

// Page `page`'s block of the staging ring, `at` bytes into the page's region `dst`
// (`GpuScene::PageStage::sward`); nothing at 0, which is a scene with no records. From the host's
// records whatever source the page's other bytes came from: no page source reads or releases them.
void stage_page_sward(const SceneData& data, u32 page, u64 at, u8* dst) noexcept;

}  // namespace engine::renderer
