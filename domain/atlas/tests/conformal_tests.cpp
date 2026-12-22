// The conformal solves over the charts' connected pieces (src/proxy_charts.h, docs/subsystems/
// atlas.md rule 4), on pieces made by hand (conformal_fixture.h): which map each piece keeps, and
// that the pool they are solved on moves no byte.

#include "conformal_fixture.h"

#include <core/jobs/job_system.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>

using namespace engine;
using namespace engine::atlas;

namespace {

template <class T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

}  // namespace

TEST_CASE("atlas: a piece keeps the projection or its own plane where the solve gives up") {
  const fixture::MixedPieces pieces = fixture::mixed_pieces();
  ProxyUvMesh solved = pieces.start;
  const ConformalReport report = refine_conformal(pieces.mesh, nullptr, solved);
  MESSAGE(report.pieces << " pieces, the largest " << report.largest_piece << " triangles; "
                        << report.pieces_projected << " kept their projection, "
                        << report.pieces_flattened << " were flattened; " << report.work_ms
                        << " ms of solves, the longest " << report.longest_ms);
  CHECK(report.pieces == fixture::MixedPieces::k_pieces);
  CHECK(report.largest_piece ==
        2u * fixture::MixedPieces::k_largest_quads * fixture::MixedPieces::k_largest_quads);
  CHECK(report.pieces_projected == 1);
  CHECK(report.pieces_flattened == 1);
  CHECK_FALSE(same_bytes(solved.uv, pieces.start.uv));
  // Only the UVs move.
  CHECK(same_bytes(solved.corners, pieces.start.corners));
  CHECK(same_bytes(solved.uv_point, pieces.start.uv_point));
  CHECK(same_bytes(solved.face_chart, pieces.start.face_chart));

  // The tube: its start, only scaled (to the surface area, so by one factor in both directions).
  const u32 across = fixture::MixedPieces::k_tube_columns;
  const f32 scale = solved.uv[pieces.tube + across].x / pieces.start.uv[pieces.tube + across].x;
  CHECK(scale > 0.5f);
  CHECK(scale < 2.0f);
  const u32 tube_vertices = (across + 1) * (fixture::MixedPieces::k_tube_rows + 1);
  for (u32 k = 0; k < tube_vertices; ++k) {
    const Vec2 from = pieces.start.uv[pieces.tube + k];
    const Vec2 to = solved.uv[pieces.tube + k];
    CHECK(std::fabs(to.x - from.x * scale) < 1.0e-4f);
    CHECK(std::fabs(to.y - from.y * scale) < 1.0e-4f);
  }

  // The collapsed patch: a plane, so its UV area is its surface area. Doubled, both: 9 quads of
  // sqrt(1 + 0.25) each.
  f64 area = 0.0;
  const u32 collapsed_corners =
      fixture::MixedPieces::k_collapsed_quads * fixture::MixedPieces::k_collapsed_quads * 6u;
  for (u32 k = 0; k < collapsed_corners; k += 3) {
    const Vec2 a = solved.uv[solved.corners[pieces.collapsed_index + k]];
    const Vec2 b = solved.uv[solved.corners[pieces.collapsed_index + k + 1]];
    const Vec2 c = solved.uv[solved.corners[pieces.collapsed_index + k + 2]];
    const f64 ax = static_cast<f64>(a.x);
    const f64 ay = static_cast<f64>(a.y);
    area += std::fabs((static_cast<f64>(b.x) - ax) * (static_cast<f64>(c.y) - ay) -
                      (static_cast<f64>(c.x) - ax) * (static_cast<f64>(b.y) - ay));
  }
  CHECK(area == doctest::Approx(18.0 * std::sqrt(1.25)).epsilon(1.0e-5));
}

// A piece is a job, taken largest first by whichever thread is free; without a pool the pieces are
// solved one after the other in their own order, which is what the step did before there were jobs.
// Each pool is asked three times, since which thread takes which piece differs from run to run.
TEST_CASE("atlas: the pieces' solves are the same bytes on any number of threads") {
  const fixture::MixedPieces pieces = fixture::mixed_pieces();
  ProxyUvMesh serial = pieces.start;
  const ConformalReport one = refine_conformal(pieces.mesh, nullptr, serial);
  REQUIRE_FALSE(same_bytes(serial.uv, pieces.start.uv));
  REQUIRE(one.shared_vertices == 0);  // or no pool would be used below
  for (const u32 workers : {1u, 2u, 8u}) {
    CAPTURE(workers);
    jobs::JobSystemConfig config;
    config.performance_workers = workers;
    config.efficiency_workers = 1;
    config.pin_threads = false;
    jobs::JobSystem pool(config);
    for (u32 run = 0; run < 3; ++run) {
      CAPTURE(run);
      ProxyUvMesh parallel = pieces.start;
      const ConformalReport many = refine_conformal(pieces.mesh, &pool, parallel);
      CHECK(same_bytes(parallel.uv, serial.uv));
      CHECK(many.pieces == one.pieces);
      CHECK(many.largest_piece == one.largest_piece);
      CHECK(many.pieces_projected == one.pieces_projected);
      CHECK(many.pieces_flattened == one.pieces_flattened);
    }
  }
}

// Two pieces that hold one UV vertex: the later is solved from where the earlier put the vertex and
// has the last word on it, so there is one right order and no solving them at once. The expected
// UVs come from two calls, each given one piece's triangles, so they rest neither on what one call
// carries from a piece to the next nor on a pool. Whole outputs are compared. Were these pieces
// jobs, the waiting thread would take the last one queued first. Of the two triangles, equal in
// size, that is the second piece: the wrong order, or, with a worker on the first, one of them
// reading the index the other has just given the vertex. The two patches are queued the larger
// first, so the waiting thread begins with the first piece, as it should, and the bytes differ
// only if a worker takes the second meanwhile: likely, and not certain.
TEST_CASE("atlas: pieces that share a vertex are solved in their order on any number of threads") {
  const fixture::SharedVertex fixtures[2] = {fixture::shared_pair(), fixture::shared_patches()};
  for (const fixture::SharedVertex& shared : fixtures) {
    CAPTURE(shared.start.corners.size());
    const auto one_by_one = [&shared](u32 first, u32 second) {
      ProxyUvMesh solved = shared.start;
      for (const u32 piece : {first, second}) {
        solved.corners = shared.corners[piece];
        const ConformalReport alone = refine_conformal(shared.mesh, nullptr, solved);
        CHECK(alone.pieces == 1);
        CHECK(alone.shared_vertices == 0);
      }
      return solved.uv;
    };
    const Vector<Vec2> expected = one_by_one(0, 1);
    REQUIRE_FALSE(same_bytes(one_by_one(1, 0), expected));  // or the order would not matter

    ProxyUvMesh serial = shared.start;
    const ConformalReport report = refine_conformal(shared.mesh, nullptr, serial);
    CHECK(report.pieces == 2);
    CHECK(report.shared_vertices == 1);
    CHECK(same_bytes(serial.uv, expected));
    for (const u32 workers : {1u, 2u, 8u}) {
      CAPTURE(workers);
      jobs::JobSystemConfig config;
      config.performance_workers = workers;
      config.efficiency_workers = 1;
      config.pin_threads = false;
      jobs::JobSystem pool(config);
      ProxyUvMesh pooled = shared.start;
      const ConformalReport many = refine_conformal(shared.mesh, &pool, pooled);
      CHECK(many.pieces == 2);
      CHECK(many.shared_vertices == 1);
      CHECK(same_bytes(pooled.uv, expected));
    }
  }

  // The same dropped link with nobody at the other end of it: the corner is in its own triangle's
  // piece and no other, so nothing is shared and the pieces may be solved at once.
  fixture::SharedVertex apart = fixture::shared_pair();
  apart.start.corners = {2u, 0u, 1u};
  CHECK(refine_conformal(apart.mesh, nullptr, apart.start).shared_vertices == 0);
}
