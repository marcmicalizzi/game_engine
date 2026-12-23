#pragma once

// Experiment E22's fixture (docs/plan/10-roadmap-risks.md §10.5, roadmap S80,
// docs/experiments/e22-sustained-load.md): a cushion with no core and nothing held, lying on the
// ground, with a rigid plate of a stated multiple of its own mass set down on it and left there.
//
// A header of its own, beside the bench that runs it for sixty seconds, because the unit case in
// tests/e22_cushion_tests.cpp runs the same fixture for a few: a test of a different cushion would
// say nothing about the bench's rows. Nothing here is engine surface and nothing outside this
// module's bench and tests includes it. It measures and changes nothing: the solver, the defaults
// and the sleep setting are the module's, and the cushion is created with sleeping off so that
// what a sleep would have cut short is there to be read.
//
// E19's fixture (e19_bench.cpp) is not shared, on purpose: it is in that file's unnamed namespace,
// its cage is a cube with a two-bone core through it, and its rows have to keep printing what they
// printed. What is repeated here from it, as numbers and not as code, is said at each constant.

#include <core/base/assert.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <core/time/time.h>
#include <domain/physics/physics.h>

#include <cmath>
#include <cstring>
#include <span>

namespace engine::physics::e22 {

// --- the cushion's dimensions ----------------------------------------------------------------
//
// 0.40 m x 0.40 m in plan and 0.10 m thick. The plan is E19's fixture's own side (its cube is
// 0.40 m), so the footprint under the load is the one the tree already measured on. The thickness
// is a quarter of that and **is not from a source**: it stands for a seat cushion, and the figure a
// published seat or mattress dimension would give it is owed (the page says so; roadmap S168).
//
// The cell is a cube of 5 cm, so the lattice is 9 x 3 x 9 = 243 particles: inside ADR-0029's
// default cage (`k_cage_elements_default`, one solve group of 256), and a cubic cell is what
// `volume_compliance_for` is written for. Two cells through the thickness is what that budget buys
// a slab of this shape; the page says what it cannot resolve.
inline constexpr f32 k_cell = 0.05f;
inline constexpr u32 k_particles_wide = 9;  // along x and along z
inline constexpr u32 k_particles_tall = 3;  // along y
inline constexpr f32 k_width = k_cell * static_cast<f32>(k_particles_wide - 1);
inline constexpr f32 k_thickness = k_cell * static_cast<f32>(k_particles_tall - 1);
inline constexpr u32 k_particles = k_particles_wide * k_particles_tall * k_particles_wide;
static_assert(k_particles <= k_cage_elements_default, "e22: the cushion is a default cage");

// The material, each the plan's default as the tree holds it.
//   stiffness            `k_default_stiffness_pa`, 200 kPa. An edge of a cubic cell of side h that
//                        stands for a column of the material h x h in section has stiffness E*h, so
//                        its compliance is 1 / (E*h): 1e-4 m/N at this cell. (E19's hand-set 1e-4
//                        is the same formula's 175 kPa at its 5.71 cm cell, deformable.h.)
//   volume preservation  plan 07 §7.10's 0.8, through `volume_compliance_for`.
//   max strain           plan 07 §7.10's 0.5, enforced (ADR-0029 decision 4).
//   density              plan 07 §7.10's 1000 kg/m3, so the cushion is 16 kg. That is flesh's
//                        density and not a foam's; the loads are multiples of it, as E22 asks.
inline constexpr f32 k_edge_compliance = 1.0f / (k_default_stiffness_pa * k_cell);
inline constexpr f32 k_volume_preservation = 0.8f;
inline constexpr f32 k_max_strain = 0.5f;
inline constexpr f32 k_density = 1000.0f;
inline constexpr f32 k_mass = k_density * k_width * k_thickness * k_width;
// E19's fixture's two contact numbers: friction at the flat contacts, and a particle that
// collides as a sphere of a third of the cell (the backend rests a particle's centre one radius
// off a surface, with one collision plane a particle).
inline constexpr f32 k_friction = 0.6f;
inline constexpr f32 k_particle_radius = 0.33f * k_cell;

// The plate: a rigid box that covers the whole top face with a margin, thick enough that no
// particle can be on its far side after one step.
inline constexpr f32 k_plate_half_width = 0.25f;
inline constexpr f32 k_plate_half_thickness = 0.05f;

// How the plate is set down: it is made touching — its underside one particle radius above the
// highest particle of the settled cushion, which is where the backend's contact holds a surface —
// with no velocity, and let go. The whole weight comes on at once and from no height, so the most
// it can do is swing to about twice the depth it will rest at, a fraction of a millimetre to two
// here. Two gentler hands were tried and both were wrong in this backend, which is worth the
// lines: an upward impulse once a tick that cancels a share of gravity makes the plate rise, a
// quarter of g*dt^2 a tick at two sub-steps, because the step applies gravity a sub-step at a time
// (the "set down" became a drop from where it had hopped to); and putting the plate's velocity
// back to zero before each step takes away the very impulse the cushion holds it up with, so at
// one sub-step the plate sank through the cushion inside three seconds.

// --- the rest criteria the sleep question is asked with ----------------------------------------
//
// The module names none of its own: `World::init` leaves the backend's settings as they are, so
// the criterion is the backend's (Jolt 5.6, PhysicsSettings.h): `mPointVelocitySleepThreshold`
// 0.03 m/s, for `mTimeBeforeSleep` 0.5 s. Its soft-body update compares the largest particle's
// **squared** speed against that threshold unsquared (SoftBodyMotionProperties.cpp, "Test if we
// should go to sleep"), so for a soft body the number acts as 0.03 m2/s2, a speed of 173 mm/s.
// Three readings are evaluated side by side, so the page can say what each would have done:
//
//   Coded     the backend as written: the particles' own velocities, squared, under 0.03, and the
//             plate under 0.03 m/s, for 0.5 s without a break. What `allow_sleeping` would do.
//   Stated    the setting as its comment states it: the particles' own velocities under 0.03 m/s.
//   Observed  0.03 m/s on what an observer sees: each particle's displacement over the tick,
//             divided by the tick. A particle at rest on a surface is handed gravity's speed for
//             one sub-step at a step boundary, which the first two read and this does not.
enum Criterion : u32 { Coded = 0, Stated = 1, Observed = 2, CriterionCount = 3 };
inline constexpr f32 k_sleep_speed = 0.03f;
inline constexpr f32 k_sleep_seconds = 0.5f;
// "Moved after the sleep second" is judged against this: a millimetre, 1% of the thickness.
inline constexpr f32 k_moved_m = 0.001f;

inline const char* criterion_name(u32 criterion) noexcept {
  switch (criterion) {
    case Coded: return "coded";
    case Stated: return "stated";
    case Observed: return "observed";
    default: return "?";
  }
}

struct SleepWatch {
  bool allowed = false;
  u32 run_ticks = 0;         // consecutive ticks under the criterion's speed so far
  u32 allowed_tick = 0;      // the first tick it would have been allowed to sleep, from set-down
  f64 plate_y = 0.0;         // the plate's height at that tick
  f32 moved_m = 0.0f;        // the farthest any particle has since been from where it was then
  f32 plate_moved_m = 0.0f;  // the same for the plate
  Vector<Vec3> at;           // the particles at that tick
};

struct Config {
  u32 load_ratio = 1;  // the plate's mass, in cushions; 0 is the control, no plate at all
  u32 workers = 0;     // 0: no job system, the step runs on the calling thread
  u32 iterations = k_cage_iterations_default;
  u32 sub_steps = k_cage_sub_steps_default;
  // The plate on a vertical guide: before each step its sideways position, its rotation and
  // every velocity but the vertical are put back to zero. Off, the plate is a free body.
  bool guided = true;
};

// What one tick left behind; `Cushion::step` fills it.
struct Tick {
  f64 plate_y = 0.0;     // the plate's underside, metres above the ground plane
  f32 lowest_m = 0.0f;   // the lowest particle's centre; under 0 is through the ground
  f32 highest_m = 0.0f;  // the highest particle's centre
  // Of the particles under the plate's footprint: how far the highest centre is above the plate's
  // underside (negative: below it, and one particle radius below is the contact's own rest), and
  // how many centres are inside the plate's box.
  f32 into_plate_m = 0.0f;
  u32 inside_plate = 0;
  u32 under_plate = 0;  // particles under the footprint at all, of `k_particles`
  // Where the cushion is in the plane: its centroid's distance from where it was built, the
  // centroid itself, and how far it has turned about the vertical (radians, from one diagonal of
  // the top face). A cushion at rest has all three still.
  f32 sideways_m = 0.0f;
  f32 centroid_x = 0.0f;
  f32 centroid_z = 0.0f;
  f32 yaw = 0.0f;
  f32 observed_speed = 0.0f;    // m/s, the largest displacement over the tick / the tick
  f32 backend_speed = 0.0f;     // m/s, the largest of the backend's own particle velocities
  f32 plate_speed = 0.0f;       // m/s, the plate's displacement over the tick / the tick
  f32 guide_sideways_m = 0.0f;  // what the guide removed before the step: sideways travel
  f32 guide_tilt = 0.0f;        // and rotation, as 1 - |w| of the plate's quaternion
  f32 plate_sideways_m = 0.0f;  // after the step: the plate's distance from the axis
  f64 volume = 0.0;             // the tetrahedra's summed volume / the same at rest
  u32 inverted = 0;             // tetrahedra whose signed volume has changed sign
  i64 step_ns = 0;              // wall clock in `World::step` alone
  f32 budget_ms = 0.0f;         // the world's own deformable figure for the step
};

struct Cushion {
  World world;
  Config config;
  SoftBodyId body{};
  BodyId plate{};
  bool plate_made = false;
  Vector<Vec3> rest;  // the lattice as built, in the body's frame
  Vector<SoftVolumeConstraint> tets;
  Vector<Vec3> points;
  Vector<Vec3> previous;
  Vector<Vec3> velocities;
  Vector<f64> rest_tet;  // six times each tetrahedron's signed volume at rest
  f64 rest_volume = 0.0;
  f64 rest_surface_volume = 0.0;  // the same volume from the closed surface: the builder's check
  u32 edge_count = 0;
  u32 face_count = 0;
  f32 dt = 1.0f / 60.0f;
  f32 volume_compliance = 0.0f;
  f32 settled_top = 0.0f;  // the highest centre after settling under its own weight
  f64 plate_y_at_set_down = 0.0;
  f64 previous_plate_y = 0.0;
  u32 ticks_since_set_down = 0;
  Tick last;
  SleepWatch sleep[CriterionCount];

  static WorldPos place(Vec3 local) { return absolute(WorldPos::origin(), local); }
  static Vec3 local_of(WorldPos p) { return relative(p, WorldPos::origin()); }

  static f64 six_volume(Vec3 a, Vec3 b, Vec3 c, Vec3 d) noexcept {
    return static_cast<f64>(dot(b - a, cross(c - a, d - a)));
  }

  void read() {
    ENGINE_VERIFY(world.read_soft_body_vertices(body, WorldPos::origin(),
                                                std::span<Vec3>(points)) == k_particles,
                  "e22: short vertex read");
  }

  // The cushion, on the ground, settled under its own weight; no plate yet.
  void build(const Config& in, jobs::JobSystem* job_system) {
    config = in;
    WorldOptions options;
    options.max_bodies = 16;
    options.max_body_pairs = 4096;
    options.max_contact_constraints = 4096;
    options.job_system = config.workers != 0 ? job_system : nullptr;
    options.worker_count = config.workers;
    ENGINE_VERIFY(world.init(options) == Status::Ok, "e22: world init failed");
    dt = world.step_seconds();

    // Ground: a static box whose top face is the plane y = 0.
    {
      ShapeId shape;
      ENGINE_VERIFY(world.create_box(Vec3(4.0f, 0.5f, 4.0f), shape) == Status::Ok, "e22: ground");
      BodyDesc desc;
      desc.shape = shape;
      desc.transform.position = place(Vec3(0.0f, -0.5f, 0.0f));
      desc.motion = MotionType::Static;
      desc.layer = Layer::Static;
      desc.friction = k_friction;
      BodyId ground;
      ENGINE_VERIFY(world.create_body(desc, ground) == Status::Ok, "e22: ground body");
    }

    // The slab is the module's own lattice, cut: `build_lattice_volume` makes a cube, so a cube
    // nine a side is built and its three lowest layers kept, with every edge and tetrahedron that
    // lies wholly in them. The topology is therefore exactly the builder's, and only the top
    // face, which the cube did not have there, is made here.
    volume_compliance = volume_compliance_for(k_volume_preservation, k_cell);
    const LatticeVolume cube =
        build_lattice_volume(k_particles_wide, k_cell, k_edge_compliance, volume_compliance);
    const u32 n = k_particles_wide;
    constexpr u32 k_dropped = 0xffffffffu;
    Vector<u32> remap(cube.vertices.size());
    const f32 lift = 0.5f * (k_width - k_thickness);  // centres the kept layers on the origin
    for (u32 i = 0; i < cube.vertices.size(); ++i) {
      const u32 layer = (i / n) % n;
      if (layer >= k_particles_tall) {
        remap[i] = k_dropped;
        continue;
      }
      remap[i] = static_cast<u32>(rest.size());
      rest.push_back(cube.vertices[i] + Vec3(0.0f, lift, 0.0f));
    }
    ENGINE_VERIFY(rest.size() == k_particles, "e22: the cut kept the wrong particles");
    Vector<SoftEdge> edges;
    for (const SoftEdge& edge : cube.edges) {
      if (remap[edge.a] == k_dropped || remap[edge.b] == k_dropped) continue;
      edges.push_back(SoftEdge{remap[edge.a], remap[edge.b], edge.compliance});
    }
    for (const SoftVolumeConstraint& tet : cube.volumes) {
      SoftVolumeConstraint kept = tet;
      bool whole = true;
      for (u32 k = 0; k < 4; ++k) {
        kept.vertex[k] = remap[tet.vertex[k]];
        whole = whole && kept.vertex[k] != k_dropped;
      }
      if (whole) tets.push_back(kept);
    }
    Vector<u32> faces;
    for (usize i = 0; i + 2 < cube.faces.size(); i += 3) {
      const u32 a = remap[cube.faces[i]];
      const u32 b = remap[cube.faces[i + 1]];
      const u32 c = remap[cube.faces[i + 2]];
      if (a == k_dropped || b == k_dropped || c == k_dropped) continue;
      faces.push_back(a);
      faces.push_back(b);
      faces.push_back(c);
    }
    // The top face: two triangles a cell, wound so the normal is +y.
    const u32 top = k_particles_tall - 1;
    for (u32 z = 0; z + 1 < n; ++z) {
      for (u32 x = 0; x + 1 < n; ++x) {
        const u32 v00 = remap[cube.index(x, top, z)];
        const u32 v10 = remap[cube.index(x + 1, top, z)];
        const u32 v01 = remap[cube.index(x, top, z + 1)];
        const u32 v11 = remap[cube.index(x + 1, top, z + 1)];
        const u32 quad[6] = {v00, v01, v10, v10, v01, v11};
        for (u32 index : quad)
          faces.push_back(index);
      }
    }
    edge_count = static_cast<u32>(edges.size());
    face_count = static_cast<u32>(faces.size() / 3);

    rest_tet.reserve(tets.size());
    f64 six = 0.0;
    for (const SoftVolumeConstraint& tet : tets) {
      const f64 v = six_volume(rest[tet.vertex[0]], rest[tet.vertex[1]], rest[tet.vertex[2]],
                               rest[tet.vertex[3]]);
      rest_tet.push_back(v);
      six += v < 0.0 ? -v : v;
    }
    rest_volume = six / 6.0;
    f64 surface = 0.0;
    for (usize i = 0; i + 2 < faces.size(); i += 3)
      surface +=
          static_cast<f64>(dot(rest[faces[i]], cross(rest[faces[i + 1]], rest[faces[i + 2]])));
    rest_surface_volume = surface / 6.0;

    Vector<f32> inverse_masses(k_particles);
    const f32 inverse_mass = static_cast<f32>(k_particles) / k_mass;
    for (f32& m : inverse_masses)
      m = inverse_mass;

    SoftBodyDesc desc;
    desc.vertices = std::span<const Vec3>(rest);
    desc.inverse_masses = std::span<const f32>(inverse_masses);
    desc.edges = std::span<const SoftEdge>(edges);
    desc.volumes = std::span<const SoftVolumeConstraint>(tets);
    desc.faces = std::span<const u32>(faces);
    // No attachments: nothing is held. The lowest layer starts one particle radius above the
    // plane, which is where the contact rests it.
    desc.transform.position = place(Vec3(0.0f, 0.5f * k_thickness + k_particle_radius, 0.0f));
    desc.iterations = config.iterations;
    desc.max_strain = k_max_strain;
    desc.friction = k_friction;
    desc.vertex_radius = k_particle_radius;
    desc.allow_sleeping = false;
    ENGINE_VERIFY(world.create_soft_body(desc, body) == Status::Ok, "e22: cushion");

    points.resize(k_particles);
    previous.resize(k_particles);
    velocities.resize(k_particles);
    world.optimize_broad_phase();
  }

  // `ticks` steps under its own weight (two seconds in the bench). Returns the lowest centre, so a
  // caller can hold the settling to the same "nothing under the plane" as the run.
  f32 settle(u32 ticks) {
    f32 lowest = 1.0e30f;
    for (u32 i = 0; i < ticks; ++i) {
      ENGINE_VERIFY(world.step(dt, config.sub_steps) == Status::Ok, "e22: step failed");
      read();
      for (const Vec3& p : points)
        if (p.y < lowest) lowest = p.y;
    }
    settled_top = points[0].y;
    for (const Vec3& p : points)
      if (p.y > settled_top) settled_top = p.y;
    return lowest;
  }

  f32 plate_mass() const noexcept { return static_cast<f32>(config.load_ratio) * k_mass; }

  // Makes the plate touching and still, and lets go. From here `step` runs the guide and the watch.
  // With a load of 0 no plate is made, and what `step` calls the plate's height is the cushion's
  // own top (its highest centre plus the particle's radius): the control, a cushion left alone.
  void set_down() {
    ticks_since_set_down = 0;
    for (SleepWatch& watch : sleep) {
      watch = SleepWatch{};
      watch.at.resize(k_particles);
    }
    if (config.load_ratio == 0) {
      plate_y_at_set_down = static_cast<f64>(settled_top) + static_cast<f64>(k_particle_radius);
      previous_plate_y = plate_y_at_set_down;
      return;
    }
    ShapeId shape;
    ENGINE_VERIFY(
        world.create_box(Vec3(k_plate_half_width, k_plate_half_thickness, k_plate_half_width),
                         shape) == Status::Ok,
        "e22: plate shape");
    BodyDesc desc;
    desc.shape = shape;
    desc.transform.position =
        place(Vec3(0.0f, settled_top + k_particle_radius + k_plate_half_thickness, 0.0f));
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Moving;
    desc.mass = plate_mass();
    desc.friction = k_friction;
    desc.allow_sleeping = false;
    ENGINE_VERIFY(world.create_body(desc, plate) == Status::Ok, "e22: plate");
    plate_made = true;
    plate_y_at_set_down = plate_underside();
    previous_plate_y = plate_y_at_set_down;
  }

  f64 plate_underside() const {
    BodyTransform transform;
    ENGINE_VERIFY(world.body_transform(plate, transform), "e22: plate gone");
    return transform.position.y - static_cast<f64>(k_plate_half_thickness);
  }

  // One tick with the plate on. Only `World::step` is inside the clock.
  void step() {
    Tick tick;
    BodyTransform transform;
    if (plate_made) ENGINE_VERIFY(world.body_transform(plate, transform), "e22: plate gone");
    if (plate_made && config.guided) {
      const Vec3 at = local_of(transform.position);
      tick.guide_sideways_m = length(Vec3(at.x, 0.0f, at.z));
      const f32 w = transform.rotation.w < 0.0f ? -transform.rotation.w : transform.rotation.w;
      tick.guide_tilt = 1.0f - w;
      Vec3 velocity;
      ENGINE_VERIFY(world.body_linear_velocity(plate, velocity), "e22: plate gone");
      BodyTransform guided;
      guided.position = WorldPos{0.0, transform.position.y, 0.0};
      ENGINE_VERIFY(world.set_body_transform(plate, guided), "e22: plate gone");
      ENGINE_VERIFY(world.set_body_velocities(plate, Vec3(0.0f, velocity.y, 0.0f), Vec3{}),
                    "e22: plate gone");
    }
    previous.clear();
    previous.append(std::span<const Vec3>(points));
    const i64 start = time::monotonic_ns();
    ENGINE_VERIFY(world.step(dt, config.sub_steps) == Status::Ok, "e22: step failed");
    tick.step_ns = time::monotonic_ns() - start;
    ++ticks_since_set_down;
    const SoftBodyBudget budget = world.stats().soft_body_budget;
    tick.budget_ms = budget.ambient_ms + budget.hero_ms;

    read();
    ENGINE_VERIFY(world.read_soft_body_velocities(body, std::span<Vec3>(velocities)) == k_particles,
                  "e22: short velocity read");
    Vec3 plate_at{};
    if (plate_made) {
      ENGINE_VERIFY(world.body_transform(plate, transform), "e22: plate gone");
      plate_at = local_of(transform.position);
      tick.plate_y = transform.position.y - static_cast<f64>(k_plate_half_thickness);
      tick.plate_sideways_m = length(Vec3(plate_at.x, 0.0f, plate_at.z));
    }
    tick.lowest_m = points[0].y;
    tick.highest_m = points[0].y;
    tick.into_plate_m = -1.0e30f;
    f32 observed_sq = 0.0f;
    f32 backend_sq = 0.0f;
    f64 sum_x = 0.0;
    f64 sum_z = 0.0;
    const f32 underside = static_cast<f32>(tick.plate_y);
    for (u32 i = 0; i < k_particles; ++i) {
      const Vec3 p = points[i];
      if (p.y < tick.lowest_m) tick.lowest_m = p.y;
      if (p.y > tick.highest_m) tick.highest_m = p.y;
      const f32 moved = length_squared(p - previous[i]);
      if (moved > observed_sq) observed_sq = moved;
      const f32 v = length_squared(velocities[i]);
      if (v > backend_sq) backend_sq = v;
      sum_x += static_cast<f64>(p.x);
      sum_z += static_cast<f64>(p.z);
      if (!plate_made) continue;
      const f32 dx = p.x - plate_at.x;
      const f32 dz = p.z - plate_at.z;
      if (dx < -k_plate_half_width || dx > k_plate_half_width || dz < -k_plate_half_width ||
          dz > k_plate_half_width) {
        continue;
      }
      ++tick.under_plate;
      const f32 above = p.y - underside;
      if (above > tick.into_plate_m) tick.into_plate_m = above;
      if (above > 0.0f && above < 2.0f * k_plate_half_thickness) ++tick.inside_plate;
    }
    if (tick.under_plate == 0) tick.into_plate_m = 0.0f;  // nothing under it: `under_plate` says so
    if (!plate_made)
      tick.plate_y = static_cast<f64>(tick.highest_m) + static_cast<f64>(k_particle_radius);
    tick.observed_speed = std::sqrt(observed_sq) / dt;
    tick.backend_speed = std::sqrt(backend_sq);
    tick.centroid_x = static_cast<f32>(sum_x / static_cast<f64>(k_particles));
    tick.centroid_z = static_cast<f32>(sum_z / static_cast<f64>(k_particles));
    tick.sideways_m = length(Vec3(tick.centroid_x, 0.0f, tick.centroid_z));
    // The turn about the vertical, from the diagonal of the top face that runs from the first
    // particle of the top layer to its last: at rest it points along (1, 0, 1).
    {
      const u32 first = k_particles_wide * (k_particles_tall - 1);
      const u32 far = k_particles - 1;
      const Vec3 d = points[far] - points[first];
      // sin of the angle between (d.x, d.z) and (1, 1), which for a small turn is the angle.
      const f32 len = std::sqrt(d.x * d.x + d.z * d.z);
      tick.yaw = len > 0.0f ? (d.x - d.z) / (len * 1.41421356f) : 0.0f;
    }
    tick.plate_speed = static_cast<f32>((tick.plate_y - previous_plate_y) / static_cast<f64>(dt));
    if (tick.plate_speed < 0.0f) tick.plate_speed = -tick.plate_speed;
    previous_plate_y = tick.plate_y;

    f64 six = 0.0;
    for (u32 i = 0; i < tets.size(); ++i) {
      const SoftVolumeConstraint& tet = tets[i];
      const f64 v = six_volume(points[tet.vertex[0]], points[tet.vertex[1]], points[tet.vertex[2]],
                               points[tet.vertex[3]]);
      if ((v < 0.0) != (rest_tet[i] < 0.0)) ++tick.inverted;
      six += v < 0.0 ? -v : v;
    }
    tick.volume = six / 6.0 / rest_volume;

    // The sleep watch. The island is the cushion and the plate, so both have to be under the
    // speed; the plate's is read as its displacement over the tick in every reading.
    const bool plate_slow = tick.plate_speed <= k_sleep_speed;
    const bool slow[CriterionCount] = {
        plate_slow && backend_sq <= k_sleep_speed,
        plate_slow && tick.backend_speed <= k_sleep_speed,
        plate_slow && tick.observed_speed <= k_sleep_speed,
    };
    const u32 needed = static_cast<u32>(k_sleep_seconds / dt + 0.5f);
    for (u32 c = 0; c < CriterionCount; ++c) {
      SleepWatch& watch = sleep[c];
      if (watch.allowed) {
        for (u32 i = 0; i < k_particles; ++i) {
          const f32 moved = length(points[i] - watch.at[i]);
          if (moved > watch.moved_m) watch.moved_m = moved;
        }
        f64 plate_moved = tick.plate_y - watch.plate_y;
        if (plate_moved < 0.0) plate_moved = -plate_moved;
        if (static_cast<f32>(plate_moved) > watch.plate_moved_m)
          watch.plate_moved_m = static_cast<f32>(plate_moved);
        continue;
      }
      watch.run_ticks = slow[c] ? watch.run_ticks + 1 : 0;
      if (watch.run_ticks >= needed) {
        watch.allowed = true;
        watch.allowed_tick = ticks_since_set_down;
        watch.plate_y = tick.plate_y;
        watch.at.clear();
        watch.at.append(std::span<const Vec3>(points));
      }
    }
    last = tick;
  }
};

// The bits of a height, for a comparison that is not a tolerance.
inline u64 bits_of(f64 value) noexcept {
  u64 bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

}  // namespace engine::physics::e22
