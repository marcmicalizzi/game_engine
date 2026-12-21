#pragma once

// Charts cut on a simplified proxy and carried onto the full mesh (docs/subsystems/atlas.md, "Why
// a proxy"). Internal to the atlas module.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/math.h>

#include <string>

namespace engine::atlas {

// A triangle mesh over welded points: three floats a point, three points a triangle.
struct PointMesh {
  Vector<f32> positions;
  Vector<u32> indices;
  u32 point_count() const noexcept { return positions.size() / 3; }
  u32 triangle_count() const noexcept { return indices.size() / 3; }
};

// What the conformal solves over the connected pieces did, and what they took. The counts are a
// function of the mesh; the two times are measurements and decide nothing.
struct ConformalReport {
  u32 pieces = 0;            // connected pieces of the charts, one solve each
  u32 largest_piece = 0;     // triangles of the largest
  // Times a piece held a UV vertex that an earlier one holds. Not 0 means the pieces were solved
  // one after the other in their order, whatever the pool.
  u32 shared_vertices = 0;
  u32 pieces_projected = 0;  // kept the proxy's projection: their conformal map was no better
  u32 pieces_flattened = 0;  // neither map was usable: projected on the plane of their mean normal
  f64 work_ms = 0.0;         // every piece's own time, summed
  f64 longest_ms = 0.0;      // the longest piece's: the least the stage can take, on any pool
};

// What the proxy charting hands the packer: a UV mesh with one vertex per (point, chart), in the
// charts' own parameter space (unpacked), and a chart per triangle.
struct ProxyUvMesh {
  Vector<Vec2> uv;          // per UV vertex
  Vector<u32> uv_point;     // per UV vertex: the point it is a copy of
  Vector<u32> corners;      // per triangle corner: its UV vertex
  Vector<u32> face_chart;   // per triangle: its chart
  u32 proxy_triangles = 0;  // what the simplifier reached
  u32 proxy_charts = 0;     // xatlas's charts on the proxy
  u32 target_charts = 0;    // of those, the ones fine triangles may land on
  u32 charts = 0;           // charts the full mesh ended with
  u32 reassigned = 0;       // triangles the boundary cleanup moved to a neighbouring chart
  u32 folded = 0;           // triangles whose UVs are wound against their chart
  // Where the time went, wall clock, one after the other: simplifying the mesh and xatlas on the
  // proxy; the proxy's charts carried onto the full mesh; the pieces' conformal solves.
  f64 proxy_ms = 0.0;
  f64 transfer_ms = 0.0;
  f64 conformal_ms = 0.0;
  ConformalReport conformal;
};

// Every connected piece of every chart of `out`, parameterized again on its own triangles by
// least-squares conformal maps started from the UVs it has, and scaled so its UV area is its
// surface area. Moves `out.uv` and nothing else. `proxy_uv_mesh`'s last step, declared here so
// the tests and the bench can hand it pieces of their own. The pieces are solved as jobs on `pool`,
// one each, or one after the other on the calling thread where `pool` is null or two pieces hold
// one UV vertex; the UVs and the report's counts are the same bytes either way.
ConformalReport refine_conformal(const PointMesh& mesh, jobs::JobSystem* pool, ProxyUvMesh& out);

// Simplifies `mesh` to about `target_triangles`, lets xatlas chart and parameterize that proxy,
// gives every triangle of `mesh` the chart of the proxy triangle nearest it (facing the same
// way), cleans the chart borders up, and parameterizes each point of each chart by projecting it
// onto the proxy triangle of that chart nearest it and carrying that triangle's UVs over by
// barycentrics; then `refine_conformal`, which is what `pool` (or null) is for. Deterministic, the
// pool's size included. False with a sentence when the proxy has no chart to offer.
bool proxy_uv_mesh(const PointMesh& mesh, u32 target_triangles, f32 max_chart_cost,
                   jobs::JobSystem* pool, ProxyUvMesh& out, std::string& error);

}  // namespace engine::atlas
