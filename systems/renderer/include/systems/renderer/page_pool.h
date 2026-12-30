#pragma once

// How large a streamed scene's page pool is (roadmap W202; docs/subsystems/renderer.md, "What a
// streamed scene holds, counted"). Arithmetic over a page table: no device, no scene, so a test
// asks it of thousands of meshes without a card. It is the one place the slots are decided, how
// many and how large; `GpuScene::create_streaming` makes a buffer a stream from them, and a stream
// added there is added to `pool_payload_bytes` (page_pool_tests.cpp holds the two together on a
// device).
//
// **How many slots.** The budget is in page bytes, the pool is in slots, and the two have to agree
// on the worst case or a frame would admit a page with nowhere to put it. The bound is exact and
// cheap: sort the pages by size and take them smallest first until the budget is spent, since no
// set of pages within the budget can be larger than that count. The root pages are pinned whatever
// the budget says (a mesh missing one cannot be drawn at all), so there are never fewer slots than
// roots.
//
// **What that costs, by content.** Every slot is sized for the table's largest page, which is what
// makes an eviction a slot handed back rather than a compaction. Over one large mesh the pages are
// 85-95% full and the pool is about a tenth larger than the budget it serves. Pages never span
// meshes, so over many small ones each mesh is a small page of its own, pinned, in a slot sized for
// the largest page of the scene: the pool is at least `meshes * slot_bytes`, whatever the budget.

#include <core/base/types.h>
#include <domain/geometry/cluster_pages.h>

#include <span>

namespace engine::renderer {

// The bytes `vertices` and `triangles` take in the pool's streams, or in the same streams uploaded
// whole: six of quantized position and eight of attributes a vertex, four a packed triangle, and
// with `ray_tracing` twelve of float position a vertex and three of 8-bit index a triangle. The
// cluster descriptors are not in it: they are resident whatever the budget.
u64 pool_payload_bytes(u64 vertices, u64 triangles, bool ray_tracing) noexcept;

struct PagePoolPlan {
  u32 roots = 0;           // the pinned pages (`geometry::k_page_root`): one a mesh at least
  u32 slots = 0;           // the pool's fixed-size slots
  u32 slot_vertices = 0;   // the largest page's vertex count: every slot is sized for it
  u32 slot_triangles = 0;  // and the largest page's triangle count, not always the same page's
  u64 vertices = 0;        // every page's, summed: the streams uploaded whole
  u64 triangles = 0;
  u64 page_bytes = 0;    // every page's `bytes`: what a budget is a fraction of
  u64 budget_bytes = 0;  // the budget asked for, or `page_bytes` for none or for more than that

  u64 slot_bytes(bool ray_tracing) const noexcept {
    return pool_payload_bytes(slot_vertices, slot_triangles, ray_tracing);
  }
  u64 pool_bytes(bool ray_tracing) const noexcept { return slots * slot_bytes(ray_tracing); }
  u64 whole_bytes(bool ray_tracing) const noexcept {
    return pool_payload_bytes(vertices, triangles, ray_tracing);
  }
};

// The pool for `pages` under `budget_bytes` of page bytes; 0 is every page.
PagePoolPlan plan_page_pool(std::span<const geometry::ClusterPageDesc> pages, u64 budget_bytes);

}  // namespace engine::renderer
