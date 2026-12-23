// Experiment E19 (docs/plan/09-testing-profiling.md §9.6, docs/plan/10-roadmap-risks.md §10.5,
// docs/experiments/e19-lattice-cage.md): a lattice cage around a rigid two-bone core, pressed
// to 30% of its depth by a kinematic plate, held, and released. It decides whether the lattice
// is ADR-0026's v1 cage kind and what the default element, iteration, and sub-step budgets are.
//
// Three benchmarks, because the question has two halves that want different harnesses:
//
//   physics.e19.tick        the cost grid. Build the fixture, press it, hold it, and let the
//                           bench harness time steady-state ticks under load — 3 element counts
//                           x 3 worker counts x 3 iteration counts x 2 sub-step counts. The
//                           harness's own JSON lines carry the timing.
//   physics.e19.press       the physics. One full press-hold-release per timed iteration,
//                           printing strain, volume, recovery, and interpenetration as a JSON
//                           line of its own, swept over element, iteration, and sub-step counts
//                           (worker count does not enter: the world is deterministic in it).
//   physics.e19.sustained   E22's shape, which costs nothing extra here: the same cage under a
//                           rigid load of 1x and 5x its own mass for 20 s, for creep,
//                           oscillation, plane penetration, and volume drift.
//
// Re-running this elsewhere (the Titan X baseline machine, docs/ci/self-hosted-runners.md):
//
//   engine_physics_bench.exe --filter=physics.e19.tick --json=e19-tick.jsonl
//   engine_physics_bench.exe --filter=physics.e19.press --repeats=1 --warmup=0 --quiet
//   engine_physics_bench.exe --filter=physics.e19.sustained --repeats=1 --warmup=0 --quiet
//
// The last two print one `{...}` line per configuration, so their stdout is a JSON-lines file.
// The `#` lines describe the fixture. Debug builds only smoke-run benchmarks, so the debug
// fixture is deliberately tiny; every number in the write-up comes from msvc-release.
//
// Since ADR-0029 the grids carry a `mode` dimension: `fixed` has both decisions in — the volume
// compliance derived from the cell size and the authored `limits.max_strain` enforced — `unfixed`
// is the fixture as the experiment first ran, and `clamp-only` and `conversion-only` turn one of
// the two on at a time so that a row that moved can say *which* change moved it. The controls run
// in the same session as the fixed grid, so the write-up compares rows taken minutes apart on a
// machine whose state is recorded, not rows taken months apart on a machine whose state was not.

#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <core/time/time.h>
#include <domain/physics/contact_depth.h>
#include <domain/physics/physics.h>
#include <foundation/bench/bench.h>

#include <cmath>
#include <cstdio>
#include <thread>

using namespace engine;
using namespace engine::physics;

namespace {

// The experiment's world is built round the origin: its frame is the world's (ADR-0053).
WorldPos place(Vec3 local) { return absolute(WorldPos::origin(), local); }
Vec3 local_of(WorldPos p) { return relative(p, WorldPos::origin()); }

// --- the fixture's dimensions ----------------------------------------------------------------
//
// One geometry for every element count, so the sweep is about cage *resolution* and not about
// cage size: the cube is always 0.40 m on a side and the spacing follows from n.

constexpr f32 k_cage_side = 0.40f;
constexpr f32 k_ground_gap = 0.02f;
// Foam and flesh, not steel. A cage at 1e-6 edge compliance is effectively inextensible and
// pressing 30% out of it is a fight the solver does not win (domain/physics/tests).
constexpr f32 k_edge_compliance = 1.0e-4f;
// **Not the same number as the edge compliance, and not by a little.** XPBD divides the
// constraint's compliance by dt^2 and compares it against the sum of inverse masses times the
// squared constraint gradient. For an edge the gradient is 1, so at 0.19 kg a particle that sum
// is about 10 and a compliance of 1e-4 (0.36 after the dt^2 division) is a stiff edge. For a
// tetrahedron's volume the gradient is an *area*, so for a 6 cm cell the same sum is about
// 1e-4 — four orders of magnitude smaller — and a compliance of 1e-4 does not soften the
// constraint, it switches it off. Measured: at 1e-4 the cage loses a third of its volume under
// the press and never gets it back (0.67 of rest an hour later, 68 mm RMS from its rest pose);
// at 1e-8 it returns to 1.000 of rest within one step of the plate leaving.
//
// 1e-8 is the number the first run of this experiment found by hand, and it is what the
// `unfixed` control mode below still uses. The fixed mode asks
// `volume_compliance_for(preservation, cell)` for it instead (ADR-0029 decision 3), which is the
// same material expressed as a number an artist can author and a generator can rescale: at this
// fixture's 5.71 cm cell the plan's default preservation of 0.8 is 4.2e-9, and 1e-8 is a
// preservation of 0.63. The two modes are what separate "the conversion works" from "the
// experiment was re-run on a different day".
constexpr f32 k_volume_compliance_hand_tuned = 1.0e-8f;
// plan 07 §7.10's defaults, which the fixed mode authors against instead of hand-tuning.
constexpr f32 k_volume_preservation = 0.8f;
constexpr f32 k_max_strain = 0.5f;
// plan 07 §7.10's default: element mass is density x element volume.
constexpr f32 k_density = 1000.0f;
// The core's two bones: a shallow elbow in the XY plane, well inside the cage.
constexpr f32 k_bone_radius = 0.040f;
// "A stiff spring rather than a weld" (plan 05 §5.14). At a 60 Hz step this closes half the
// gap to the bone each step, so bone-adjacent tissue tracks but still lags and still carries
// momentum, which is what makes the interpenetration count a measurement rather than a
// tautology.
constexpr f32 k_attach_follow_rate = 30.0f;
// The shell of cage vertices just outside the bone surface is what hangs off the bone.
constexpr f32 k_attach_band = 0.045f;
// A thick plate, not a sheet: soft-body particles are points to the solver and one flung a few
// centimetres in a step can end up on the far side of a thin obstacle (domain/physics/tests).
constexpr f32 k_plate_half = 0.20f;
// Friction at the cage's two flat contacts. It is a fixture parameter and not a detail: a cage
// gripped top and bottom cannot bulge sideways, and a volume it cannot displace it has to lose.
constexpr f32 k_contact_friction = 0.6f;

// A CTest smoke run (`--smoke`, in every build) only checks that the fixture runs, so it gets a
// four-a-side cage and phases twelve times shorter, decided at run time from the harness's flag
// rather than from the build type: the release grid registers 54 variants, and at full length
// they cost a hosted CI runner minutes it is billed for.
constexpr u32 k_smoke_side = 4;
u32 step_scale() { return bench::smoke_mode() ? 12 : 1; }
u32 scaled(u32 steps) {
  const u32 s = steps / step_scale();
  return s < 2 ? 2 : s;
}

// Phase lengths at 60 Hz. The press is 0.5 s, the hold 1 s, the release 0.33 s, and the
// recovery window 3 s (E19 asks for the shape 1 s after release, which is inside it).
u32 settle_steps() { return scaled(150); }
u32 press_steps() { return scaled(30); }
u32 hold_steps() { return scaled(60); }
u32 lift_steps() { return scaled(20); }
u32 recover_steps() { return scaled(180); }
u32 one_second() { return scaled(60); }

// --- the configuration grid ---------------------------------------------------------------
//
// One i64 per benchmark variant is all `ENGINE_BENCH_ARGS` carries, so the five dimensions are
// packed into a decimal key that stays readable in the result name: 512080162 is 512 elements,
// 8 workers, 16 iterations, 2 sub-steps with ADR-0029's fixes in, and 1512080162 is the same
// configuration as the experiment first ran it.
//
// `mode` is the control. ADR-0029 changed two things about the fixture — where the volume
// compliance comes from and whether the authored strain limit is enforced — and a re-run on a
// different day cannot tell "the fixes did this" from "the machine was quieter this time" unless
// both are measured in the same session. So the unfixed configurations run beside the fixed ones
// and the write-up compares rows taken minutes apart rather than months apart.

// ADR-0029 changed two independent things, so the control has four settings rather than two: a
// row that moves needs to say *which* change moved it.
enum class Mode : u32 {
  Fixed = 0,          // both: the compliance conversion and the enforced strain limit
  Unfixed = 1,        // neither: the experiment exactly as it first ran
  ClampOnly = 2,      // the hand-tuned 1e-8 compliance, with the limit enforced
  ConversionOnly = 3  // the conversion, with nothing enforcing the limit
};

const char* mode_name(Mode mode) {
  switch (mode) {
    case Mode::Fixed: return "fixed";
    case Mode::Unfixed: return "unfixed";
    case Mode::ClampOnly: return "clamp-only";
    case Mode::ConversionOnly: return "conversion-only";
  }
  return "?";
}

constexpr i64 e19_key(i64 elements, i64 workers, i64 iterations, i64 sub_steps, i64 mode = 0) {
  return mode * 1000000000 + elements * 1000000 + workers * 10000 + iterations * 10 + sub_steps;
}

struct Config {
  u32 elements = 0;
  u32 workers = 0;
  u32 iterations = 0;
  u32 sub_steps = 0;
  Mode mode = Mode::Fixed;

  bool converts() const noexcept { return mode == Mode::Fixed || mode == Mode::ConversionOnly; }
  bool clamps() const noexcept { return mode == Mode::Fixed || mode == Mode::ClampOnly; }
};

Config decode(i64 key) {
  Config c;
  c.mode = static_cast<Mode>(static_cast<u32>(key / 1000000000));
  c.elements = static_cast<u32>((key / 1000000) % 1000);
  c.workers = static_cast<u32>((key / 10000) % 100);
  c.iterations = static_cast<u32>((key / 10) % 1000);
  c.sub_steps = static_cast<u32>(key % 10);
  return c;
}

// 343, 512, and 729 particles are 7, 8, and 9 a side: the nominal 300 / 500 / 800 of the plan's
// E19 row, rounded to what a regular lattice can actually be.
[[maybe_unused]] u32 lattice_side(u32 elements) {
  u32 n = 2;
  while ((n + 1) * (n + 1) * (n + 1) <= elements)
    ++n;
  return n;
}

// --- small geometry helpers -----------------------------------------------------------------

f32 distance_to_segment(Vec3 p, Vec3 a, Vec3 b) noexcept {
  const Vec3 ab = b - a;
  const f32 len_sq = length_squared(ab);
  const f32 t = len_sq > 0.0f ? clamp(dot(p - a, ab) / len_sq, 0.0f, 1.0f) : 0.0f;
  return length(p - (a + ab * t));
}

Quat rotation_from_y(Vec3 dir) noexcept {
  const Vec3 up(0.0f, 1.0f, 0.0f);
  const f32 d = clamp(dot(up, dir), -1.0f, 1.0f);
  if (d > 0.9999f) return Quat::identity();
  if (d < -0.9999f) return quat_from_axis_angle(Vec3(1.0f, 0.0f, 0.0f), k_pi);
  return quat_from_axis_angle(cross(up, dir), std::acos(d));
}

struct Extent {
  f32 min = 0.0f;
  f32 max = 0.0f;
  f32 size() const noexcept { return max - min; }
};

Extent vertical_extent(std::span<const Vec3> points) noexcept {
  Extent e{points[0].y, points[0].y};
  for (const Vec3& p : points) {
    if (p.y < e.min) e.min = p.y;
    if (p.y > e.max) e.max = p.y;
  }
  return e;
}

// Enclosed volume of a closed, outward-wound triangle surface, by the divergence theorem. The
// lattice builder's `faces` are exactly that surface.
f64 surface_volume(std::span<const Vec3> points, std::span<const u32> faces) noexcept {
  f64 six_v = 0.0;
  for (usize i = 0; i + 2 < faces.size(); i += 3) {
    const Vec3 a = points[faces[i]];
    const Vec3 b = points[faces[i + 1]];
    const Vec3 c = points[faces[i + 2]];
    six_v += static_cast<f64>(dot(a, cross(b, c)));
  }
  return six_v / 6.0;
}

// --- the scene ------------------------------------------------------------------------------

struct Bone {
  Vec3 a{};
  Vec3 b{};
  BodyId body{};
  BodyTransform transform;
};

struct Scene {
  World world;
  LatticeVolume lattice;
  SoftBodyId cage{};
  BodyId plate{};
  Bone bones[2];
  Vector<Vec3> points;
  Vector<Vec3> settled;
  Vector<f32> rest_lengths;
  u32 vertex_count = 0;
  u32 rigid_attachments = 0;
  u32 spring_attachments = 0;
  u32 attached_inside_core = 0;
  f32 dt = 1.0f / 60.0f;
  u32 sub_steps = 1;
  f32 cage_origin_y = 0.0f;
  f32 total_mass = 0.0f;
  f32 rest_height = 0.0f;
  f64 rest_volume = 0.0;
  f32 plate_y = 0.0f;
  f32 spacing = 0.0f;
  f32 volume_compliance = 0.0f;
  f32 max_strain = 0.0f;
  // ADR-0029's budget, sampled every step of the phase the budget is written against: the cage
  // held under the press with its full contact set.
  f64 budget_ms_sum = 0.0;
  f64 budget_ms_peak = 0.0;
  u32 budget_samples = 0;
  f64 clamp_sweeps_sum = 0.0;
  u32 clamp_sweeps_peak = 0;
  u32 clamp_saturated_ticks = 0;

  void sample_budget() {
    const SoftBodyBudget budget = world.stats().soft_body_budget;
    const f64 ms = static_cast<f64>(budget.ambient_ms) + static_cast<f64>(budget.hero_ms);
    budget_ms_sum += ms;
    if (ms > budget_ms_peak) budget_ms_peak = ms;
    clamp_sweeps_sum += static_cast<f64>(budget.strain_clamp_sweeps);
    if (budget.strain_clamp_sweeps > clamp_sweeps_peak)
      clamp_sweeps_peak = budget.strain_clamp_sweeps;
    if (budget.strain_clamp_saturated) ++clamp_saturated_ticks;
    ++budget_samples;
  }
  f64 clamp_sweeps_mean() const noexcept {
    return budget_samples != 0 ? clamp_sweeps_sum / static_cast<f64>(budget_samples) : 0.0;
  }
  f64 budget_ms_mean() const noexcept {
    return budget_samples != 0 ? budget_ms_sum / static_cast<f64>(budget_samples) : 0.0;
  }

  void read() {
    ENGINE_VERIFY(world.read_soft_body_vertices(cage, WorldPos::origin(),
                                                std::span<Vec3>(points)) == vertex_count,
                  "e19: short vertex read");
  }

  // True when a cage particle is strictly inside a bone's capsule.
  bool inside_core(Vec3 p) const noexcept {
    for (const Bone& bone : bones)
      if (distance_to_segment(p, bone.a, bone.b) < k_bone_radius) return true;
    return false;
  }

  void step() {
    // The core is kinematically driven every step, as plan 05 §5.14's flow requires: animation
    // writes the skeleton and the solver reads it. It is held still here because E19 is about
    // compression around a rigid internal structure; bone-driven motion is E20's question.
    for (const Bone& bone : bones)
      ENGINE_VERIFY(world.move_kinematic(bone.body, bone.transform, dt), "e19: bone gone");
    ENGINE_VERIFY(world.step(dt, sub_steps) == Status::Ok, "e19: step failed");
  }

  // Driven, not teleported: a kinematic body that reaches its target in one step is what pushes
  // dynamic things instead of passing through them.
  void move_plate(f32 y) {
    plate_y = y;
    BodyTransform target;
    target.position = place(Vec3(0.0f, plate_y, 0.0f));
    ENGINE_VERIFY(world.move_kinematic(plate, target, dt), "e19: plate gone");
  }

  // Teleported, which is only ever right while the plate is clear of everything: driving it
  // there instead would give it a metre per step of velocity and fire it through the cage.
  void place_plate(f32 y) {
    plate_y = y;
    BodyTransform target;
    target.position = place(Vec3(0.0f, plate_y, 0.0f));
    ENGINE_VERIFY(world.set_body_transform(plate, target), "e19: plate gone");
  }

  void build(const Config& config, jobs::JobSystem* job_system);
  void settle();
};

void Scene::build(const Config& config, jobs::JobSystem* job_system) {
  const u32 n = bench::smoke_mode() ? k_smoke_side : lattice_side(config.elements);
  spacing = k_cage_side / static_cast<f32>(n - 1);
  // The two things ADR-0029 changed about this fixture. `Unfixed` is the experiment as it first
  // ran: a hand-tuned volume compliance and an authored strain limit that nothing read.
  volume_compliance = config.converts() ? volume_compliance_for(k_volume_preservation, spacing)
                                        : k_volume_compliance_hand_tuned;
  max_strain = config.clamps() ? k_max_strain : 0.0f;

  WorldOptions options;
  options.max_bodies = 64;
  options.max_body_pairs = 8192;
  options.max_contact_constraints = 8192;
  options.job_system = job_system;
  options.worker_count = config.workers;
  ENGINE_VERIFY(world.init(options) == Status::Ok, "e19: world init failed");
  dt = world.step_seconds();
  sub_steps = config.sub_steps;

  // Ground: a static box whose top face is at y = 0.
  {
    ShapeId shape;
    ENGINE_VERIFY(world.create_box(Vec3(4.0f, 0.5f, 4.0f), shape) == Status::Ok, "e19: ground");
    BodyDesc desc;
    desc.shape = shape;
    desc.transform.position = place(Vec3(0.0f, -0.5f, 0.0f));
    desc.motion = MotionType::Static;
    desc.layer = Layer::Static;
    desc.friction = k_contact_friction;
    BodyId body;
    ENGINE_VERIFY(world.create_body(desc, body) == Status::Ok, "e19: ground body");
  }

  cage_origin_y = 0.5f * k_cage_side + k_ground_gap;

  // The two-bone core, a shallow elbow in the XY plane through the cage's centre. Kinematic, so
  // it is infinitely heavy to the cage and to the plate alike.
  const Vec3 joint(0.0f, cage_origin_y + 0.02f, 0.0f);
  bones[0].a = Vec3(-0.15f, cage_origin_y - 0.02f, 0.0f);
  bones[0].b = joint;
  bones[1].a = joint;
  bones[1].b = Vec3(0.15f, cage_origin_y - 0.02f, 0.0f);
  for (Bone& bone : bones) {
    const Vec3 axis = bone.b - bone.a;
    ShapeId shape;
    ENGINE_VERIFY(world.create_capsule(0.5f * length(axis), k_bone_radius, shape) == Status::Ok,
                  "e19: bone shape");
    BodyDesc desc;
    desc.shape = shape;
    desc.transform.position = place((bone.a + bone.b) * 0.5f);
    desc.transform.rotation = rotation_from_y(normalize(axis));
    desc.motion = MotionType::Kinematic;
    desc.layer = Layer::Kinematic;
    desc.friction = 0.6f;
    bone.transform = desc.transform;
    ENGINE_VERIFY(world.create_body(desc, bone.body) == Status::Ok, "e19: bone body");
  }

  // The cage.
  lattice = build_lattice_volume(n, spacing, k_edge_compliance, volume_compliance);
  vertex_count = static_cast<u32>(lattice.vertices.size());
  total_mass = k_density * k_cage_side * k_cage_side * k_cage_side;
  const f32 inverse_mass = static_cast<f32>(vertex_count) / total_mass;
  for (f32& m : lattice.inverse_masses)
    m = inverse_mass;

  // Attachments. A cage generated from a signed distance field around a skeleton has elements
  // that fall *inside* the bone and elements that sit just outside it, and ADR-0026 binds both
  // to the bone. The two kinds map onto exactly that split: inside the bone is Rigid, because
  // an element inside the bone must not be pushable out of it; the shell just outside is
  // Spring, because that is tissue, and tissue lags, carries momentum, and can be pressed
  // towards the bone. Only the second kind can produce an interpenetration, which is what
  // makes "no element passes through the core" a measurement and not a tautology.
  Vector<SoftAttachment> attachments;
  for (u32 i = 0; i < vertex_count; ++i) {
    const Vec3 world_point = lattice.vertices[i] + Vec3(0.0f, cage_origin_y, 0.0f);
    f32 best = 1.0e30f;
    u32 best_bone = 0;
    for (u32 b = 0; b < 2; ++b) {
      const f32 d = distance_to_segment(world_point, bones[b].a, bones[b].b);
      if (d < best) {
        best = d;
        best_bone = b;
      }
    }
    if (best > k_bone_radius + k_attach_band) continue;
    SoftAttachment attachment;
    attachment.vertex = i;
    attachment.body = bones[best_bone].body;
    // The anchor in the bone's local frame, which is where the particle rests.
    const BodyTransform& bone_transform = bones[best_bone].transform;
    const Vec3 offset = world_point - local_of(bone_transform.position);
    attachment.local_point = rotate(conjugate(bone_transform.rotation), offset);
    if (best < k_bone_radius) {
      attachment.kind = AttachmentKind::Rigid;
      ++rigid_attachments;
      ++attached_inside_core;
    } else {
      attachment.kind = AttachmentKind::Spring;
      attachment.follow_rate = k_attach_follow_rate;
      ++spring_attachments;
    }
    attachments.push_back(attachment);
  }

  SoftBodyDesc desc;
  desc.vertices = std::span<const Vec3>(lattice.vertices);
  desc.inverse_masses = std::span<const f32>(lattice.inverse_masses);
  desc.edges = std::span<const SoftEdge>(lattice.edges);
  desc.volumes = std::span<const SoftVolumeConstraint>(lattice.volumes);
  desc.faces = std::span<const u32>(lattice.faces);
  desc.attachments = std::span<const SoftAttachment>(attachments);
  desc.transform.position = place(Vec3(0.0f, cage_origin_y, 0.0f));
  desc.iterations = config.iterations;
  desc.max_strain = max_strain;
  desc.friction = k_contact_friction;
  // Particles are points to the solver unless they are given a radius, and a point that ends up
  // inside a collider is pushed out through whichever face is nearest — which, for a particle
  // driven a few millimetres into a plate by a press, is as often the side as the bottom. A
  // radius of a third of the cell catches the contact before that happens; it is also the
  // honest reading of a cage element, which stands for a lump of material and not a point.
  desc.vertex_radius = 0.33f * spacing;
  desc.allow_sleeping = false;
  ENGINE_VERIFY(world.create_soft_body(desc, cage) == Status::Ok, "e19: cage");

  // The plate, parked clear above.
  {
    ShapeId shape;
    ENGINE_VERIFY(world.create_box(Vec3(0.5f, k_plate_half, 0.5f), shape) == Status::Ok,
                  "e19: plate shape");
    BodyDesc plate_desc;
    plate_desc.shape = shape;
    plate_desc.transform.position = place(Vec3(0.0f, 1.5f, 0.0f));
    plate_desc.motion = MotionType::Kinematic;
    plate_desc.layer = Layer::Kinematic;
    plate_desc.friction = k_contact_friction;
    ENGINE_VERIFY(world.create_body(plate_desc, plate) == Status::Ok, "e19: plate");
    plate_y = local_of(plate_desc.transform.position).y;
  }

  points.resize(vertex_count);
  settled.resize(vertex_count);
  rest_lengths.reserve(lattice.edges.size());
  for (const SoftEdge& edge : lattice.edges)
    rest_lengths.push_back(length(lattice.vertices[edge.a] - lattice.vertices[edge.b]));
  world.optimize_broad_phase();
}

void Scene::settle() {
  for (u32 i = 0; i < settle_steps(); ++i)
    step();
  read();
  settled.clear();
  settled.append(std::span<const Vec3>(points));
  rest_height = vertical_extent(std::span<const Vec3>(points)).size();
  rest_volume = surface_volume(std::span<const Vec3>(points), std::span<const u32>(lattice.faces));
}

// The largest edge stretch ratio in the current pose: E19's "element strain".
f32 max_stretch(const Scene& scene) noexcept {
  f32 worst = 0.0f;
  for (u32 i = 0; i < scene.lattice.edges.size(); ++i) {
    const SoftEdge& edge = scene.lattice.edges[i];
    const f32 rest = scene.rest_lengths[i];
    if (!(rest > 0.0f)) continue;
    const f32 ratio = length(scene.points[edge.a] - scene.points[edge.b]) / rest;
    if (ratio > worst) worst = ratio;
  }
  return worst;
}

u32 interpenetration_count(const Scene& scene) noexcept {
  u32 count = 0;
  for (u32 i = 0; i < scene.vertex_count; ++i) {
    // The particles that are inside the core by construction are the Rigid-attached ones; they
    // are the bone, not something that passed through it.
    if (scene.inside_core(scene.settled[i])) continue;
    if (scene.inside_core(scene.points[i])) ++count;
  }
  return count;
}

f32 rms_offset_mm(const Scene& scene) noexcept {
  f64 sum = 0.0;
  for (u32 i = 0; i < scene.vertex_count; ++i)
    sum += static_cast<f64>(length_squared(scene.points[i] - scene.settled[i]));
  return static_cast<f32>(1000.0 * std::sqrt(sum / static_cast<f64>(scene.vertex_count)));
}

// --- reporting ------------------------------------------------------------------------------

// A benchmark body runs once per timed iteration and again for the calibration and warmup
// passes, and the fixture is deterministic, so the JSON line would otherwise be printed nine
// times per configuration. One line per key is what a reader wants.
// `tag` keeps the three benchmarks apart: they share configuration keys, and without it the
// first one to run would silence the others.
bool report_once(i64 key, u32 tag) {
  const i64 id = key * 8 + static_cast<i64>(tag);
  static i64 seen[128];
  static u32 count = 0;
  for (u32 i = 0; i < count; ++i)
    if (seen[i] == id) return false;
  ENGINE_VERIFY(count < 128, "e19: more configurations than the report table holds");
  seen[count++] = id;
  return true;
}

void print_fixture(const char* what, const Scene& scene, const Config& config) {
  std::printf(
      "# e19 %s: build=%s mode=%s elements=%u edges=%u tets=%u faces=%u workers=%u iterations=%u "
      "sub_steps=%u solve_width=%u attach_rigid=%u attach_spring=%u mass=%.1fkg cell=%.4fm "
      "volume_compliance=%.3e max_strain=%.2f\n",
      what, ENGINE_DEBUG ? "debug" : "release", mode_name(config.mode), scene.vertex_count,
      static_cast<u32>(scene.lattice.edges.size()), static_cast<u32>(scene.lattice.volumes.size()),
      static_cast<u32>(scene.lattice.faces.size() / 3), config.workers, config.iterations,
      config.sub_steps, soft_body_solve_width(scene.vertex_count), scene.rigid_attachments,
      scene.spring_attachments, static_cast<f64>(scene.total_mass), static_cast<f64>(scene.spacing),
      static_cast<f64>(scene.volume_compliance), static_cast<f64>(scene.max_strain));
}

// --- the cost grid --------------------------------------------------------------------------

// Bring the fixture to the state whose tick cost the budget is written against: the cage held
// at 70% of its rest height with its full contact set, the core inside it, and the plate on
// top. A falling or resting cage touches less and measures less.
void press_and_hold(Scene& scene) {
  scene.settle();
  const Extent extent = vertical_extent(std::span<const Vec3>(scene.points));
  const f32 target = extent.min + 0.70f * scene.rest_height + k_plate_half;
  scene.place_plate(extent.max + k_plate_half + 0.005f);
  const f32 travel = (scene.plate_y - target) / static_cast<f32>(press_steps());
  for (u32 i = 0; i < press_steps(); ++i) {
    scene.move_plate(scene.plate_y - travel);
    scene.step();
  }
  for (u32 i = 0; i < hold_steps(); ++i) {
    scene.move_plate(target);
    scene.step();
  }
}

#if ENGINE_DEBUG
// The debug grid only has to prove the harness runs; the release grid is the experiment.
#define ENGINE_E19_TICK_ARGS e19_key(343, 1, 4, 1), e19_key(729, 4, 16, 2)
#else
// The 216-particle rows are ADR-0029's default T0 cage — at most one 256-vertex solve group — and
// the three `Unfixed` rows at the end are the same cages without the strain clamp, which is what
// makes the clamp's cost a subtraction rather than an estimate.
#define ENGINE_E19_TICK_ARGS                                                                       \
  e19_key(216, 1, 8, 1), e19_key(216, 1, 8, 2), e19_key(216, 4, 8, 1), e19_key(216, 4, 8, 2),      \
      e19_key(216, 8, 8, 1), e19_key(216, 8, 8, 2), e19_key(216, 1, 8, 1, 1),                      \
      e19_key(343, 1, 8, 1, 1), e19_key(512, 1, 8, 1, 1), e19_key(729, 1, 8, 1, 1),                \
      e19_key(343, 1, 4, 1), e19_key(343, 1, 4, 2), e19_key(343, 1, 8, 1), e19_key(343, 1, 8, 2),  \
      e19_key(343, 1, 16, 1), e19_key(343, 1, 16, 2), e19_key(343, 4, 4, 1),                       \
      e19_key(343, 4, 4, 2), e19_key(343, 4, 8, 1), e19_key(343, 4, 8, 2), e19_key(343, 4, 16, 1), \
      e19_key(343, 4, 16, 2), e19_key(343, 8, 4, 1), e19_key(343, 8, 4, 2), e19_key(343, 8, 8, 1), \
      e19_key(343, 8, 8, 2), e19_key(343, 8, 16, 1), e19_key(343, 8, 16, 2),                       \
      e19_key(512, 1, 4, 1), e19_key(512, 1, 4, 2), e19_key(512, 1, 8, 1), e19_key(512, 1, 8, 2),  \
      e19_key(512, 1, 16, 1), e19_key(512, 1, 16, 2), e19_key(512, 4, 4, 1),                       \
      e19_key(512, 4, 4, 2), e19_key(512, 4, 8, 1), e19_key(512, 4, 8, 2), e19_key(512, 4, 16, 1), \
      e19_key(512, 4, 16, 2), e19_key(512, 8, 4, 1), e19_key(512, 8, 4, 2), e19_key(512, 8, 8, 1), \
      e19_key(512, 8, 8, 2), e19_key(512, 8, 16, 1), e19_key(512, 8, 16, 2),                       \
      e19_key(729, 1, 4, 1), e19_key(729, 1, 4, 2), e19_key(729, 1, 8, 1), e19_key(729, 1, 8, 2),  \
      e19_key(729, 1, 16, 1), e19_key(729, 1, 16, 2), e19_key(729, 4, 4, 1),                       \
      e19_key(729, 4, 4, 2), e19_key(729, 4, 8, 1), e19_key(729, 4, 8, 2), e19_key(729, 4, 16, 1), \
      e19_key(729, 4, 16, 2), e19_key(729, 8, 4, 1), e19_key(729, 8, 4, 2), e19_key(729, 8, 8, 1), \
      e19_key(729, 8, 8, 2), e19_key(729, 8, 16, 1), e19_key(729, 8, 16, 2)
#endif

}  // namespace

ENGINE_BENCH_ARGS(physics_e19_tick, "physics.e19.tick", ENGINE_E19_TICK_ARGS) {
  const Config config = decode(state.arg());
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = config.workers;
  jobs::JobSystem job_system(job_config);

  Scene scene;
  scene.build(config, &job_system);
  press_and_hold(scene);
  if (report_once(state.arg(), 1)) print_fixture("tick", scene, config);

  while (state.keep_running())
    scene.step();
  state.set_items(scene.vertex_count);
}

// --- the press cycle ------------------------------------------------------------------------

namespace {

struct PressResult {
  f32 rest_height = 0.0f;
  f32 pressed_ratio = 0.0f;
  f32 peak_strain = 0.0f;
  f32 held_strain = 0.0f;
  f32 height_ratio_plus_1s = 0.0f;
  f64 volume_min_load = 0.0;
  f64 volume_at_release = 0.0;
  f64 volume_plus_1s = 0.0;
  f32 recovery_ms = -1.0f;
  f32 rms_mm = 0.0f;
  u32 interpenetration_peak = 0;
  u32 interpenetration_ticks = 0;
  f64 hold_us_per_tick = 0.0;
  bool diverged = false;
  f32 diverged_ms = -1.0f;
};

PressResult run_press_cycle(Scene& scene) {
  PressResult result;
  scene.settle();
  result.rest_height = scene.rest_height;
  const Extent extent = vertical_extent(std::span<const Vec3>(scene.points));
  const f32 floor = extent.min;
  const f32 target = floor + 0.70f * scene.rest_height + k_plate_half;

  result.volume_min_load = 1.0;
  // A cage whose cells invert under the press can leave the solver with no way back, and what
  // comes out the far side is not a large number but a NaN. Detecting it and freezing the
  // metrics at the last finite pose is the difference between a row that says "diverged at
  // 0.68 s" and a row full of `nan` that a reader has to work out for themselves.
  u32 sample_tick = 0;
  const auto sample = [&scene, &result, &sample_tick]() {
    ++sample_tick;
    if (result.diverged) return false;
    scene.read();
    for (const Vec3& p : scene.points) {
      // Not only "is it a number". A cage can leave the fixture at a hundred million metres and
      // still be finite — 729 elements at sixteen iterations and two sub-steps did exactly that
      // while the clamp's velocity correction was at the wrong time scale — and a row of finite
      // nonsense flagged `diverged: false` is worse than one flagged `nan`. The fixture is a
      // 0.4 m cube on a 4 m ground plane, so anything past a kilometre has left.
      if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
          length_squared(p) < 1.0e6f) {
        continue;
      }
      result.diverged = true;
      result.diverged_ms = 1000.0f * static_cast<f32>(sample_tick) * scene.dt;
      return false;
    }
    const f32 strain = max_stretch(scene);
    if (strain > result.peak_strain) result.peak_strain = strain;
    const u32 inside = interpenetration_count(scene);
    if (inside > result.interpenetration_peak) result.interpenetration_peak = inside;
    if (inside > 0) ++result.interpenetration_ticks;
    return true;
  };

  // Press: 30% of the cage's depth over half a second.
  scene.place_plate(extent.max + k_plate_half + 0.005f);
  const f32 travel = (scene.plate_y - target) / static_cast<f32>(press_steps());
  for (u32 i = 0; i < press_steps(); ++i) {
    scene.move_plate(scene.plate_y - travel);
    scene.step();
    if (!sample()) continue;
    const f64 ratio = surface_volume(std::span<const Vec3>(scene.points),
                                     std::span<const u32>(scene.lattice.faces)) /
                      scene.rest_volume;
    if (ratio < result.volume_min_load) result.volume_min_load = ratio;
  }

  // Hold, and time it. Only the step is inside the clock: reading the particles back and
  // walking 3,258 edges for the strain costs more than the step does, and timing that would be
  // measuring the harness. The bench harness's own `physics.e19.tick` is the authority on cost
  // either way; this number is here so that a single scenario run carries its own.
  i64 hold_ns = 0;
  for (u32 i = 0; i < hold_steps(); ++i) {
    scene.move_plate(target);
    const i64 step_start = time::monotonic_ns();
    scene.step();
    hold_ns += time::monotonic_ns() - step_start;
    // ADR-0029's budget, over the phase it is written against.
    scene.sample_budget();
    if (!sample()) continue;
    const f64 ratio = surface_volume(std::span<const Vec3>(scene.points),
                                     std::span<const u32>(scene.lattice.faces)) /
                      scene.rest_volume;
    if (ratio < result.volume_min_load) result.volume_min_load = ratio;
  }
  result.hold_us_per_tick = static_cast<f64>(hold_ns) / 1000.0 / static_cast<f64>(hold_steps());
  if (!result.diverged) {
    result.pressed_ratio =
        vertical_extent(std::span<const Vec3>(scene.points)).size() / scene.rest_height;
    // Strain in the held pose, as against the peak over the whole run: the peak is a transient
    // of the press and the held value is what the material is actually asked to carry.
    result.held_strain = max_stretch(scene);
  }

  // Release: lift the plate clear. The recovery clock starts here, because this is when the
  // load comes off — measuring from the end of the lift would credit the cage with the 0.33 s
  // it spends recovering while the plate is still moving away.
  u32 since_release = 0;
  const auto watch_recovery = [&scene, &result, &since_release]() {
    ++since_release;
    if (result.recovery_ms < 0.0f &&
        vertical_extent(std::span<const Vec3>(scene.points)).size() >= 0.95f * scene.rest_height) {
      result.recovery_ms = 1000.0f * static_cast<f32>(since_release) * scene.dt;
    }
  };
  for (u32 i = 0; i < lift_steps(); ++i) {
    scene.move_plate(scene.plate_y + 0.05f);
    scene.step();
    if (!sample()) continue;
    watch_recovery();
  }
  if (!result.diverged) {
    result.volume_at_release = surface_volume(std::span<const Vec3>(scene.points),
                                              std::span<const u32>(scene.lattice.faces)) /
                               scene.rest_volume;
  }

  // Recover, watching for 95% of the rest height and for the shape one second later.
  for (u32 i = 0; i < recover_steps(); ++i) {
    scene.step();
    if (!sample()) continue;
    watch_recovery();
    if (i + 1 == one_second()) {
      result.volume_plus_1s = surface_volume(std::span<const Vec3>(scene.points),
                                             std::span<const u32>(scene.lattice.faces)) /
                              scene.rest_volume;
      result.rms_mm = rms_offset_mm(scene);
      result.height_ratio_plus_1s =
          vertical_extent(std::span<const Vec3>(scene.points)).size() / scene.rest_height;
    }
  }
  return result;
}

void print_press(i64 key, const Config& config, const Scene& scene, const PressResult& r) {
  std::printf(
      "{\"experiment\":\"e19\",\"case\":\"press\",\"key\":%lld,\"build\":\"%s\",\"mode\":\"%s\","
      "\"elements\":%u,\"edges\":%u,\"tets\":%u,\"solve_width\":%u,\"workers\":%u,"
      "\"iterations\":%u,\"sub_steps\":%u,\"attach_rigid\":%u,\"attach_spring\":%u,"
      "\"mass_kg\":%.1f,\"cell_m\":%.5f,\"volume_compliance\":%.4e,\"max_strain\":%.2f,"
      "\"rest_height_m\":%.5f,\"pressed_height_ratio\":%.4f,"
      "\"peak_strain\":%.4f,\"held_strain\":%.4f,\"volume_min_under_load\":%.4f,"
      "\"volume_at_release\":%.4f,\"volume_plus_1s\":%.4f,\"height_ratio_plus_1s\":%.4f,"
      "\"recovery_ms\":%.1f,\"rms_mm_plus_1s\":%.4f,"
      "\"interpenetration_peak\":%u,\"interpenetration_ticks\":%u,\"hold_us_per_tick\":%.1f,"
      "\"budget_ms_mean\":%.4f,\"budget_ms_peak\":%.4f,"
      "\"clamp_sweeps_mean\":%.2f,\"clamp_sweeps_peak\":%u,\"clamp_saturated_ticks\":%u,"
      "\"diverged\":%s,\"diverged_ms\":%.1f}\n",
      static_cast<long long>(key), ENGINE_DEBUG ? "debug" : "release", mode_name(config.mode),
      scene.vertex_count, static_cast<u32>(scene.lattice.edges.size()),
      static_cast<u32>(scene.lattice.volumes.size()), soft_body_solve_width(scene.vertex_count),
      config.workers, config.iterations, config.sub_steps, scene.rigid_attachments,
      scene.spring_attachments, static_cast<f64>(scene.total_mass), static_cast<f64>(scene.spacing),
      static_cast<f64>(scene.volume_compliance), static_cast<f64>(scene.max_strain),
      static_cast<f64>(r.rest_height), static_cast<f64>(r.pressed_ratio),
      static_cast<f64>(r.peak_strain), static_cast<f64>(r.held_strain), r.volume_min_load,
      r.volume_at_release, r.volume_plus_1s, static_cast<f64>(r.height_ratio_plus_1s),
      static_cast<f64>(r.recovery_ms), static_cast<f64>(r.rms_mm), r.interpenetration_peak,
      r.interpenetration_ticks, r.hold_us_per_tick, scene.budget_ms_mean(), scene.budget_ms_peak,
      scene.clamp_sweeps_mean(), scene.clamp_sweeps_peak, scene.clamp_saturated_ticks,
      r.diverged ? "true" : "false", static_cast<f64>(r.diverged_ms));
}

#if ENGINE_DEBUG
#define ENGINE_E19_PRESS_ARGS e19_key(343, 4, 8, 1)
#else
// The physics sweep. Worker count is fixed at 8 because the world is deterministic in it: the
// cage's shape does not depend on how many ways the solve was split (the soft-body parallel
// test asserts it), so sweeping workers here would measure nothing the cost grid does not.
//
// The four `Unfixed` keys at the end are the control: the two configurations that latched at 512
// particles, the one that diverged at 343, and the one that latched at 729, run in the same
// session as the fixed grid so that "the fixes did this" is a comparison and not a claim.
#define ENGINE_E19_PRESS_ARGS                                                                      \
  e19_key(216, 8, 8, 1), e19_key(216, 8, 8, 2), e19_key(343, 8, 4, 1), e19_key(343, 8, 4, 2),      \
      e19_key(343, 8, 8, 1), e19_key(343, 8, 8, 2), e19_key(343, 8, 16, 1),                        \
      e19_key(343, 8, 16, 2), e19_key(512, 8, 4, 1), e19_key(512, 8, 4, 2), e19_key(512, 8, 8, 1), \
      e19_key(512, 8, 8, 2), e19_key(512, 8, 16, 1), e19_key(512, 8, 16, 2),                       \
      e19_key(729, 8, 4, 1), e19_key(729, 8, 4, 2), e19_key(729, 8, 8, 1), e19_key(729, 8, 8, 2),  \
      e19_key(729, 8, 16, 1), e19_key(729, 8, 16, 2), e19_key(343, 8, 16, 2, 1),                   \
      e19_key(512, 8, 8, 1, 1), e19_key(512, 8, 8, 2, 1), e19_key(729, 8, 8, 2, 1),                \
      e19_key(343, 8, 16, 2, 2), e19_key(343, 8, 16, 2, 3), e19_key(512, 8, 16, 2, 2),             \
      e19_key(512, 8, 16, 2, 3), e19_key(729, 8, 16, 2, 2), e19_key(729, 8, 16, 2, 3),             \
      e19_key(512, 8, 16, 2, 1), e19_key(729, 8, 16, 2, 1)
#endif

}  // namespace

ENGINE_BENCH_ARGS(physics_e19_press, "physics.e19.press", ENGINE_E19_PRESS_ARGS) {
  const Config config = decode(state.arg());
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = config.workers;
  jobs::JobSystem job_system(job_config);

  while (state.keep_running()) {
    Scene scene;
    scene.build(config, &job_system);
    const PressResult result = run_press_cycle(scene);
    bench::keep(result.peak_strain);
    if (report_once(state.arg(), 2)) {
      print_fixture("press", scene, config);
      print_press(state.arg(), config, scene, result);
    }
  }
  state.set_items(press_steps() + hold_steps() + lift_steps() + recover_steps());
}

// --- sustained load (E22's shape) -------------------------------------------------------------

namespace {

u32 sustained_steps() { return scaled(1200); }  // 20 s at 60 Hz

struct SustainedResult {
  f32 height_at_2s = 0.0f;
  f32 height_at_end = 0.0f;
  f32 creep_mm = 0.0f;
  f32 oscillation_mm = 0.0f;
  f32 speed_mm_s_at_2s = 0.0f;
  f32 speed_mm_s_at_end = 0.0f;
  f32 plane_penetration_mm = 0.0f;
  f64 volume_at_end = 0.0;
  f64 us_per_tick = 0.0;
};

SustainedResult run_sustained(Scene& scene, f32 load_ratio) {
  SustainedResult result;
  scene.settle();

  // A rigid block of `load_ratio` times the cage's own mass, dropped onto it from just above.
  ShapeId shape;
  ENGINE_VERIFY(scene.world.create_box(Vec3(0.18f, 0.09f, 0.18f), shape) == Status::Ok,
                "e19: load shape");
  BodyDesc desc;
  desc.shape = shape;
  const Extent extent = vertical_extent(std::span<const Vec3>(scene.points));
  desc.transform.position = place(Vec3(0.0f, extent.max + 0.10f, 0.0f));
  desc.motion = MotionType::Dynamic;
  desc.layer = Layer::Moving;
  desc.mass = load_ratio * scene.total_mass;
  desc.friction = 0.6f;
  desc.allow_sleeping = false;
  BodyId load;
  ENGINE_VERIFY(scene.world.create_body(desc, load) == Status::Ok, "e19: load body");

  Vector<Vec3> previous(scene.vertex_count);
  const auto speed_mm_s = [&scene, &previous]() {
    f32 worst = 0.0f;
    for (u32 i = 0; i < scene.vertex_count; ++i) {
      const f32 v = length(scene.points[i] - previous[i]) / scene.dt;
      if (v > worst) worst = v;
    }
    return 1000.0f * worst;
  };

  f32 min_height_after_2s = 1.0e30f;
  f32 max_height_after_2s = 0.0f;
  const u32 settle_under_load = one_second() * 2;
  const i64 start = time::monotonic_ns();
  for (u32 i = 0; i < sustained_steps(); ++i) {
    previous.clear();
    previous.append(std::span<const Vec3>(scene.points));
    scene.step();
    scene.sample_budget();
    scene.read();
    const Extent now = vertical_extent(std::span<const Vec3>(scene.points));
    if (now.min < -result.plane_penetration_mm * 0.001f)
      result.plane_penetration_mm = -1000.0f * now.min;
    if (i + 1 == settle_under_load) {
      result.height_at_2s = now.size();
      result.speed_mm_s_at_2s = speed_mm_s();
    }
    if (i + 1 > settle_under_load) {
      if (now.size() < min_height_after_2s) min_height_after_2s = now.size();
      if (now.size() > max_height_after_2s) max_height_after_2s = now.size();
    }
    if (i + 1 == sustained_steps()) {
      result.height_at_end = now.size();
      result.speed_mm_s_at_end = speed_mm_s();
      result.volume_at_end = surface_volume(std::span<const Vec3>(scene.points),
                                            std::span<const u32>(scene.lattice.faces)) /
                             scene.rest_volume;
    }
  }
  result.us_per_tick =
      static_cast<f64>(time::monotonic_ns() - start) / 1000.0 / static_cast<f64>(sustained_steps());
  result.creep_mm = 1000.0f * (result.height_at_2s - result.height_at_end);
  result.oscillation_mm = 1000.0f * (max_height_after_2s - min_height_after_2s);
  return result;
}

void print_sustained(const Config& config, const Scene& scene, f32 load_ratio,
                     const SustainedResult& r) {
  std::printf(
      "{\"experiment\":\"e19\",\"case\":\"sustained\",\"build\":\"%s\",\"mode\":\"%s\","
      "\"elements\":%u,"
      "\"workers\":%u,\"iterations\":%u,\"sub_steps\":%u,\"seconds\":%.1f,\"load_ratio\":%.1f,"
      "\"load_kg\":%.1f,\"max_strain\":%.2f,\"volume_compliance\":%.4e,"
      "\"height_at_2s_m\":%.5f,\"height_at_end_m\":%.5f,\"creep_mm\":%.3f,"
      "\"oscillation_mm\":%.3f,\"speed_mm_s_at_2s\":%.3f,\"speed_mm_s_at_end\":%.3f,"
      "\"plane_penetration_mm\":%.3f,\"volume_at_end\":%.4f,\"us_per_tick\":%.1f,"
      "\"budget_ms_mean\":%.4f,\"budget_ms_peak\":%.4f}\n",
      ENGINE_DEBUG ? "debug" : "release", mode_name(config.mode), scene.vertex_count,
      config.workers, config.iterations, config.sub_steps,
      static_cast<f64>(sustained_steps()) * static_cast<f64>(scene.dt),
      static_cast<f64>(load_ratio), static_cast<f64>(load_ratio * scene.total_mass),
      static_cast<f64>(scene.max_strain), static_cast<f64>(scene.volume_compliance),
      static_cast<f64>(r.height_at_2s), static_cast<f64>(r.height_at_end),
      static_cast<f64>(r.creep_mm), static_cast<f64>(r.oscillation_mm),
      static_cast<f64>(r.speed_mm_s_at_2s), static_cast<f64>(r.speed_mm_s_at_end),
      static_cast<f64>(r.plane_penetration_mm), r.volume_at_end, r.us_per_tick,
      scene.budget_ms_mean(), scene.budget_ms_peak);
}

}  // namespace

// E22's scenario at E19's fixture: the cage carrying a rigid body of 1x and of 5x its own mass
// for twenty seconds. It shares the cage, the core, and the ground with the press case, so it
// is early data for E22 rather than E22 itself — that row wants sixty seconds and a cushion
// without a rigid core in it.
ENGINE_BENCH_ARGS(physics_e19_sustained, "physics.e19.sustained", 1, 5) {
  const f32 load_ratio = static_cast<f32>(state.arg());
  Config config;
  config.elements = 512;
  config.workers = 8;
  config.iterations = 8;
  config.sub_steps = 1;

  jobs::JobSystemConfig job_config;
  job_config.performance_workers = config.workers;
  jobs::JobSystem job_system(job_config);

  while (state.keep_running()) {
    Scene scene;
    scene.build(config, &job_system);
    const SustainedResult result = run_sustained(scene, load_ratio);
    bench::keep(result.creep_mm);
    if (report_once(state.arg(), 3)) {
      print_fixture("sustained", scene, config);
      print_sustained(config, scene, load_ratio, result);
    }
  }
  state.set_items(sustained_steps());
}

// --- S77 (2026-12-23): a fixture that can answer the two failing criteria ----------------------
//
// docs/experiments/e19-lattice-cage.md, "The fixture that can answer". Three rows, all new, and
// nothing above this line is changed by them, so the tables the rows above produced stay
// reproducible:
//
//   physics.e19.force    the press by force: a guided plate of finite mass set on the cage, its
//                        weight ramped in over the press's half second, held until it is at rest,
//                        then taken away. "Volume within 5% of rest under load" is read here.
//   physics.e19.depth    the kinematic press of `physics.e19.press`, step for step, with the
//                        interpenetration read as a depth beside the old centre-inside count.
//   physics.e19.budget   ADR-0029's wall-clock budget: one, eight and sixteen default cages held
//                        under the press in one world, the world's own `soft_body_budget` as a
//                        ratio to the ambient 1.5 ms, with the machine's state.
//
//   engine_physics_bench --filter=physics.e19.force --repeats=1 --warmup=0 --quiet
//   engine_physics_bench --filter=physics.e19.depth --repeats=1 --warmup=0 --quiet
//   engine_physics_bench --filter=physics.e19.budget --repeats=1 --warmup=0 --quiet
//
// Each prints one `{...}` line per configuration, as the press and sustained rows do.

namespace {

// These rows keep a table of their own, so that the one above (128 entries, shared by the three
// original rows) is not what bounds how many configurations a later row may add.
bool report_once_s77(i64 key, u32 tag) {
  const i64 id = key * 8 + static_cast<i64>(tag);
  static i64 seen[64];
  static u32 count = 0;
  for (u32 i = 0; i < count; ++i)
    if (seen[i] == id) return false;
  ENGINE_VERIFY(count < 64, "e19: more S77 configurations than the report table holds");
  seen[count++] = id;
  return true;
}

// The same judgement `run_press_cycle`'s sampler makes: a number, and still in the fixture.
bool pose_is_sane(const Scene& scene) noexcept {
  for (const Vec3& p : scene.points) {
    if (!(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
          length_squared(p) < 1.0e6f)) {
      return false;
    }
  }
  return true;
}

f64 volume_ratio(const Scene& scene) noexcept {
  return surface_volume(std::span<const Vec3>(scene.points),
                        std::span<const u32>(scene.lattice.faces)) /
         scene.rest_volume;
}

// --- interpenetration as a depth ---------------------------------------------------------------
//
// **Which radius.** The backend resolves a particle against a rigid shape by moving its centre
// until it is `SoftBodyDesc::vertex_radius` outside the shape's surface, so the contact the solver
// actually has is between the bone's capsule and a sphere of that radius, not a point and not the
// cage's half cell. `Scene::build` sets it to 0.33 of the cell; this is that expression again,
// because the scene does not keep it.
f32 particle_radius(const Scene& scene) noexcept { return 0.33f * scene.spacing; }

// The depth past which a particle is counted. Plan 09 §9.6 states one for contact against a soft
// volume (E21: "max penetration <= 10% of the mean cage cell size") and none for E19, so this is
// E21's, said here so that nobody takes it for a measured threshold.
constexpr f32 k_depth_threshold_cells = 0.10f;

// A particle's depth into the core: the deeper of its depths into the two bones.
f32 core_depth(const Scene& scene, Vec3 p) noexcept {
  const f32 radius = particle_radius(scene);
  f32 deepest = -1.0e30f;
  for (const Bone& bone : scene.bones) {
    const f32 depth = capsule_contact_depth(p, radius, bone.a, bone.b, k_bone_radius);
    if (depth > deepest) deepest = depth;
  }
  return deepest;
}

// What a run's depth sampling adds up to. Everything is over the **free** particles, which are
// the ones `interpenetration_count` counts over: a particle whose settled centre is inside a bone
// is the bone (it is Rigid-attached and cannot move), not something that passed through it.
struct DepthTracker {
  f32 threshold_m = 0.0f;
  u32 free_particles = 0;
  // The settled pose, before anything presses: the Spring-attached shell rests against the bone
  // with the attachment pulling it in and the contact pushing it out, so some depth is there by
  // construction and a reader needs it to tell the press's share.
  f32 settled_deepest_m = -1.0e30f;
  u32 settled_past = 0;
  u32 settled_touching = 0;
  // Over every sampled tick of the run.
  f32 deepest_m = -1.0e30f;    // the deepest any free particle got
  f32 deepening_m = 0.0f;      // the most any free particle gained over its settled depth
  u32 past_peak = 0;           // the most free particles past the threshold in one tick
  u32 past_ticks = 0;          // ticks with at least one more past it than the settled pose had
  u32 touching_peak = 0;       // the most with any overlap at all (depth > 0) in one tick
  u32 centre_inside_peak = 0;  // the old measure, beside it: `interpenetration_count`

  void begin(const Scene& scene) {
    threshold_m = k_depth_threshold_cells * scene.spacing;
    for (u32 i = 0; i < scene.vertex_count; ++i) {
      if (scene.inside_core(scene.settled[i])) continue;
      ++free_particles;
      const f32 depth = core_depth(scene, scene.settled[i]);
      if (depth > settled_deepest_m) settled_deepest_m = depth;
      if (depth > threshold_m) ++settled_past;
      if (depth > 0.0f) ++settled_touching;
    }
  }

  // After `scene.read()`.
  void sample(const Scene& scene) {
    u32 past = 0;
    u32 touching = 0;
    for (u32 i = 0; i < scene.vertex_count; ++i) {
      if (scene.inside_core(scene.settled[i])) continue;
      const f32 depth = core_depth(scene, scene.points[i]);
      if (depth > deepest_m) deepest_m = depth;
      // Depth gained is counted from the particle's own settled depth, or from first touch when
      // it settled clear of the bone: the distance it closed before touching is not depth.
      const f32 settled_depth = core_depth(scene, scene.settled[i]);
      const f32 gained = depth - (settled_depth > 0.0f ? settled_depth : 0.0f);
      if (gained > deepening_m) deepening_m = gained;
      if (depth > threshold_m) ++past;
      if (depth > 0.0f) ++touching;
    }
    if (past > past_peak) past_peak = past;
    if (past > settled_past) ++past_ticks;
    if (touching > touching_peak) touching_peak = touching;
    const u32 centres = interpenetration_count(scene);
    if (centres > centre_inside_peak) centre_inside_peak = centres;
  }
};

// The depth keys of a JSON line, the same in the force row and the depth row.
void print_depth_fields(const Scene& scene, const DepthTracker& d) {
  std::printf(
      "\"particle_radius_mm\":%.3f,\"bone_radius_mm\":%.1f,\"free_particles\":%u,"
      "\"depth_threshold_mm\":%.3f,\"centre_inside_peak\":%u,"
      "\"depth_settled_deepest_mm\":%.3f,\"depth_settled_past\":%u,\"depth_settled_touching\":%u,"
      "\"depth_deepest_mm\":%.3f,\"depth_deepening_mm\":%.3f,\"depth_past_peak\":%u,"
      "\"depth_past_ticks\":%u,\"depth_touching_peak\":%u",
      1000.0 * static_cast<f64>(particle_radius(scene)), 1000.0 * static_cast<f64>(k_bone_radius),
      d.free_particles, 1000.0 * static_cast<f64>(d.threshold_m), d.centre_inside_peak,
      1000.0 * static_cast<f64>(d.settled_deepest_m), d.settled_past, d.settled_touching,
      1000.0 * static_cast<f64>(d.deepest_m), 1000.0 * static_cast<f64>(d.deepening_m), d.past_peak,
      d.past_ticks, d.touching_peak);
}

// --- the kinematic press, read by depth --------------------------------------------------------

// `run_press_cycle`'s plate schedule, step for step — settle, 30% of the depth over the press,
// the hold, the lift at 0.05 m a step, the recovery — with nothing read but the depth. The world
// is deterministic, so `centre_inside_peak` here is `interpenetration_peak` of the press row at
// the same key; a run where the two differ has a schedule that drifted from the one above.
//
// `held_gap_m` is what the held plate leaves over the core: from the plate's underside down to the
// top of the bones at the elbow. It is a property of the fixture, known before a step is taken,
// and it is smaller than a particle is wide at every cage size here — so a particle that is still
// over the elbow when the plate arrives overlaps the plate or the bone whatever the solver does.
DepthTracker run_kinematic_depth(Scene& scene, bool& diverged, f32& held_gap_m) {
  DepthTracker depth;
  diverged = false;
  scene.settle();
  depth.begin(scene);
  const Extent extent = vertical_extent(std::span<const Vec3>(scene.points));
  const f32 target = extent.min + 0.70f * scene.rest_height + k_plate_half;
  held_gap_m = (target - k_plate_half) - (scene.bones[0].b.y + k_bone_radius);
  const auto sample = [&scene, &depth, &diverged]() {
    if (diverged) return;
    scene.read();
    if (!pose_is_sane(scene)) {
      diverged = true;
      return;
    }
    depth.sample(scene);
  };

  scene.place_plate(extent.max + k_plate_half + 0.005f);
  const f32 travel = (scene.plate_y - target) / static_cast<f32>(press_steps());
  for (u32 i = 0; i < press_steps(); ++i) {
    scene.move_plate(scene.plate_y - travel);
    scene.step();
    sample();
  }
  for (u32 i = 0; i < hold_steps(); ++i) {
    scene.move_plate(target);
    scene.step();
    sample();
  }
  for (u32 i = 0; i < lift_steps(); ++i) {
    scene.move_plate(scene.plate_y + 0.05f);
    scene.step();
    sample();
  }
  for (u32 i = 0; i < recover_steps(); ++i) {
    scene.step();
    sample();
  }
  return depth;
}

void print_depth(i64 key, const Config& config, const Scene& scene, const DepthTracker& depth,
                 bool diverged, f32 held_gap_m) {
  std::printf(
      "{\"experiment\":\"e19\",\"case\":\"depth\",\"press\":\"kinematic\",\"key\":%lld,"
      "\"build\":\"%s\",\"mode\":\"%s\",\"elements\":%u,\"workers\":%u,\"iterations\":%u,"
      "\"sub_steps\":%u,\"cell_m\":%.5f,\"held_gap_mm\":%.3f,",
      static_cast<long long>(key), ENGINE_DEBUG ? "debug" : "release", mode_name(config.mode),
      scene.vertex_count, config.workers, config.iterations, config.sub_steps,
      static_cast<f64>(scene.spacing), 1000.0 * static_cast<f64>(held_gap_m));
  print_depth_fields(scene, depth);
  std::printf(",\"diverged\":%s}\n", diverged ? "true" : "false");
}

// --- the press by force ------------------------------------------------------------------------
//
// **The force.** A dead weight: a plate whose mass is `load` times the cage's own, so the force is
// that mass times the world's gravity. The two loads are the ones plan 09 §9.6 and plan 10 §10.5
// state for a sustained load on a soft volume (E22: "a rigid body of 1x and of 5x its mass"), and
// the ones this file's sustained row already carries: 64 kg and 320 kg on this cage, 627.8 N and
// 3,139 N, 3.9 kPa and 19.6 kPa over its 0.4 m square top. **They are the plan's, not a measured
// human load**: roadmap S77 asked for a force grounded in a published seating or
// anthropometric source, none could be read where the row was built, and the experiment's page
// says so and what is owed.
//
// **The plate is guided**, as a press's platen is. After every step it is put back on the cage's
// vertical axis with no tilt, keeping its height and its vertical speed. Left free, a metre-wide
// plate on a 0.4 m block leans and walks off it, which is a real thing a loose weight does and not
// the press the criterion is about. The engine wraps no constraint yet (physics.h lists them as
// not wrapped), so the guide is the harness's, through calls a game has.
//
// **The force comes on over the press's half second**: an upward impulse each step cancels the
// part of gravity not applied yet, so the net force on the plate is `f * m * g` at step i. Then it
// is held for ten seconds — the plan's two, read on the way, and on until the plate has stopped
// ringing: a 320 kg plate on this cage is a mass on a spring at a few hertz with nothing damping
// it but the bodies' own linear damping — and taken away in one step, which is the release.

u32 force_hold_steps() { return scaled(600); }  // 10 s at 60 Hz
u32 two_seconds() { return scaled(120); }

constexpr i64 e19_force_key(i64 load, i64 elements, i64 workers, i64 iterations, i64 sub_steps) {
  return load * 10000000000 + e19_key(elements, workers, iterations, sub_steps);
}

struct ForcePlate {
  BodyId body{};
  f32 mass = 0.0f;
  f32 y = 0.0f;        // the plate's centre after the last step
  f32 speed_y = 0.0f;  // from where it was a step ago, not from the body's velocity
};

// **Speed is read from where the plate is.** The backend hands the cage's push to the plate as an
// impulse at the end of a sub-step and takes gravity off at the start of the next, so a plate
// standing still reads `g * dt_sub` upwards at every step boundary (81.75 mm/s at two sub-steps)
// while its height does not change.
void step_guided(Scene& scene, ForcePlate& plate) {
  scene.step();
  BodyTransform at;
  Vec3 linear;
  ENGINE_VERIFY(scene.world.body_transform(plate.body, at), "e19: force plate gone");
  ENGINE_VERIFY(scene.world.body_linear_velocity(plate.body, linear), "e19: force plate gone");
  const f32 y = local_of(at.position).y;
  plate.speed_y = (y - plate.y) / scene.dt;
  plate.y = y;
  BodyTransform guided;
  guided.position = place(Vec3(0.0f, y, 0.0f));
  ENGINE_VERIFY(scene.world.set_body_transform(plate.body, guided), "e19: force plate gone");
  ENGINE_VERIFY(scene.world.set_body_velocities(plate.body, Vec3(0.0f, linear.y, 0.0f), Vec3()),
                "e19: force plate gone");
}

struct ForceResult {
  f32 plate_kg = 0.0f;
  f32 force_n = 0.0f;
  f32 pressure_kpa = 0.0f;
  f32 rest_height = 0.0f;
  f32 held_height_ratio = 0.0f;
  f32 rest_strain = 0.0f;  // the largest edge stretch in the settled pose, before the plate
  f32 peak_strain = 0.0f;
  f32 held_strain = 0.0f;
  f64 volume_min_load = 1.0;
  f64 volume_max_load = 1.0;
  f64 volume_at_2s = 0.0;
  f64 volume_held = 0.0;
  f64 volume_at_release = 0.0;
  f64 volume_plus_1s = 0.0;
  f32 plate_sink_mm = 0.0f;     // how far the plate's underside came down from first touch
  f32 plate_creep_mm = 0.0f;    // of that, between two seconds and the end of the hold
  f32 plate_speed_mm_s = 0.0f;  // its fastest in the hold's last second
  f32 reaction_n = 0.0f;        // the cage's mean push over that second
  f32 recovery_ms = -1.0f;
  f32 rms_mm = 0.0f;
  bool diverged = false;
  f32 diverged_ms = -1.0f;
};

ForceResult run_force_cycle(Scene& scene, f32 load_ratio, DepthTracker& depth) {
  ForceResult result;
  scene.settle();
  depth.begin(scene);
  result.rest_height = scene.rest_height;
  result.rest_strain = max_stretch(scene);
  const Extent extent = vertical_extent(std::span<const Vec3>(scene.points));
  const f32 gravity = -scene.world.options().gravity.y;

  ForcePlate plate;
  plate.mass = load_ratio * scene.total_mass;
  result.plate_kg = plate.mass;
  result.force_n = plate.mass * gravity;
  result.pressure_kpa = result.force_n / (k_cage_side * k_cage_side) / 1000.0f;
  // First touch: the plate's underside one particle radius above the top particles' centres. It
  // starts 5 mm clear of that.
  const f32 touch_y = extent.max + particle_radius(scene) + k_plate_half;
  {
    ShapeId shape;
    ENGINE_VERIFY(scene.world.create_box(Vec3(0.5f, k_plate_half, 0.5f), shape) == Status::Ok,
                  "e19: force plate shape");
    BodyDesc desc;
    desc.shape = shape;
    plate.y = touch_y + 0.005f;
    desc.transform.position = place(Vec3(0.0f, plate.y, 0.0f));
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Moving;
    desc.mass = plate.mass;
    desc.friction = k_contact_friction;
    desc.allow_sleeping = false;
    ENGINE_VERIFY(scene.world.create_body(desc, plate.body) == Status::Ok, "e19: force plate");
  }

  u32 sample_tick = 0;
  const auto sample = [&scene, &result, &depth, &sample_tick]() {
    ++sample_tick;
    if (result.diverged) return false;
    scene.read();
    if (!pose_is_sane(scene)) {
      result.diverged = true;
      result.diverged_ms = 1000.0f * static_cast<f32>(sample_tick) * scene.dt;
      return false;
    }
    const f32 strain = max_stretch(scene);
    if (strain > result.peak_strain) result.peak_strain = strain;
    depth.sample(scene);
    return true;
  };
  const auto sample_under_load = [&scene, &result, &sample]() {
    if (!sample()) return;
    const f64 ratio = volume_ratio(scene);
    if (ratio < result.volume_min_load) result.volume_min_load = ratio;
    if (ratio > result.volume_max_load) result.volume_max_load = ratio;
  };

  // The force comes on.
  for (u32 i = 0; i < press_steps(); ++i) {
    const f32 f = static_cast<f32>(i + 1) / static_cast<f32>(press_steps());
    ENGINE_VERIFY(scene.world.add_impulse(
                      plate.body, Vec3(0.0f, (1.0f - f) * plate.mass * gravity * scene.dt, 0.0f)),
                  "e19: force plate gone");
    step_guided(scene, plate);
    sample_under_load();
  }

  // Held under the whole force.
  f32 y_at_2s = plate.y;
  f32 speed_at_window = 0.0f;
  const u32 window = one_second() < force_hold_steps() ? one_second() : force_hold_steps() - 1;
  for (u32 i = 0; i < force_hold_steps(); ++i) {
    step_guided(scene, plate);
    sample_under_load();
    if (i + 1 == two_seconds()) {
      y_at_2s = plate.y;
      if (!result.diverged) result.volume_at_2s = volume_ratio(scene);
    }
    if (i + 1 + window == force_hold_steps()) speed_at_window = plate.speed_y;
    if (i + window >= force_hold_steps()) {
      const f32 speed = 1000.0f * std::fabs(plate.speed_y);
      if (speed > result.plate_speed_mm_s) result.plate_speed_mm_s = speed;
    }
  }
  // Newton's second law for the plate over the last second: its weight and the cage are the only
  // vertical forces on it, so the cage's mean push is m * (g + mean upward acceleration).
  result.reaction_n = plate.mass * (gravity + (plate.speed_y - speed_at_window) /
                                                  (static_cast<f32>(window) * scene.dt));
  result.plate_sink_mm = 1000.0f * (touch_y - plate.y);
  result.plate_creep_mm = 1000.0f * (y_at_2s - plate.y);
  if (!result.diverged) {
    result.volume_held = volume_ratio(scene);
    result.held_height_ratio =
        vertical_extent(std::span<const Vec3>(scene.points)).size() / scene.rest_height;
    result.held_strain = max_stretch(scene);
  }

  // Release: the plate is gone between two steps. The recovery clock starts here, as the press
  // row's starts when its plate begins to lift, and the same windows follow.
  ENGINE_VERIFY(scene.world.destroy_body(plate.body), "e19: force plate gone");
  u32 since_release = 0;
  const auto watch_recovery = [&scene, &result, &since_release]() {
    ++since_release;
    if (result.recovery_ms < 0.0f &&
        vertical_extent(std::span<const Vec3>(scene.points)).size() >= 0.95f * scene.rest_height) {
      result.recovery_ms = 1000.0f * static_cast<f32>(since_release) * scene.dt;
    }
  };
  for (u32 i = 0; i < lift_steps(); ++i) {
    scene.step();
    if (!sample()) continue;
    watch_recovery();
  }
  if (!result.diverged) result.volume_at_release = volume_ratio(scene);
  for (u32 i = 0; i < recover_steps(); ++i) {
    scene.step();
    if (!sample()) continue;
    watch_recovery();
    if (i + 1 == one_second()) {
      result.volume_plus_1s = volume_ratio(scene);
      result.rms_mm = rms_offset_mm(scene);
    }
  }
  return result;
}

void print_force(i64 key, const Config& config, const Scene& scene, f32 load_ratio,
                 const ForceResult& r, const DepthTracker& depth) {
  std::printf(
      "{\"experiment\":\"e19\",\"case\":\"force\",\"press\":\"force\",\"key\":%lld,"
      "\"build\":\"%s\",\"mode\":\"%s\",\"elements\":%u,\"workers\":%u,\"iterations\":%u,"
      "\"sub_steps\":%u,\"cell_m\":%.5f,\"volume_compliance\":%.4e,\"max_strain\":%.2f,"
      "\"load_ratio\":%.1f,\"plate_kg\":%.1f,\"force_n\":%.1f,\"pressure_kpa\":%.3f,"
      "\"hold_s\":%.2f,\"rest_height_m\":%.5f,\"held_height_ratio\":%.4f,"
      "\"rest_strain\":%.4f,\"peak_strain\":%.4f,\"held_strain\":%.4f,"
      "\"volume_min_under_load\":%.4f,\"volume_max_under_load\":%.4f,\"volume_at_2s\":%.4f,"
      "\"volume_held\":%.4f,\"volume_at_release\":%.4f,\"volume_plus_1s\":%.4f,"
      "\"plate_sink_mm\":%.3f,\"plate_creep_mm\":%.3f,\"plate_speed_mm_s\":%.4f,"
      "\"reaction_n\":%.2f,\"recovery_ms\":%.1f,\"rms_mm_plus_1s\":%.4f,",
      static_cast<long long>(key), ENGINE_DEBUG ? "debug" : "release", mode_name(config.mode),
      scene.vertex_count, config.workers, config.iterations, config.sub_steps,
      static_cast<f64>(scene.spacing), static_cast<f64>(scene.volume_compliance),
      static_cast<f64>(scene.max_strain), static_cast<f64>(load_ratio),
      static_cast<f64>(r.plate_kg), static_cast<f64>(r.force_n), static_cast<f64>(r.pressure_kpa),
      static_cast<f64>(force_hold_steps()) * static_cast<f64>(scene.dt),
      static_cast<f64>(r.rest_height), static_cast<f64>(r.held_height_ratio),
      static_cast<f64>(r.rest_strain), static_cast<f64>(r.peak_strain),
      static_cast<f64>(r.held_strain), r.volume_min_load, r.volume_max_load, r.volume_at_2s,
      r.volume_held, r.volume_at_release, r.volume_plus_1s, static_cast<f64>(r.plate_sink_mm),
      static_cast<f64>(r.plate_creep_mm), static_cast<f64>(r.plate_speed_mm_s),
      static_cast<f64>(r.reaction_n), static_cast<f64>(r.recovery_ms), static_cast<f64>(r.rms_mm));
  print_depth_fields(scene, depth);
  std::printf(",\"diverged\":%s,\"diverged_ms\":%.1f}\n", r.diverged ? "true" : "false",
              static_cast<f64>(r.diverged_ms));
}

#if ENGINE_DEBUG
#define ENGINE_E19_FORCE_ARGS e19_force_key(1, 343, 4, 8, 1)
#define ENGINE_E19_DEPTH_ARGS e19_key(343, 4, 8, 1)
#else
// Both loads on the four cage sizes at ADR-0029's eight iterations and two sub-steps, and on the
// default cage and the 512-particle one at one sub-step, which is the setting that latched. The
// last two are 25x, 1.6 t on a 64 kg block: not a load anything names, there so that the table
// says where along the force the volume leaves its 5% rather than only that it has not yet.
#define ENGINE_E19_FORCE_ARGS                                                                     \
  e19_force_key(1, 216, 8, 8, 2), e19_force_key(5, 216, 8, 8, 2), e19_force_key(1, 343, 8, 8, 2), \
      e19_force_key(5, 343, 8, 8, 2), e19_force_key(1, 512, 8, 8, 2),                             \
      e19_force_key(5, 512, 8, 8, 2), e19_force_key(1, 729, 8, 8, 2),                             \
      e19_force_key(5, 729, 8, 8, 2), e19_force_key(1, 216, 8, 8, 1),                             \
      e19_force_key(5, 216, 8, 8, 1), e19_force_key(1, 512, 8, 8, 1),                             \
      e19_force_key(5, 512, 8, 8, 1), e19_force_key(25, 216, 8, 8, 2),                            \
      e19_force_key(25, 512, 8, 8, 2)
// The press row's twenty fixed configurations, in its order.
#define ENGINE_E19_DEPTH_ARGS                                                                      \
  e19_key(216, 8, 8, 1), e19_key(216, 8, 8, 2), e19_key(343, 8, 4, 1), e19_key(343, 8, 4, 2),      \
      e19_key(343, 8, 8, 1), e19_key(343, 8, 8, 2), e19_key(343, 8, 16, 1),                        \
      e19_key(343, 8, 16, 2), e19_key(512, 8, 4, 1), e19_key(512, 8, 4, 2), e19_key(512, 8, 8, 1), \
      e19_key(512, 8, 8, 2), e19_key(512, 8, 16, 1), e19_key(512, 8, 16, 2),                       \
      e19_key(729, 8, 4, 1), e19_key(729, 8, 4, 2), e19_key(729, 8, 8, 1), e19_key(729, 8, 8, 2),  \
      e19_key(729, 8, 16, 1), e19_key(729, 8, 16, 2)
#endif

}  // namespace

ENGINE_BENCH_ARGS(physics_e19_force, "physics.e19.force", ENGINE_E19_FORCE_ARGS) {
  const f32 load_ratio = static_cast<f32>(state.arg() / 10000000000);
  const Config config = decode(state.arg() % 10000000000);
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = config.workers;
  jobs::JobSystem job_system(job_config);

  while (state.keep_running()) {
    Scene scene;
    scene.build(config, &job_system);
    DepthTracker depth;
    const ForceResult result = run_force_cycle(scene, load_ratio, depth);
    bench::keep(result.volume_held);
    if (report_once_s77(state.arg(), 1)) {
      print_fixture("force", scene, config);
      print_force(state.arg(), config, scene, load_ratio, result, depth);
    }
  }
  state.set_items(press_steps() + force_hold_steps() + lift_steps() + recover_steps());
}

ENGINE_BENCH_ARGS(physics_e19_depth, "physics.e19.depth", ENGINE_E19_DEPTH_ARGS) {
  const Config config = decode(state.arg());
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = config.workers;
  jobs::JobSystem job_system(job_config);

  while (state.keep_running()) {
    Scene scene;
    scene.build(config, &job_system);
    bool diverged = false;
    f32 held_gap_m = 0.0f;
    const DepthTracker depth = run_kinematic_depth(scene, diverged, held_gap_m);
    bench::keep(depth.deepest_m);
    if (report_once_s77(state.arg(), 2)) {
      print_fixture("depth", scene, config);
      print_depth(state.arg(), config, scene, depth, diverged, held_gap_m);
    }
  }
  state.set_items(press_steps() + hold_steps() + lift_steps() + recover_steps());
}

// --- the budget, in ADR-0029's terms -----------------------------------------------------------
//
// The criterion E19 was written with is a figure for one cage on one core. ADR-0029 decision 1
// replaced what it measures: the budget is the wall clock the performance pool spends on every
// ambient volume in a tick, 1.5 ms, as the world itself reports it, and decision 2 says what the
// default cage is. Plan 05 §5.14 says how many share it ("8-16 volumes at T0", reachable only when
// they are stepped together in one world). So the criterion restated is: **that many default
// cages, in one world, held under the press with their full contact sets, inside the ambient
// budget** — `SoftBodyBudget::ambient_ms` over `k_deformable_ambient_budget_ms`, at most 1.
//
// One world, `cages` copies of the E19 fixture on a grid: each its own two-bone core, its own
// cage and its own kinematic plate holding it at 70% of its rest height, exactly as
// `press_and_hold` leaves the single one. The cage is ADR-0029's default — the largest regular
// lattice inside 256 particles, at `k_cage_iterations_default` and `k_cage_sub_steps_default`,
// with the conversion and the clamp in.

namespace {

constexpr f32 k_fleet_pitch = 1.25f;  // the plates are a metre square

struct FleetCage {
  SoftBodyId cage{};
  BodyId plate{};
  Bone bones[2];
  Vec3 offset{};
};

struct Fleet {
  World world;
  LatticeVolume lattice;
  Vector<FleetCage> cages;
  Vector<Vec3> points;
  u32 vertex_count = 0;
  f32 spacing = 0.0f;
  f32 dt = 1.0f / 60.0f;
  f32 plate_y = 0.0f;

  void build(u32 cage_count, u32 workers, jobs::JobSystem* job_system);
  void step() {
    for (const FleetCage& c : cages)
      for (const Bone& bone : c.bones)
        ENGINE_VERIFY(world.move_kinematic(bone.body, bone.transform, dt), "e19: bone gone");
    ENGINE_VERIFY(world.step(dt, k_cage_sub_steps_default) == Status::Ok, "e19: step failed");
  }
  void move_plates(f32 y) {
    plate_y = y;
    for (const FleetCage& c : cages) {
      BodyTransform target;
      target.position = place(c.offset + Vec3(0.0f, y, 0.0f));
      ENGINE_VERIFY(world.move_kinematic(c.plate, target, dt), "e19: plate gone");
    }
  }
  void place_plates(f32 y) {
    plate_y = y;
    for (const FleetCage& c : cages) {
      BodyTransform target;
      target.position = place(c.offset + Vec3(0.0f, y, 0.0f));
      ENGINE_VERIFY(world.set_body_transform(c.plate, target), "e19: plate gone");
    }
  }
  // The first cage's particles, relative to its own place: every cage is the same cage.
  Extent first_extent() {
    ENGINE_VERIFY(world.read_soft_body_vertices(cages[0].cage, WorldPos::origin(),
                                                std::span<Vec3>(points)) == vertex_count,
                  "e19: short vertex read");
    return vertical_extent(std::span<const Vec3>(points));
  }
  f32 press_and_hold();
};

void Fleet::build(u32 cage_count, u32 workers, jobs::JobSystem* job_system) {
  const u32 n = bench::smoke_mode() ? k_smoke_side : lattice_side(k_cage_elements_default);
  spacing = k_cage_side / static_cast<f32>(n - 1);

  WorldOptions options;
  options.max_bodies = 256;
  options.max_body_pairs = 32768;
  options.max_contact_constraints = 32768;
  options.job_system = job_system;
  options.worker_count = workers;
  ENGINE_VERIFY(world.init(options) == Status::Ok, "e19: world init failed");
  dt = world.step_seconds();

  {
    ShapeId shape;
    ENGINE_VERIFY(world.create_box(Vec3(8.0f, 0.5f, 8.0f), shape) == Status::Ok, "e19: ground");
    BodyDesc desc;
    desc.shape = shape;
    desc.transform.position = place(Vec3(0.0f, -0.5f, 0.0f));
    desc.motion = MotionType::Static;
    desc.layer = Layer::Static;
    desc.friction = k_contact_friction;
    BodyId body;
    ENGINE_VERIFY(world.create_body(desc, body) == Status::Ok, "e19: ground body");
  }

  lattice = build_lattice_volume(n, spacing, k_edge_compliance,
                                 volume_compliance_for(k_volume_preservation, spacing));
  vertex_count = static_cast<u32>(lattice.vertices.size());
  const f32 total_mass = k_density * k_cage_side * k_cage_side * k_cage_side;
  for (f32& m : lattice.inverse_masses)
    m = static_cast<f32>(vertex_count) / total_mass;
  points.resize(vertex_count);

  const f32 cage_origin_y = 0.5f * k_cage_side + k_ground_gap;
  u32 columns = 1;
  while (columns * columns < cage_count)
    ++columns;
  cages.resize(cage_count);
  for (u32 c = 0; c < cage_count; ++c) {
    FleetCage& fc = cages[c];
    fc.offset = Vec3(
        k_fleet_pitch * (static_cast<f32>(c % columns) - 0.5f * static_cast<f32>(columns - 1)),
        0.0f,
        k_fleet_pitch * (static_cast<f32>(c / columns) - 0.5f * static_cast<f32>(columns - 1)));

    // The core, as `Scene::build` makes it, at this cage's place.
    const Vec3 joint = fc.offset + Vec3(0.0f, cage_origin_y + 0.02f, 0.0f);
    fc.bones[0].a = fc.offset + Vec3(-0.15f, cage_origin_y - 0.02f, 0.0f);
    fc.bones[0].b = joint;
    fc.bones[1].a = joint;
    fc.bones[1].b = fc.offset + Vec3(0.15f, cage_origin_y - 0.02f, 0.0f);
    for (Bone& bone : fc.bones) {
      const Vec3 axis = bone.b - bone.a;
      ShapeId shape;
      ENGINE_VERIFY(world.create_capsule(0.5f * length(axis), k_bone_radius, shape) == Status::Ok,
                    "e19: bone shape");
      BodyDesc desc;
      desc.shape = shape;
      desc.transform.position = place((bone.a + bone.b) * 0.5f);
      desc.transform.rotation = rotation_from_y(normalize(axis));
      desc.motion = MotionType::Kinematic;
      desc.layer = Layer::Kinematic;
      desc.friction = 0.6f;
      bone.transform = desc.transform;
      ENGINE_VERIFY(world.create_body(desc, bone.body) == Status::Ok, "e19: bone body");
    }

    // The attachments: Rigid inside a bone, Spring in the shell round it.
    Vector<SoftAttachment> attachments;
    for (u32 i = 0; i < vertex_count; ++i) {
      const Vec3 world_point = lattice.vertices[i] + fc.offset + Vec3(0.0f, cage_origin_y, 0.0f);
      f32 best = 1.0e30f;
      u32 best_bone = 0;
      for (u32 b = 0; b < 2; ++b) {
        const f32 d = distance_to_segment(world_point, fc.bones[b].a, fc.bones[b].b);
        if (d < best) {
          best = d;
          best_bone = b;
        }
      }
      if (best > k_bone_radius + k_attach_band) continue;
      SoftAttachment attachment;
      attachment.vertex = i;
      attachment.body = fc.bones[best_bone].body;
      const BodyTransform& bone_transform = fc.bones[best_bone].transform;
      const Vec3 offset = world_point - local_of(bone_transform.position);
      attachment.local_point = rotate(conjugate(bone_transform.rotation), offset);
      if (best < k_bone_radius) {
        attachment.kind = AttachmentKind::Rigid;
      } else {
        attachment.kind = AttachmentKind::Spring;
        attachment.follow_rate = k_attach_follow_rate;
      }
      attachments.push_back(attachment);
    }

    SoftBodyDesc desc;
    desc.vertices = std::span<const Vec3>(lattice.vertices);
    desc.inverse_masses = std::span<const f32>(lattice.inverse_masses);
    desc.edges = std::span<const SoftEdge>(lattice.edges);
    desc.volumes = std::span<const SoftVolumeConstraint>(lattice.volumes);
    desc.faces = std::span<const u32>(lattice.faces);
    desc.attachments = std::span<const SoftAttachment>(attachments);
    desc.transform.position = place(fc.offset + Vec3(0.0f, cage_origin_y, 0.0f));
    desc.iterations = k_cage_iterations_default;
    desc.max_strain = k_max_strain;
    desc.friction = k_contact_friction;
    desc.vertex_radius = 0.33f * spacing;
    desc.allow_sleeping = false;
    ENGINE_VERIFY(world.create_soft_body(desc, fc.cage) == Status::Ok, "e19: cage");

    ShapeId shape;
    ENGINE_VERIFY(world.create_box(Vec3(0.5f, k_plate_half, 0.5f), shape) == Status::Ok,
                  "e19: plate shape");
    BodyDesc plate_desc;
    plate_desc.shape = shape;
    plate_desc.transform.position = place(fc.offset + Vec3(0.0f, 1.5f, 0.0f));
    plate_desc.motion = MotionType::Kinematic;
    plate_desc.layer = Layer::Kinematic;
    plate_desc.friction = k_contact_friction;
    ENGINE_VERIFY(world.create_body(plate_desc, fc.plate) == Status::Ok, "e19: plate");
  }
  world.optimize_broad_phase();
}

// `press_and_hold` for every cage at once; returns the height the plates hold at.
f32 Fleet::press_and_hold() {
  for (u32 i = 0; i < settle_steps(); ++i)
    step();
  const Extent extent = first_extent();
  const f32 target = extent.min + 0.70f * extent.size() + k_plate_half;
  place_plates(extent.max + k_plate_half + 0.005f);
  const f32 travel = (plate_y - target) / static_cast<f32>(press_steps());
  for (u32 i = 0; i < press_steps(); ++i) {
    move_plates(plate_y - travel);
    step();
  }
  for (u32 i = 0; i < hold_steps(); ++i) {
    move_plates(target);
    step();
  }
  return target;
}

constexpr i64 e19_budget_key(i64 cages, i64 workers) { return cages * 100 + workers; }

#if ENGINE_DEBUG
#define ENGINE_E19_BUDGET_ARGS e19_budget_key(2, 2)
#else
// One cage alone on one worker and on eight (the cost of being the only deformable in the world),
// then plan 05 §5.14's eight and sixteen together, on one worker, on four and on eight.
#define ENGINE_E19_BUDGET_ARGS                                                            \
  e19_budget_key(1, 1), e19_budget_key(1, 8), e19_budget_key(8, 1), e19_budget_key(8, 4), \
      e19_budget_key(8, 8), e19_budget_key(16, 1), e19_budget_key(16, 4), e19_budget_key(16, 8)
#endif

}  // namespace

ENGINE_BENCH_ARGS(physics_e19_budget, "physics.e19.budget", ENGINE_E19_BUDGET_ARGS) {
  const u32 cage_count = static_cast<u32>(state.arg() / 100);
  const u32 workers = static_cast<u32>(state.arg() % 100);
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = workers;
  jobs::JobSystem job_system(job_config);

  Fleet fleet;
  fleet.build(cage_count, workers, &job_system);
  const f32 target = fleet.press_and_hold();

  if (report_once_s77(state.arg(), 3)) {
    // The world's own number over one more hold: every tick's `soft_body_budget`, unsmoothed, as
    // ADR-0029 decision 1 defines it, beside the whole step on this thread's clock. The machine's
    // state is sampled either side, because a ratio taken beside somebody else's build is an upper
    // bound and the line has to say which it is.
    // A smoke run proves the row runs and reports no figure, so it does not wait out the window.
    const i64 window_ms = bench::smoke_mode() ? 0 : bench::k_sample_window_ms;
    const bench::MachineState before = bench::sample_machine_state(window_ms);
    f64 ambient_sum = 0.0;
    f64 ambient_peak = 0.0;
    u32 over_ticks = 0;
    i64 step_ns = 0;
    const u32 ticks = hold_steps();
    for (u32 i = 0; i < ticks; ++i) {
      fleet.move_plates(target);
      const i64 start = time::monotonic_ns();
      fleet.step();
      step_ns += time::monotonic_ns() - start;
      const SoftBodyBudget budget = fleet.world.stats().soft_body_budget;
      const f64 ms = static_cast<f64>(budget.ambient_ms);
      ambient_sum += ms;
      if (ms > ambient_peak) ambient_peak = ms;
      if (budget.ambient_over_ms > 0.0f) ++over_ticks;
    }
    const bench::MachineState after = bench::sample_machine_state(window_ms);
    const f64 ambient_mean = ambient_sum / static_cast<f64>(ticks);
    const f64 budget_ms = static_cast<f64>(k_deformable_ambient_budget_ms);
    std::printf(
        "{\"experiment\":\"e19\",\"case\":\"budget\",\"key\":%lld,\"build\":\"%s\",\"cages\":%u,"
        "\"workers\":%u,\"hardware_threads\":%u,\"elements\":%u,\"iterations\":%u,"
        "\"sub_steps\":%u,\"ticks\":%u,\"ambient_budget_ms\":%.2f,\"ambient_ms_mean\":%.4f,"
        "\"ambient_ms_peak\":%.4f,\"ratio_mean\":%.3f,\"ratio_peak\":%.3f,\"over_budget_ticks\":%u,"
        "\"ambient_ms_per_cage\":%.4f,\"step_us_mean\":%.1f,"
        "\"cpu_others_pct_before\":%.1f,\"cpu_others_pct_after\":%.1f,\"cpu_state_known\":%s}\n",
        static_cast<long long>(state.arg()), ENGINE_DEBUG ? "debug" : "release", cage_count,
        workers, static_cast<u32>(std::thread::hardware_concurrency()), fleet.vertex_count,
        k_cage_iterations_default, k_cage_sub_steps_default, ticks, budget_ms, ambient_mean,
        ambient_peak, ambient_mean / budget_ms, ambient_peak / budget_ms, over_ticks,
        ambient_mean / static_cast<f64>(cage_count),
        static_cast<f64>(step_ns) / 1000.0 / static_cast<f64>(ticks), before.cpu_others_pct,
        after.cpu_others_pct, before.cpu_valid && after.cpu_valid ? "true" : "false");
  }

  while (state.keep_running()) {
    fleet.move_plates(target);
    fleet.step();
  }
  state.set_items(static_cast<u64>(cage_count) * fleet.vertex_count);
}
