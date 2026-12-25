#pragma once

// The lattice patch test's fixture (roadmap C51, 2026-12-23; docs/subsystems/physics.md, "An
// edge's compliance from a material"): a cube of the module's lattice under a homogeneous stress,
// settled on the backend, and the strain it comes to rest at. One header, because the tests
// (edge_compliance_tests.cpp) and the bench row (bench/patch_bench.cpp) load the same block.
//
// **The loads are the patch test's**: a traction on a face is the stress times each surface
// particle's own share of the face (a whole cell face inside it, half on its edge, a quarter at
// its corner). Under those loads a lattice whose cells are all the same material is in equilibrium
// at an affine deformation, exactly and at any cell size, so the strain is one number and the
// modulus is the stress over it. Both tests are self-equilibrated and nothing is pinned:
//
//   Tension  both x faces pulled apart. The middle plane is held by symmetry, which is a held face
//            on rollers; a pinned face would also stop the block narrowing beside it and add a
//            stiffening that is the grip's and not the material's.
//   Shear    the x and y faces each pushed along the other's axis, the four tractions of a pure
//            shear stress. It is simple shear up to a rotation of the whole block, which no dead
//            load resists and the strain does not see.
//
// **How a particle is given a known force with the module's surface as it is.** The world has no
// per-particle force. A `Spring` attachment adds `(gap / dt - v) * follow_rate * dt` to its
// particle's velocity each step (physics.h's step, the pre-pass); with the anchor a kilometre away
// along the force and the rate tiny, that is `gap * follow_rate` a step in a direction and by an
// amount that the block's millimetres do not change (a part in a million), and a drag of
// `follow_rate * dt`, a part in a billion. So a force F on a particle of inverse mass w is
// `follow_rate = F * w * dt / gap`. The kick lands once a step, so the fixture steps with **one
// iteration**: the backend's iterations are sub-steps of their own (`dt / iterations` each, no
// multiplier carried between them), and a force applied once a sub-step is how it applies gravity.
// A step of 1/960 s at one iteration is the solve of the module's default tick, 60 Hz at two
// sub-steps of eight iterations, with the force constant through it.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/physics/physics.h>

#include <cmath>
#include <span>

namespace engine::physics::patch {

enum class Load : u8 { Tension, Shear };

struct Settings {
  f64 stress_pa = 200.0;       // the traction on each loaded face
  f64 density_kg_m3 = 1000.0;  // every particle weighs this times one cell's volume
  f64 damping_per_s = 0.0;     // the backend's linear damping; what settles the block
  // The load on each of the block's eight corners that the continuum's tractions do not have, as
  // a share of the traction on one cell face (`Cubic::shear_corner_share`, `tension_corner_share`
  // give the lattice's own). **A lattice with body diagonals and Kuhn tetrahedra is not in
  // equilibrium under the continuum's tractions alone**: a sheared cell's body diagonals pull two
  // corners of each z face in and push the other two out, and a cell's six tetrahedra share a
  // face's pressure unevenly between its corners. Both patterns cancel wherever cells meet and are
  // left over where one cell stands alone, at the block's corners. Shear: along z. Tension: along
  // all three axes. Each with the sign of the corner's three outward normals multiplied. With it
  // the affine state is the lattice's equilibrium; at 0 the corners warp and the block reads
  // softer by an amount that thins as the cells do (physics.md has both columns).
  f64 corner_share = 0.0;
  f32 dt_s = 1.0f / 960.0f;     // one iteration a step (above)
  u32 chunk_steps = 240;        // the modulus is looked at once a chunk
  u32 max_steps = 96000;        // and the run gives up here, unsettled
  f64 settled_change = 1.0e-5;  // relative change of the modulus between chunks, twice running
};

struct Result {
  f64 strain[3][3] = {};  // the symmetric part of the fitted deformation gradient, less identity
  f64 modulus_pa = 0.0;   // Tension: stress over the x strain. Shear: stress over twice the xy one
  f64 poisson = 0.0;      // Tension only: minus the mean lateral strain over the x strain
  f64 fit_residual_m = 0.0;  // RMS distance of the particles from the affine fit
  u32 steps = 0;
  bool settled = false;
};

// A patch block in a world: the lattice as built (its compliances the caller's), loaded.
struct Block {
  SoftBodyId body;
  Vector<Vec3> rest;
  Vector<Vec3> now;
  f64 half_extent = 0.0;
};

inline constexpr f32 k_anchor_distance_m = 1000.0f;

// The share of a cell face a surface particle carries along one in-face index.
inline f64 face_share(u32 i, u32 n) noexcept { return i == 0 || i + 1 == n ? 0.5 : 1.0; }

// Creates the loaded block. `iterations` is 1 for a measurement (above); the bench row passes the
// module's default, where the force is an impulse a step and only the cost is read.
inline bool create_block(World& world, const LatticeVolume& lattice, f32 spacing, Load load,
                         const Settings& settings, u32 iterations, f32 step_dt_s, Block& out) {
  const u32 n = lattice.n;
  const f64 h = static_cast<f64>(spacing);
  const f64 mass = settings.density_kg_m3 * h * h * h;
  const f32 inverse_mass = static_cast<f32>(1.0 / mass);
  Vector<f32> inverse_masses(lattice.vertices.size(), inverse_mass);

  // The backend damps a particle's velocity after the kick is in it and before it moves the
  // particle (v = (v + kick) * (1 - damping * dt); gravity is treated the same), so at rest, where
  // v is zero at every step's start, the force that reaches the lattice is the kick's times that
  // factor. The kick is made larger by it, so `stress_pa` is the stress the block holds.
  const f64 undamped = 1.0 - settings.damping_per_s * static_cast<f64>(step_dt_s);
  if (!(undamped > 0.0)) return false;
  Vector<SoftAttachment> attachments;
  const f64 unit_force = settings.stress_pa * h * h;  // on a whole cell face
  for (u32 z = 0; z < n; ++z) {
    for (u32 y = 0; y < n; ++y) {
      for (u32 x = 0; x < n; ++x) {
        const f64 on_x = x == 0 ? -1.0 : (x + 1 == n ? 1.0 : 0.0);  // outward normal's sign
        const f64 on_y = y == 0 ? -1.0 : (y + 1 == n ? 1.0 : 0.0);
        const f64 x_face = on_x * unit_force * face_share(y, n) * face_share(z, n);
        const f64 y_face = on_y * unit_force * face_share(x, n) * face_share(z, n);
        // Tension: sigma_xx, so the x faces are pulled along their normals. Shear: sigma_xy, so
        // an x face is pushed along y and a y face along x. Each corner of the block also takes
        // the lattice's own corner load (`corner_share`, above).
        f64 fx = 0.0;
        f64 fy = 0.0;
        f64 fz = 0.0;
        if (load == Load::Tension) {
          const f64 on_z = z == 0 ? -1.0 : (z + 1 == n ? 1.0 : 0.0);
          const f64 corner = on_x * on_y * on_z * settings.corner_share * unit_force;
          fx = x_face + corner;
          fy = corner;
          fz = corner;
        } else {
          fx = y_face;
          fy = x_face;
          const f64 on_z = z == 0 ? -1.0 : (z + 1 == n ? 1.0 : 0.0);
          fz = on_x * on_y * on_z * settings.corner_share * unit_force;
        }
        const f64 magnitude = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (!(magnitude > 0.0)) continue;
        const u32 vertex = lattice.index(x, y, z);
        const f64 gap = static_cast<f64>(k_anchor_distance_m);
        SoftAttachment attachment;
        attachment.vertex = vertex;
        attachment.kind = AttachmentKind::Spring;
        attachment.local_point =
            lattice.vertices[vertex] + Vec3(static_cast<f32>(fx / magnitude * gap),
                                            static_cast<f32>(fy / magnitude * gap),
                                            static_cast<f32>(fz / magnitude * gap));
        attachment.follow_rate =
            static_cast<f32>(magnitude / mass * static_cast<f64>(step_dt_s) / (gap * undamped));
        attachments.push_back(attachment);
      }
    }
  }

  SoftBodyDesc desc;
  desc.vertices = std::span<const Vec3>(lattice.vertices);
  desc.inverse_masses = std::span<const f32>(inverse_masses);
  desc.edges = std::span<const SoftEdge>(lattice.edges);
  desc.volumes = std::span<const SoftVolumeConstraint>(lattice.volumes);
  desc.attachments = std::span<const SoftAttachment>(attachments);
  desc.iterations = iterations;
  desc.gravity_factor = 0.0f;
  desc.linear_damping = static_cast<f32>(settings.damping_per_s);
  desc.allow_sleeping = false;
  desc.update_position = false;
  if (world.create_soft_body(desc, out.body) != Status::Ok) return false;
  out.rest.assign(lattice.vertices.begin(), lattice.vertices.end());
  out.now.resize(lattice.vertices.size());
  out.half_extent = 0.5 * h * static_cast<f64>(n - 1);
  return true;
}

// The least-squares affine map from the rest positions to the current ones, as a strain. A cube
// of a lattice has the same second moment on every axis and none across them, so the normal
// matrix is a number.
inline void fit_strain(const World& world, Block& block, Load load, f64 stress_pa, Result& out) {
  world.read_soft_body_vertices(block.body, WorldPos::origin(),
                                std::span<Vec3>(block.now.data(), block.now.size()));
  const u32 count = static_cast<u32>(block.rest.size());
  f64 mean[3] = {};
  for (u32 i = 0; i < count; ++i) {
    mean[0] += static_cast<f64>(block.now[i].x);
    mean[1] += static_cast<f64>(block.now[i].y);
    mean[2] += static_cast<f64>(block.now[i].z);
  }
  for (f64& m : mean)
    m /= static_cast<f64>(count);
  f64 cross[3][3] = {};
  f64 moment = 0.0;
  for (u32 i = 0; i < count; ++i) {
    const f64 rest[3] = {static_cast<f64>(block.rest[i].x), static_cast<f64>(block.rest[i].y),
                         static_cast<f64>(block.rest[i].z)};
    const f64 now[3] = {static_cast<f64>(block.now[i].x) - mean[0],
                        static_cast<f64>(block.now[i].y) - mean[1],
                        static_cast<f64>(block.now[i].z) - mean[2]};
    moment += rest[0] * rest[0];
    for (u32 r = 0; r < 3; ++r)
      for (u32 c = 0; c < 3; ++c)
        cross[r][c] += now[r] * rest[c];
  }
  f64 gradient[3][3];
  for (u32 r = 0; r < 3; ++r)
    for (u32 c = 0; c < 3; ++c)
      gradient[r][c] = cross[r][c] / moment;
  f64 residual = 0.0;
  for (u32 i = 0; i < count; ++i) {
    const f64 rest[3] = {static_cast<f64>(block.rest[i].x), static_cast<f64>(block.rest[i].y),
                         static_cast<f64>(block.rest[i].z)};
    const f64 now[3] = {static_cast<f64>(block.now[i].x) - mean[0],
                        static_cast<f64>(block.now[i].y) - mean[1],
                        static_cast<f64>(block.now[i].z) - mean[2]};
    for (u32 r = 0; r < 3; ++r) {
      const f64 fitted =
          gradient[r][0] * rest[0] + gradient[r][1] * rest[1] + gradient[r][2] * rest[2];
      residual += (now[r] - fitted) * (now[r] - fitted);
    }
  }
  out.fit_residual_m = std::sqrt(residual / static_cast<f64>(count));
  for (u32 r = 0; r < 3; ++r)
    for (u32 c = 0; c < 3; ++c)
      out.strain[r][c] = 0.5 * (gradient[r][c] + gradient[c][r]) - (r == c ? 1.0 : 0.0);
  if (load == Load::Tension) {
    out.modulus_pa = stress_pa / out.strain[0][0];
    out.poisson = -0.5 * (out.strain[1][1] + out.strain[2][2]) / out.strain[0][0];
  } else {
    out.modulus_pa = stress_pa / (2.0 * out.strain[0][1]);
    out.poisson = 0.0;
  }
}

// Loads a block of `lattice` and steps it until its modulus has stopped moving.
inline Result run(const LatticeVolume& lattice, f32 spacing, Load load, const Settings& settings) {
  Result result;
  World world;
  WorldOptions options;
  options.max_bodies = 64;
  options.max_body_pairs = 64;
  options.max_contact_constraints = 64;
  if (world.init(options) != Status::Ok) return result;
  Block block;
  if (!create_block(world, lattice, spacing, load, settings, 1, settings.dt_s, block))
    return result;
  f64 last = 0.0;
  u32 quiet = 0;
  while (result.steps < settings.max_steps) {
    for (u32 i = 0; i < settings.chunk_steps; ++i)
      if (world.step(settings.dt_s, 1) != Status::Ok) return result;
    result.steps += settings.chunk_steps;
    fit_strain(world, block, load, settings.stress_pa, result);
    if (!std::isfinite(result.modulus_pa)) return result;
    const f64 change = std::abs(result.modulus_pa - last) / std::abs(result.modulus_pa);
    quiet = change < settings.settled_change ? quiet + 1 : 0;
    last = result.modulus_pa;
    if (quiet >= 2) {
      result.settled = true;
      break;
    }
  }
  return result;
}

// --- what the count of edges says the block should measure (deformable.h's derivation) ---------
//
// The cubic constants of the lattice from its three edge stiffnesses and the volume constraints'
// bulk modulus, and what the two patch tests read off them: Young's modulus along an axis,
// (C11 - C12)(C11 + 2 C12) / (C11 + C12), and the shear modulus on the axes, C44.
struct Cubic {
  f64 c11 = 0.0;
  f64 c12 = 0.0;
  f64 c44 = 0.0;
  f64 volume_bulk = 0.0;    // the volume constraints' share of the bulk modulus
  f64 body_diagonal = 0.0;  // kb / h
  f64 young() const noexcept { return (c11 - c12) * (c11 + 2.0 * c12) / (c11 + c12); }
  f64 poisson() const noexcept { return c12 / (c11 + c12); }
  f64 bulk() const noexcept { return (c11 + 2.0 * c12) / 3.0; }
  f64 slowest_shear() const noexcept { return c44 < 0.5 * (c11 - c12) ? c44 : 0.5 * (c11 - c12); }
  // `Settings::corner_share` for each load. Shear: the body diagonals' corner load, kb / (3 C44 h).
  // Tension: the volume constraints'. A Kuhn cell's six tetrahedra put a third of a face's
  // pressure on each of the two corners its diagonal joins and a sixth on the other two, where
  // the edges put a quarter on each; cells side by side even that out and a block's corner keeps
  // the twelfth, along each of its three normals, of the pressure Kv tr(e) = stress Kv / (3 K).
  f64 shear_corner_share() const noexcept { return body_diagonal / (3.0 * c44); }
  f64 tension_corner_share() const noexcept { return volume_bulk / (36.0 * bulk()); }
};

inline Cubic cubic_of(const LatticeEdgeCompliance& compliance, f64 volume_compliance, f64 cell) {
  const f64 ka = 1.0 / static_cast<f64>(compliance.axis);
  const f64 kf = 1.0 / static_cast<f64>(compliance.face_diagonal);
  const f64 kb = 1.0 / static_cast<f64>(compliance.body_diagonal);
  Cubic cubic;
  cubic.volume_bulk = volume_compliance > 0.0 ? 6.0 * cell * cell * cell / volume_compliance : 0.0;
  cubic.body_diagonal = kb / cell;
  cubic.c44 = (kf + 4.0 * kb / 3.0) / cell;
  cubic.c12 = cubic.c44 + cubic.volume_bulk;
  cubic.c11 = (ka + 2.0 * kf + 4.0 * kb / 3.0) / cell + cubic.volume_bulk;
  return cubic;
}

}  // namespace engine::physics::patch
