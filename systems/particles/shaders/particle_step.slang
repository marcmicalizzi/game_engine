// The particles on the card (roadmap R474; docs/subsystems/particles.md, "On the card").
//
// src/kernel.cpp's step, line for line, over the slots a ledger (ledger.h) fills. The host says who
// is born and where, and is told nothing back: a slot frees when its life's ticks are up, which the
// host counts too.
//
//   particle_step   every slot that flies, one tick; a thread a slot, and a slot is its thread's
//                   alone, so no order between them shows
//   particle_place  the tick's births into their slots, a thread a birth; no two share a slot
//
// Compiled with `-fp-mode precise`, as water_step.slang is and for its reason: it forbids a driver
// to fuse or reorder the operations below, each of which a device must round correctly. Which way
// it rounds is still the device's, so that the result is the CPU's to the bit is what
// tests/device_particles_tests.cpp asks of a card, and not something this file can promise.

// Mirrored by particles::ParticleState.
struct ParticleState {
  float px;  // metres from the corner of the birth's cell
  float py;
  float pz;
  float temperature_k;
  float vx;
  float vy;
  float vz;
  uint age_ticks;
};

// Mirrored by particles::ParticleBirth.
struct ParticleBirth {
  int cell_x;
  int cell_y;
  int cell_z;
  uint seed;
  float diameter_m;
  float follow_per_s;
  float drag_root;
  float fall_m_s2;
  float updraft_m_s;
  float cooling_per_s;
  float wander_m;
  uint life_ticks;
};

// Mirrored by particles::Spawn.
struct Spawn {
  ParticleState state;
  ParticleBirth birth;
  uint slot;
  uint pad0;
  uint pad1;
  uint pad2;
};

// Mirrored by particles::DeviceParams, whose tail is particles::StepConstants.
struct ParticleParams {
  uint64_t states;
  uint64_t births;
  uint64_t spawns;
  uint spawn_count;
  uint pad0;
  float wind_x;
  float wind_y;
  float wind_z;
  float air_k;
  float seconds;
  uint count;
  uint substeps;
  uint pad1;
};
[[vk::push_constant]] ConstantBuffer<ParticleParams> g_particles;

// ---- the arithmetic: kernel.h's ----------------------------------------------------------------

float still(float x) { return (asuint(x) & 0x7fffffffu) < 0x2b800000u ? 0.0 : x; }

float rcp_fixed(float x) {
  const uint bits = asuint(x);
  if (bits >= 0x7e800000u) return 0.0;
  if (bits < 0x00800000u) return asfloat(0x7f7fffffu);
  precise float r = asfloat(0x7ef311c3u - bits);
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    precise float t = x * r;
    precise float e = 2.0 - t;
    r = r * e;
  }
  return r;
}

float sqrt_fixed(float x) {
  if (asuint(x) < 0x00800000u) return 0.0;
  precise float y = asfloat(0x5f375a86u - (asuint(x) >> 1));
  precise float half_x = 0.5 * x;
  [ForceUnroll]
  for (int i = 0; i < 3; ++i) {
    precise float yy = y * y;
    precise float t = half_x * yy;
    precise float e = 1.5 - t;
    y = y * e;
  }
  precise float s = x * y;
  return s;
}

// MurmurHash3's 32-bit finalizer (Austin Appleby, smhasher, public domain), as `finish32` in
// domain/gfx/shaders/opacity_micromap_bake.slang has it.
// engine-credit: smhasher
uint hash32(uint h) {
  h ^= h >> 16;
  h *= 0x85ebca6bu;
  h ^= h >> 13;
  h *= 0xc2b2ae35u;
  h ^= h >> 16;
  return h;
}

float signed_unit(uint h) {
  precise float scaled = float(h >> 8) * asfloat(0x34000000u);  // 2^-23
  precise float s = scaled - 1.0;
  return s;
}

// ---- the step: kernel.cpp's step_particle ------------------------------------------------------

void step_particle(inout ParticleState state, ParticleBirth birth) {
  if (state.age_ticks >= birth.life_ticks) return;
  const float dt = g_particles.seconds;
  precise float risen = g_particles.wind_y + birth.updraft_m_s;
  const float air_y = still(risen);
  precise float fall = dt * birth.fall_m_s2;
  float cooled = 1.0;
  if (birth.cooling_per_s > 0.0) {
    precise float lost = dt * birth.cooling_per_s;
    precise float whole = 1.0 + lost;
    cooled = rcp_fixed(whole);
  }
  for (uint n = 0; n < g_particles.substeps; ++n) {
    precise float dx = state.vx - g_particles.wind_x;
    precise float dy = state.vy - air_y;
    precise float dz = state.vz - g_particles.wind_z;
    const float wx = still(dx);
    const float wy = still(dy);
    const float wz = still(dz);
    precise float xx = wx * wx;
    precise float yy = wy * wy;
    precise float zz = wz * wz;
    precise float xy = xx + yy;
    precise float squared = xy + zz;
    const float speed = sqrt_fixed(squared);
    const float root = sqrt_fixed(speed);
    precise float scaled = birth.drag_root * root;
    precise float drag = 1.0 + scaled;
    precise float drag2 = drag * drag;
    precise float rate = birth.follow_per_s * drag2;
    precise float taken = dt * rate;
    precise float whole = 1.0 + taken;
    const float inverse = rcp_fixed(whole);
    const float kept = inverse > 1.0 ? 1.0 : inverse;
    precise float pulled = wy - fall;
    precise float kx = wx * kept;
    precise float ky = pulled * kept;
    precise float kz = wz * kept;
    precise float vx = g_particles.wind_x + still(kx);
    precise float vy = air_y + still(ky);
    precise float vz = g_particles.wind_z + still(kz);
    state.vx = vx;
    state.vy = vy;
    state.vz = vz;
    precise float mx = dt * vx;
    precise float my = dt * vy;
    precise float mz = dt * vz;
    precise float px = state.px + mx;
    precise float py = state.py + my;
    precise float pz = state.pz + mz;
    if (birth.wander_m > 0.0) {
      const uint step = state.age_ticks * g_particles.substeps + n;
      const uint h = hash32(birth.seed + step * 0x9e3779b9u);
      precise float rx = birth.wander_m * signed_unit(hash32(h ^ 1u));
      precise float ry = birth.wander_m * signed_unit(hash32(h ^ 2u));
      precise float rz = birth.wander_m * signed_unit(hash32(h ^ 3u));
      px = px + rx;
      py = py + ry;
      pz = pz + rz;
    }
    state.px = px;
    state.py = py;
    state.pz = pz;
    if (birth.cooling_per_s > 0.0) {
      precise float over = state.temperature_k - g_particles.air_k;
      precise float left = over * cooled;
      precise float t = g_particles.air_k + left;
      state.temperature_k = t;
    }
  }
  state.age_ticks = state.age_ticks + 1u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particle_step(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_particles.count) return;
  ParticleState* states = (ParticleState*)g_particles.states;
  ParticleBirth* births = (ParticleBirth*)g_particles.births;
  const ParticleBirth birth = births[id.x];
  ParticleState state = states[id.x];
  if (state.age_ticks >= birth.life_ticks) return;
  step_particle(state, birth);
  states[id.x] = state;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void particle_place(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_particles.spawn_count) return;
  ParticleState* states = (ParticleState*)g_particles.states;
  ParticleBirth* births = (ParticleBirth*)g_particles.births;
  const Spawn spawn = ((Spawn*)g_particles.spawns)[id.x];
  states[spawn.slot] = spawn.state;
  births[spawn.slot] = spawn.birth;
}
