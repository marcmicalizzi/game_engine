// The shallow-water step on the card (roadmap W175; docs/subsystems/water_live.md, "The step").
//
// The same scheme as domain/water_state's reference, in single precision: the hydrostatic
// reconstruction of Audusse, Bouchut, Bristeau and Sainte-Marie (2016), (3.1)-(3.5), over the
// central-upwind flux of Bollermann, Chen, Kurganov and Noelle (2014), (2.8) with (2.13)-(2.14);
// the bed at cell centres and a face's bed the larger of its two; a velocity of zero below the dry
// depth; Manning's friction taken implicitly; sources and sinks; the reference's six kinds of edge
// (a wall, open, outflow-only, flux, stage, critical; W229, W251); and the water's ledger. Every expression is written in the reference's own order, operand for operand.
//
// **Each cell gathers.** `update_main` computes the fluxes through a cell's four faces from its
// neighbours and writes its new state into the other copy: no scatter, no atomic, a fixed order. A
// face is computed twice, once by each of its cells, from the same arguments in the same order.
//
// Three entries, run as passes of a render graph the host builds (src/water_live.cpp):
//   prime_main   the speeds of a state just written from the host, one record per workgroup;
//   dt_main      one workgroup: the step's length from the records, and the ledger's sums;
//   update_main  one cell a thread: the step, and its workgroup's record for the next dt_main.
//
// **The arithmetic.** No multiply and add may be fused: the module is compiled with
// `-fp-mode precise` (CMakeLists.txt), which decorates every float operation NoContraction, and
// every line is also `precise` for a reader (Slang 2026.17's `precise` alone emits no decoration
// when it writes SPIR-V directly; tests/water_live_tests.cpp counts them). Addition, subtraction
// and multiplication are then correctly rounded on every conformant device. Division and the square root are not (Vulkan allows 2.5 ulp and more), so
// with `k_fixed_ops` (specialization constant 0) they, and the cube root the friction needs, are
// built from those three alone: an estimate from the operand's bits, which integer arithmetic makes
// exactly, and a fixed number of Newton iterations. docs/experiments/water-step-on-the-card.md has
// what each form costs and what it gives.

[vk::constant_id(0)] const bool k_fixed_ops = false;
// How many quantities ride the water (W193; docs/subsystems/water_live.md, "Carried quantities"):
// the planes behind the state's four, one a quantity, then the last step's dissipation. Zero by
// default, and then every line under `k_carried != 0u` is dead code: a grid that carries nothing
// has no plane and no block and does no load for one. That a driver drops the dead code when it
// makes the pipeline is expected and is measured, not promised (water_live.md).
[vk::constant_id(1)] const uint k_carried = 0u;

struct WaterStepParams {
  uint64_t state_in;   // planes of nx * ny floats: h, hu, hv, the source's remainder, then k_carried's
  uint64_t state_out;  // the same, written by update_main
  uint64_t bed;        // nx * ny floats, metres from the grid's own datum
  uint64_t manning;    // nx * ny floats, or unused (flags)
  uint64_t source;     // nx * ny floats, m/s, or unused (flags); k_flag_feet: three planes behind it
  uint64_t partials;   // one WaterPartial per workgroup of update_main / prime_main
  uint64_t ledger;     // one WaterLedger
  uint nx;
  uint ny;
  uint groups_x;
  uint group_count;
  uint flags;  // k_flag_* below
  float cell_m;
  float gravity;
  float cfl;
  float dry_depth_m;
  float max_dt;
  float source_scale;  // this step applies source * dt * source_scale (a coarser clock: N, or 0)
  uint edges;          // each edge's kind (k_edge_* below), four bits an edge, west in the lowest
  uint64_t faces_x;  // with k_flag_stored_faces: (nx + 1) * ny faces of four floats, face f west of cell f
  uint64_t faces_y;  // nx * (ny + 1) faces, row r south of cell row r
  uint64_t ghosts;   // the baked edges' ghosts (edges_main, below), or unused
};
[[vk::push_constant]] ConstantBuffer<WaterStepParams> g_step;

static const uint k_flag_manning = 16u;
static const uint k_flag_source = 32u;
// The source's remainder kept per cell (state plane 3): what rounding did not add to the depth is
// carried to the next step, so an exchange under the depth's last bit is not lost
// (docs/subsystems/water_live.md, "An exchange under the last bit").
static const uint k_flag_compensate = 64u;
// The faces' fluxes computed once each by faces_x_main and faces_y_main and read by update_main,
// in place of each cell computing its own four (the two forms must give the same bytes).
static const uint k_flag_stored_faces = 128u;
// Falls land in this grid (W255; shaders/water_fall.slang): the source's buffer has three planes
// more, the water landing on each cell, m/s, and its momentum over the density, m^2/s^2 along x and
// y. A grid no fall lands in has neither the bit nor the planes and steps what it stepped.
static const uint k_flag_feet = 256u;

// What crosses the edges is kept one sum an edge (W228), in this order: west, east, south, north
// (the order of the kinds' nibbles in `edges`), so no edge's share is lost in another's.
static const uint k_edge_count = 4u;

// An edge's kind, water_state::Edge's numbers (water_state.md, "Edges"; W229, W251).
static const uint k_edge_closed = 0u;
static const uint k_edge_open = 1u;
static const uint k_edge_outflow = 2u;
static const uint k_edge_flux = 3u;
static const uint k_edge_stage = 4u;
static const uint k_edge_critical = 5u;
// A side whose kinds differ along it (W305): its cells' kinds are read cell by cell (cell_kind).
static const uint k_edge_by_cell = 15u;

uint edge_kind(uint e) { return (g_step.edges >> (4u * e)) & 15u; }

// Whether any edge has a ghost of its own (flux, stage, critical) or is split by cells: then
// edges_main runs before each step's length and the ghosts' speeds join it.
bool any_ghost_edge() {
  [ForceUnroll]
  for (uint e = 0u; e < k_edge_count; ++e)
    if (edge_kind(e) >= k_edge_flux) return true;
  return false;
}

// A workgroup's record: the largest |u| + c and |v| + c of the state it wrote, and the volumes its
// cells added to the ledger in that step (m^3). Mirrored by water_live::WaterPartial.
struct WaterPartial {
  float speed_x;
  float speed_y;
  float source_m3;
  float roundoff_m3;
  float open_m3[k_edge_count];  // net out through each edge
};

// The ledger, each sum a pair (hi + lo) kept by Knuth's TwoSum, so a run of 10^5 steps adds in
// about twice single precision. Mirrored by water_live::WaterLedger.
struct WaterLedger {
  float time_hi;
  float time_lo;
  float source_hi;
  float source_lo;
  float roundoff_hi;
  float roundoff_lo;
  float open_hi[k_edge_count];
  float open_lo[k_edge_count];
  float remaining_s;  // an advance's time left; +inf for plain steps
  float dt;           // the length dt_main chose, which update_main reads
  uint steps;         // steps of non-zero length
  uint pad;
};

// What the carried quantities do, behind the ledger in its buffer (k_carried_at), there only when a
// grid carries any. Mirrored by water_live::CarriedParams and CarriedQuantity, the reference's
// Config and CarriedConfig in single precision.
struct CarriedQuantity {
  float per_joule;
  float min_speed_m_per_s;
  float decay_s;  // 0: none
  uint fronts;    // k_carried_fronts bits; 0: the whole dissipation feeds it
};
struct CarriedParams {
  float water_density;
  float front_rise;
  uint pad0;
  uint pad1;
  CarriedQuantity quantity[4];
};
static const uint k_carried_at = 80u;     // bytes past the ledger's start
static const uint k_first_carried = 4u;   // the state plane of quantity 0
// CarriedQuantity::fronts: fed at fronts alone, and by a front that stands as well (ADR-0091,
// proposed; off unless a host asks).
static const uint k_carried_fronts = 1u;
static const uint k_carried_standing = 2u;
// ADR-0080's gate, water_state::k_breaking_rise: the two change together.
static const float k_breaking_rise = 0.65;

CarriedParams* carried_params() { return (CarriedParams*)(g_step.ledger + k_carried_at); }

static const uint k_group_side = 16u;
static const uint k_group_cells = 256u;

// ---- the arithmetic ---------------------------------------------------------------------------

float positive_infinity() { return asfloat(0x7f800000u); }

// 1 / x for x > 0: the bits' estimate (relative error under 1/8), then four Newton steps
// r <- r (2 - x r), each squaring the error: 1/8, 1/64, 2.4e-4, 6e-8, then rounding's.
// Outside the normal range the estimate is not one: an x of 2^126 or more has a reciprocal below
// the smallest normal, taken as zero (what a device that flushes denormals gives), and a zero or a
// denormal x the largest finite float, so a zero numerator gives zero and never 0 x inf.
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

// 1 / sqrt(x) for a normal x > 0 (sqrt_op answers zero and the denormals itself): the bits'
// estimate (relative error under 3.5e-3), then three Newton steps y <- y (1.5 - 0.5 x y y).
float rsqrt_fixed(float x) {
  precise float y = asfloat(0x5f375a86u - (asuint(x) >> 1));
  precise float half_x = 0.5 * x;
  [ForceUnroll]
  for (int i = 0; i < 3; ++i) {
    precise float yy = y * y;
    precise float t = half_x * yy;
    precise float e = 1.5 - t;
    y = y * e;
  }
  return y;
}

// x^(1/3) for x > 0: the bits divided by three (exact in integers) plus a bias, then four Newton
// steps x <- (2 x + h / x^2) / 3.
float cbrt_fixed(float h) {
  precise float x = asfloat(asuint(h) / 3u + 709921077u);
  [ForceUnroll]
  for (int i = 0; i < 4; ++i) {
    precise float xx = x * x;
    precise float q = h * rcp_fixed(xx);
    precise float twice = x + x;
    precise float s = twice + q;
    x = s * (1.0 / 3.0);
  }
  return x;
}

float div_op(float a, float b) {
  if (k_fixed_ops) {
    if (a == 0.0) return a;  // 0 / b, its sign kept, whatever b's reciprocal came to
    precise float q = a * rcp_fixed(b);
    return q;
  }
  precise float q = a / b;
  return q;
}

float sqrt_op(float x) {
  if (k_fixed_ops) {
    // A zero or a denormal: zero (what a device that flushes denormals gives). The estimate's
    // iterations would square a number near 2^63 and overflow to infinity, and 0 x inf is NaN.
    if (asuint(x) < 0x00800000u) return 0.0;
    precise float s = x * rsqrt_fixed(x);
    return s;
  }
  precise float s = sqrt(x);
  return s;
}

float cbrt_op(float h) {
  if (k_fixed_ops) return cbrt_fixed(h);
  precise float l = log2(h);
  precise float t = l * (1.0 / 3.0);
  precise float c = exp2(t);
  return c;
}

// e^x for x <= 0, the decay's factor. With k_fixed_ops: x = n ln 2 + r with |r| under 0.35 (ln 2 in
// two parts, so n times the first is exact), e^r by its series to r^7 (the next term is 6e-9, under
// half the last bit), and 2^n by its bits. Under e^-87 the answer would be denormal: zero.
float exp_op(float x) {
  if (k_fixed_ops) {
    if (!(x > -87.0)) return 0.0;
    precise float scaled = x * 1.44269504;
    precise float shifted = scaled + 0.5;
    const float n = floor(shifted);
    precise float n1 = n * 0.693359375;
    precise float n2 = n * -2.12194440e-4;
    precise float r1 = x - n1;
    precise float r = r1 - n2;
    precise float p = 1.98412701e-4;
    p = 1.38888892e-3 + r * p;
    p = 8.33333377e-3 + r * p;
    p = 4.16666679e-2 + r * p;
    p = 0.166666672 + r * p;
    p = 0.5 + r * p;
    p = 1.0 + r * p;
    p = 1.0 + r * p;
    precise float e = p * asfloat(uint(int(n) + 127) << 23u);
    return e;
  }
  precise float e = exp(x);
  return e;
}

float pressure(float g, float h) {
  precise float a = 0.5 * g;
  precise float b = a * h;
  precise float p = b * h;
  return p;
}

// ---- the faces --------------------------------------------------------------------------------

struct Flux {
  float h;
  float n;
  float t;
  float g;  // energy over the density, a metre of face, the bed at zero; k_carried only, else 0
};

// Energy over the density, an area, of a state on a bed at zero, and its flux across a face: the
// reference's `energy` and `energy_flux` with z = 0. The bed's part, g h z and its flux g z times
// the mass flux, is linear in the face's formula, so `update_main` adds it against the cell's own
// bed: the reference's number in exact arithmetic, and in single precision without the rounding of
// a bed's height above its datum.
float energy(float g, float h, float un, float ut) {
  precise float nn = un * un;
  precise float tt = ut * ut;
  precise float s = nn + tt;
  precise float half_h = 0.5 * h;
  precise float k = half_h * s;
  precise float e = k + pressure(g, h);
  return e;
}

float energy_flux(float g, float h, float un, float ut) {
  precise float nn = un * un;
  precise float tt = ut * ut;
  precise float s = nn + tt;
  precise float half_h = 0.5 * h;
  precise float k = half_h * s;
  precise float p = 2.0 * pressure(g, h);
  precise float e = k + p;
  precise float f = un * e;
  return f;
}

// The flux of the system without a bed between two states (Bollermann et al. 2014, (2.8) with
// (2.13)-(2.14)), the reference's `face_flux` line for line. Two identical states give that
// state's exact flux, which keeps a lake at rest at rest to the bit.
Flux face_flux(float g, float hl, float ul, float vl, float hr, float ur, float vr) {
  Flux f;
  f.g = 0.0;
  if (hl == hr && ul == ur && vl == vr) {
    precise float q = hl * ul;
    precise float qu = q * ul;
    precise float n = qu + pressure(g, hl);
    precise float t = q * vl;
    f.h = q;
    f.n = n;
    f.t = t;
    if (k_carried != 0u) f.g = energy_flux(g, hl, ul, vl);
    return f;
  }
  precise float gl = g * hl;
  precise float gr = g * hr;
  precise float cl = sqrt_op(gl);
  precise float cr = sqrt_op(gr);
  precise float ap = max(max(ur + cr, ul + cl), 0.0);
  precise float am = min(min(ur - cr, ul - cl), 0.0);
  precise float span = ap - am;
  if (!(span > 0.0)) {
    f.h = 0.0;
    f.n = 0.0;
    f.t = 0.0;
    return f;
  }
  precise float ql = hl * ul;
  precise float qr = hr * ur;
  precise float apam = ap * am;
  precise float h1 = ap * ql;
  precise float h2 = am * qr;
  precise float h3 = hr - hl;
  precise float h4 = apam * h3;
  precise float h5 = h1 - h2;
  precise float h6 = h5 + h4;
  precise float n1 = ql * ul;
  precise float n2 = n1 + pressure(g, hl);
  precise float n3 = ap * n2;
  precise float n4 = qr * ur;
  precise float n5 = n4 + pressure(g, hr);
  precise float n6 = am * n5;
  precise float n7 = qr - ql;
  precise float n8 = apam * n7;
  precise float n9 = n3 - n6;
  precise float n10 = n9 + n8;
  precise float t1 = ql * vl;
  precise float t2 = ap * t1;
  precise float t3 = qr * vr;
  precise float t4 = am * t3;
  precise float t5 = hr * vr;
  precise float t6 = hl * vl;
  precise float t7 = t5 - t6;
  precise float t8 = apam * t7;
  precise float t9 = t2 - t4;
  precise float t10 = t9 + t8;
  f.h = div_op(h6, span);
  f.n = div_op(n10, span);
  f.t = div_op(t10, span);
  if (k_carried != 0u) {
    precise float g1 = ap * energy_flux(g, hl, ul, vl);
    precise float g2 = am * energy_flux(g, hr, ur, vr);
    precise float g3 = energy(g, hr, ur, vr) - energy(g, hl, ul, vl);
    precise float g4 = apam * g3;
    precise float g5 = g1 - g2;
    precise float g6 = g5 + g4;
    f.g = div_op(g6, span);
  }
  return f;
}

// The speed at which water enters a front through a face, 0 where the face is none: the reference's
// `front_speed` line for line (docs/subsystems/water_state.md, "A front, and the foam it makes").
float front_speed(float g, float dry, float rise, float hl, float ul, float hr, float ur) {
  const float ha = hl < hr ? hl : hr;
  const float hb = hl < hr ? hr : hl;
  precise float dh = hb - ha;
  precise float du = ul - ur;
  precise float least = rise * ha;
  if (!(ha >= dry) || !(dh > 0.0) || !(dh >= least) || !(du > 0.0)) return 0.0;
  precise float m = hb * du;
  const float w = div_op(m, dh);
  precise float gh = g * ha;
  return w >= sqrt_op(gh) ? w : 0.0;
}

// Whether a front's face passes from shooting to tranquil in the ground's frame: the reference's
// `front_stands` line for line.
bool front_stands(float g, float hl, float ul, float hr, float ur) {
  const bool left = hl < hr;  // the shallow side
  const float ha = left ? hl : hr;
  const float hb = left ? hr : hl;
  const float ua = left ? ul : ur;
  const float ub = left ? ur : ul;
  precise float aa = ua * ua;
  precise float ga = g * ha;
  precise float bb = ub * ub;
  precise float gb = g * hb;
  return aa >= ga && bb < gb;
}

// Whether a cell's surface rises as a breaking wave's does, its depth going from h0 to h1 over a
// transport dt long: the reference's `surface_breaks` line for line.
bool surface_breaks(float g, float h0, float h1, float dt) {
  precise float rise = h1 - h0;
  const float rate = div_op(rise, dt);
  precise float gh = g * h0;
  precise float least = k_breaking_rise * sqrt_op(gh);
  return rate >= least;
}

// One face between a left (or south) cell and a right (or north) cell, the reference's
// ENGINE_WATER_FACE: the face's bed the larger of the two, each side's depth reconstructed against
// it, the flux between them, and the normal momentum's flux less each side's own pressure.
struct Face {
  float h;
  float nl;  // normal momentum's flux less the left side's pressure
  float nr;  // less the right side's
  float t;
  // k_carried only, else 0 (a stored face holds the four above; a grid that carries refuses them):
  float g;  // the energy's flux, the bed at zero
  float z;  // the face's bed
  float w;  // the speed into a front, negative where that front stands
};

// The film's push on the higher cell's water down a falling bed (W260), the reference's
// `film_push` line for line: g times the integral over the fall dz of the higher cell's own depth
// above the lower cell's level wedge, the fall capped at one cell's width dx (ADR-0086). Only
// + - * and min / max, so it is the same bytes with or without k_fixed_ops.
float film_push(float g, float high, float low, float dz, float dx) {
  precise float fall = dz < dx ? dz : dx;
  precise float d = low - high;
  precise float t1 = d < 0.0 ? 0.0 : (d < fall ? d : fall);
  precise float t2 = low < fall ? low : fall;
  precise float a = t2 - d;
  precise float b = t1 - d;
  precise float aa = a * a;
  precise float bb = b * b;
  precise float ab = aa - bb;
  precise float wedge = 0.5 * ab;
  precise float r = fall - t2;
  precise float film = high * r;
  precise float sum = wedge + film;
  precise float push = g * sum;
  return push;
}

Face face(float g, float hl0, float zl, float ln, float lt, float hr0, float zr, float rn,
          float rt) {
  precise float zf = max(zl, zr);
  precise float sl = hl0 + zl;
  precise float el = sl - zf;
  precise float sr = hr0 + zr;
  precise float er = sr - zf;
  precise float hl = el > 0.0 ? el : 0.0;
  precise float hr = er > 0.0 ? er : 0.0;
  const Flux f = face_flux(g, hl, ln, lt, hr, rn, rt);
  Face out;
  precise float nl = f.n - pressure(g, hl);
  precise float nr = f.n - pressure(g, hr);
  if (zl > zr) {
    precise float dz = zl - zr;
    nl = nl - film_push(g, hl0, hr0, dz, g_step.cell_m);
  } else if (zr > zl) {
    precise float dz = zr - zl;
    nr = nr - film_push(g, hr0, hl0, dz, g_step.cell_m);
  }
  out.h = f.h;
  out.nl = nl;
  out.nr = nr;
  out.t = f.t;
  out.g = f.g;
  out.z = 0.0;
  out.w = 0.0;
  if (k_carried != 0u) {
    out.z = zf;
    const float into =
        front_speed(g, g_step.dry_depth_m, carried_params()[0].front_rise, hl, ln, hr, rn);
    out.w = into > 0.0 && front_stands(g, hl, ln, hr, rn) ? -into : into;
  }
  return out;
}

// ---- the state --------------------------------------------------------------------------------

struct Cell {
  float h;
  float u;
  float v;
  float z;
};

Cell load_cell(uint i) {
  const uint cells = g_step.nx * g_step.ny;
  float* state = (float*)g_step.state_in;
  float* bed = (float*)g_step.bed;
  Cell c;
  c.h = state[i];
  const bool wet = c.h >= g_step.dry_depth_m;
  c.u = wet ? div_op(state[cells + i], c.h) : 0.0;
  c.v = wet ? div_op(state[2u * cells + i], c.h) : 0.0;
  c.z = bed[i];
  return c;
}

// |u| + c and |v| + c of a cell's state, as the reference's `velocity_rows` takes them.
float2 cell_speeds(float h, float hu, float hv) {
  const bool wet = h >= g_step.dry_depth_m;
  precise float u = wet ? div_op(hu, h) : 0.0;
  precise float v = wet ? div_op(hv, h) : 0.0;
  precise float gh = g_step.gravity * h;
  precise float c = sqrt_op(gh);
  precise float au = abs(u) + c;
  precise float av = abs(v) + c;
  return float2(au, av);
}

// ---- the edges (W229, W251) -------------------------------------------------------------------
//
// The reference's edges (domain/water_state, "Edges"), kept apart from the interior's faces. A
// wall, an open edge and an outflow-only edge are the cell against itself with its normal velocity
// negated, kept, or kept where it points out and negated where it points in. A flux, stage or
// critical edge has a ghost an edge cell, which edges_main writes once a step from the state the
// faces read, before the step's length, as the reference's ghost_edges does.
//
// `ghosts` holds float4s: [0] each edge's value (a flux edge's discharge in, m^3/s; a stage edge's
// level from the grid's datum, m), written by the host; [1] the ghosts' fastest |u| + c across x
// faces and y faces; then a ghost an edge cell, west's ny, east's ny, south's nx, north's nx, each
// (depth, velocity along the face's axis, velocity across it, 0).

uint ghost_slot(uint e, uint k) {
  const uint nx = g_step.nx;
  const uint ny = g_step.ny;
  const uint base = e == 0u ? 0u : e == 1u ? ny : e == 2u ? 2u * ny : 2u * ny + nx;
  return 2u + base + k;
}

uint edge_cell(uint e, uint k) {
  const uint nx = g_step.nx;
  const uint ny = g_step.ny;
  if (e == 0u) return k * nx;
  if (e == 1u) return k * nx + nx - 1u;
  if (e == 2u) return k;
  return (ny - 1u) * nx + k;
}

// A side split by cells (W280, W305): behind the ghosts, in 32-bit words, each edge's count of flux
// cells, each split edge's level (from the grid's datum, m), then a kind an edge cell in the ghosts'
// order (DeviceStep::create and set_edges write them). A side of one kind reads none of it.
uint kinds_word() { return (2u + 2u * (g_step.nx + g_step.ny)) * 4u; }

// Edge e's k-th cell's kind: its side's, or for a split side its own (the reference's edge_kind_).
uint cell_kind(uint e, uint k) {
  const uint kind = edge_kind(e);
  if (kind != k_edge_by_cell) return kind;
  return ((uint*)g_step.ghosts)[kinds_word() + 2u * k_edge_count + ghost_slot(e, k) - 2u];
}

// A value a run (W316), behind the kinds, in 32-bit words: each side's valued bits (1: its flux
// runs' discharges, 2: its stage runs' levels; set_edges), each side's first run and its count of
// runs, each edge cell's run in its side's list, then per run its value (a float: a flux run's
// discharge, a stage run's level from the grid's datum; set_edges) and its flux cells (create).
// Read only for a split side whose valued bits are not zero; DeviceStep::create writes it with the
// kinds and set_edges the values (the reference's edge_run_, run_first_ and run_flux_cells_).
uint runs_word() { return kinds_word() + 2u * k_edge_count + 2u * (g_step.nx + g_step.ny); }

uint run_of(uint e, uint k) {
  return ((uint*)g_step.ghosts)[runs_word() + 3u * k_edge_count + ghost_slot(e, k) - 2u];
}

uint run_slot_word(uint slot) {
  return runs_word() + 3u * k_edge_count + 2u * (g_step.nx + g_step.ny) + 2u * slot;
}

// The face between edge e's cell c (its k-th) and its ghost; cn and ct the cell's velocities along
// the face's axis and across it. The reference's edge_face_x and edge_face_y.
Face edge_face(float g, uint e, uint k, Cell c, float cn, float ct) {
  const uint kind = cell_kind(e, k);
  const bool first = e == 0u || e == 2u;  // the ghost is the face's west or south side
  if (kind <= k_edge_outflow) {
    float sign = kind == k_edge_open ? 1.0 : -1.0;
    if (kind == k_edge_outflow) sign = (first ? cn <= 0.0 : cn >= 0.0) ? 1.0 : -1.0;
    precise float gn = sign * cn;
    if (first) return face(g, c.h, c.z, gn, ct, c.h, c.z, cn, ct);
    return face(g, c.h, c.z, cn, ct, c.h, c.z, gn, ct);
  }
  const float4 gh = ((float4*)g_step.ghosts)[ghost_slot(e, k)];
  Face f;
  if (first)
    f = face(g, gh.x, c.z, gh.y, gh.z, c.h, c.z, cn, ct);
  else
    f = face(g, c.h, c.z, cn, ct, gh.x, c.z, gh.y, gh.z);
  f.w = 0.0;  // a ghost stands for no water, so it makes no front
  return f;
}

// A cell's conveyance h^(5/3) / n, the reference's form and order; zero when dry.
float conveyance(uint i) {
  const float h = ((float*)g_step.state_in)[i];
  if (!(h >= g_step.dry_depth_m)) return 0.0;
  float n = 1.0;
  if ((g_step.flags & k_flag_manning) != 0u) {
    const float m = ((float*)g_step.manning)[i];
    n = m > 0.0 ? m : 1.0;
  }
  precise float cb = cbrt_op(h);
  precise float a = h * cb;
  precise float b = a * cb;
  return div_op(b, n);
}

// The flux edge's ghost: the root s = sqrt(h_g) of 2 sqrt(g) s^3 - r s^2 - q = 0 by Newton's steps
// falling from a point right of it, stopped at the first that does not fall (the reference's
// flux_ghost_root, whose page derives it).
float flux_ghost_root(float sqrt_g, float r, float q) {
  precise float two_sg = 2.0 * sqrt_g;
  if (!(q > 0.0)) return r > 0.0 ? div_op(r, two_sg) : 0.0;
  const float rp = r > 0.0 ? r : 0.0;
  precise float sum = rp + q;
  const float start = div_op(sum, two_sg);
  float s = start > 1.0 ? start : 1.0;
  for (uint i = 0u; i < 128u; ++i) {
    precise float a1 = two_sg * s;
    precise float a2 = a1 - r;
    precise float a3 = a2 * s;
    precise float a4 = a3 * s;
    precise float f = a4 - q;
    precise float b1 = 6.0 * sqrt_g;
    precise float b2 = b1 * s;
    precise float b3 = 2.0 * r;
    precise float b4 = b2 - b3;
    precise float d = b4 * s;
    precise float next = s - div_op(f, d);
    if (!(next < s)) break;
    s = next;
  }
  return s;
}

groupshared float s_conv[k_group_cells];
groupshared float s_ga[k_group_cells];
groupshared float s_gb[k_group_cells];
groupshared float s_run_sum[k_group_cells];  // a valued side's flux runs' conveyance sums (W316)

// One workgroup: every flux, stage or critical edge's ghosts and their fastest speeds. A flux
// edge's conveyance is summed in a fixed order (each thread a run of the edge's cells in order,
// then the runs in order), so a device gives the same bytes every time; the reference sums the
// edge in one run, which differs from this in rounding only.
[shader("compute")]
[numthreads(256, 1, 1)]
void edges_main(uint3 lid : SV_GroupThreadID) {
  const uint t = lid.x;
  const float g = g_step.gravity;
  const float dry = g_step.dry_depth_m;
  const float sqrt_g = sqrt_op(g);
  const uint cells = g_step.nx * g_step.ny;
  float* state = (float*)g_step.state_in;
  float* bed = (float*)g_step.bed;
  float4* ghosts = (float4*)g_step.ghosts;
  const float4 values = ghosts[0];
  float a = 0.0;
  float b = 0.0;
  for (uint e = 0u; e < k_edge_count; ++e) {
    const uint side = edge_kind(e);  // the same for every thread: the barriers below are uniform
    if (side < k_edge_flux) continue;
    const bool x_edge = e < 2u;
    const uint count = x_edge ? g_step.ny : g_step.nx;
    const float out_sign = (e == 0u || e == 2u) ? -1.0 : 1.0;
    const float value = e == 0u ? values.x : e == 1u ? values.y : e == 2u ? values.z : values.w;
    // A split side's flux cells share its discharge (`value`) and its stage cells hold its level
    // behind the ghosts; a side of one kind has the one value and all its cells.
    // The two reads behind the ghosts are if-blocks, never a conditional expression: a buffer with
    // no split side ends at the ghosts, and both arms of a select may be evaluated.
    const bool split = side == k_edge_by_cell;
    float level = value;
    uint flux_count = count;
    uint valued = 0u;  // a value a run (W316): 1 its flux runs' discharges, 2 its runs' levels
    uint first_run = 0u;
    uint run_count = 0u;
    if (split) {
      level = ((float*)g_step.ghosts)[kinds_word() + k_edge_count + e];
      flux_count = ((uint*)g_step.ghosts)[kinds_word() + e];
      valued = ((uint*)g_step.ghosts)[runs_word() + e];
      first_run = ((uint*)g_step.ghosts)[runs_word() + k_edge_count + e];
      run_count = ((uint*)g_step.ghosts)[runs_word() + 2u * k_edge_count + e];
    }
    // A side whose runs carry their own discharges sums each flux run's conveyance on its own: the
    // same threads' runs of the side's cells in order, then the runs in order, as the side's sum
    // below, counting only the run's flux cells, so a side of one flux run sums what it summed. The
    // loop and its barriers are uniform: every thread reads the same counts.
    if ((valued & 1u) != 0u) {
      const uint chunk = (count + k_group_cells - 1u) / k_group_cells;
      const uint begin = t * chunk;
      const uint end = min(begin + chunk, count);
      for (uint r = 0u; r < run_count; ++r) {
        if (((uint*)g_step.ghosts)[run_slot_word(first_run + r) + 1u] == 0u) continue;
        float part = 0.0;
        for (uint k = begin; k < end; ++k) {
          const bool mine = cell_kind(e, k) == k_edge_flux && run_of(e, k) == r;
          const float ck = mine ? conveyance(edge_cell(e, k)) : 0.0;
          precise float p = part + ck;
          part = p;
        }
        s_conv[t] = part;
        GroupMemoryBarrierWithGroupSync();
        float total = 0.0;
        for (uint j = 0u; j < k_group_cells; ++j) {
          precise float p = total + s_conv[j];
          total = p;
        }
        if (t == 0u) s_run_sum[r] = total;
        GroupMemoryBarrierWithGroupSync();
      }
    }
    float conveyance_sum = 0.0;
    if ((side == k_edge_flux || split) && (valued & 1u) == 0u) {
      const uint run = (count + k_group_cells - 1u) / k_group_cells;
      const uint begin = t * run;
      const uint end = min(begin + run, count);
      float part = 0.0;
      for (uint k = begin; k < end; ++k) {
        const float ck = cell_kind(e, k) == k_edge_flux ? conveyance(edge_cell(e, k)) : 0.0;
        precise float p = part + ck;
        part = p;
      }
      s_conv[t] = part;
      GroupMemoryBarrierWithGroupSync();
      float total = 0.0;
      for (uint j = 0u; j < k_group_cells; ++j) {
        precise float p = total + s_conv[j];
        total = p;
      }
      conveyance_sum = total;
      GroupMemoryBarrierWithGroupSync();
    }
    for (uint k = t; k < count; k += k_group_cells) {
      const uint kind = cell_kind(e, k);
      if (kind < k_edge_flux) continue;  // a split side's wall, open or outflow-only cell
      const uint i = edge_cell(e, k);
      const float h = state[i];
      const bool wet = h >= dry;
      const float hn = state[(x_edge ? 1u : 2u) * cells + i];
      const float ht = state[(x_edge ? 2u : 1u) * cells + i];
      const float un = wet ? div_op(hn, h) : 0.0;
      const float ut = wet ? div_op(ht, h) : 0.0;
      precise float out = out_sign * un;
      precise float gh = g * h;
      const float c = sqrt_op(gh);
      float hg = 0.0;
      float out_g = 0.0;
      float tg = ut;
      // A valued side's cell takes its run's value, sum and flux cells (W316); else the side's.
      float cell_value = value;
      float cell_sum = conveyance_sum;
      uint cell_sharers = flux_count;
      float cell_level = level;
      if (valued != 0u) {
        const uint r = run_of(e, k);
        const uint slot = run_slot_word(first_run + r);
        if (kind == k_edge_flux && (valued & 1u) != 0u) {
          cell_value = ((float*)g_step.ghosts)[slot];
          cell_sum = s_run_sum[r];
          cell_sharers = ((uint*)g_step.ghosts)[slot + 1u];
        }
        if (kind == k_edge_stage && (valued & 2u) != 0u) cell_level = ((float*)g_step.ghosts)[slot];
      }
      if (kind == k_edge_flux) {
        float share;
        if (cell_sum > 0.0) {
          precise float dk = cell_value * conveyance(i);
          share = div_op(dk, cell_sum);
        } else {
          share = div_op(cell_value, float(cell_sharers));
        }
        const float q = div_op(share, g_step.cell_m);
        precise float twice_c = 2.0 * c;
        precise float r = out + twice_c;
        const float s = flux_ghost_root(sqrt_g, r, q);
        precise float ss = s * s;
        hg = ss;
        if (hg > 0.0) {
          precise float m = -q;
          out_g = div_op(m, hg);
        }
        tg = 0.0;
      } else if (kind == k_edge_stage) {
        precise float depth = cell_level - bed[i];
        hg = depth > 0.0 ? depth : 0.0;
        if (wet && hg >= dry) {
          precise float ghg = g * hg;
          const float cg = sqrt_op(ghg);
          precise float dc = c - cg;
          precise float twice = 2.0 * dc;
          precise float o = out + twice;
          out_g = o;
        }
      } else {
        precise float oo = out * out;
        precise float twice_g = 2.0 * g;
        const float kinetic = div_op(oo, twice_g);
        precise float energy_head = h + kinetic;
        precise float two_e = 2.0 * energy_head;
        hg = div_op(two_e, 3.0);
        precise float ghg = g * hg;
        out_g = sqrt_op(ghg);
      }
      precise float n = out_sign * out_g;
      ghosts[ghost_slot(e, k)] = float4(hg, n, tg, 0.0);
      precise float ghg2 = g * hg;
      precise float speed = abs(out_g) + sqrt_op(ghg2);
      if (x_edge)
        a = max(a, speed);
      else
        b = max(b, speed);
    }
  }
  s_ga[t] = a;
  s_gb[t] = b;
  GroupMemoryBarrierWithGroupSync();
  [ForceUnroll]
  for (uint stride = k_group_cells / 2u; stride > 0u; stride >>= 1u) {
    if (t < stride) {
      s_ga[t] = max(s_ga[t], s_ga[t + stride]);
      s_gb[t] = max(s_gb[t], s_gb[t + stride]);
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (t == 0u) ghosts[1] = float4(s_ga[0], s_gb[0], 0.0, 0.0);
}

// ---- the wet workgroups (W403) ------------------------------------------------------------------
//
// Compiled only into shaders/water_step_wet.slang's module, which defines WATER_WET_GROUPS and
// includes this file: StepOptions::wet_groups runs that module, and without the define nothing of
// this is in the text the plain module is compiled from (docs/subsystems/water_live.md, "Only the
// wet workgroups"). mark_main, one workgroup before each update, lists the workgroups the update
// must run and update_main is dispatched over the list. A workgroup left out holds zero bits in
// every plane of both copies of the state and would have written zero again.
#ifdef WATER_WET_GROUPS

// state_in is the state's second copy (DeviceStep::params): which occupancy is whose.
static const uint k_flag_second_copy = 512u;

// A workgroup's occupancy in one copy of the state: any bit set in any plane of any of its cells,
// and a depth with any bit set in the column or the row that faces a neighbour. Mirrored by
// wet_groups.h.
static const uint k_wet_any = 1u;
static const uint k_wet_west = 2u;
static const uint k_wet_east = 4u;
static const uint k_wet_south = 8u;
static const uint k_wet_north = 16u;

// The buffer at faces_x, which this form never uses for faces: a word a workgroup, four times over:
// the first copy's occupancy, the second's, the inputs (k_flag_source where a source is not zero or
// less, k_flag_feet where a fall lands; the host's), and the list mark_main writes. At faces_y, the
// indirect dispatch's three words.
uint* wet_words() { return (uint*)g_step.faces_x; }

uint group_total() {
  return g_step.groups_x * ((g_step.ny + k_group_side - 1u) / k_group_side);
}

uint copy_in() { return (g_step.flags & k_flag_second_copy) != 0u ? 1u : 0u; }

groupshared uint s_wet;

// The occupancy bits cell (x, y) of `state` gives its workgroup. A cell with a wave speed has a
// depth, so only a cell without one is read back; it is read from the copy just written, because a
// plane the step did not write (the remainder, without k_flag_compensate) keeps what it held.
uint cell_bits(float* state, uint x, uint y, float2 speeds) {
  uint depth = 1u;
  if (!(speeds.x > 0.0)) {
    const uint cells = g_step.nx * g_step.ny;
    const uint i = y * g_step.nx + x;
    const uint planes = k_carried != 0u ? k_first_carried + k_carried + 1u : k_first_carried;
    depth = asuint(state[i]);
    uint held = depth;
    for (uint p = 1u; p < planes; ++p)
      held |= asuint(state[p * cells + i]);
    if (held == 0u) return 0u;
  }
  uint bits = k_wet_any;
  if (depth != 0u) {
    const uint lx = x % k_group_side;
    const uint ly = y % k_group_side;
    if (lx == 0u) bits |= k_wet_west;
    if (lx == k_group_side - 1u) bits |= k_wet_east;
    if (ly == 0u) bits |= k_wet_south;
    if (ly == k_group_side - 1u) bits |= k_wet_north;
  }
  return bits;
}

// After write_partial, whose barriers stand between thread 0's clearing of s_wet and this. The OR
// is the same in any order.
void store_occupancy(uint local, uint group, uint copy, uint bits) {
  if (bits != 0u) InterlockedOr(s_wet, bits);
  GroupMemoryBarrierWithGroupSync();
  if (local == 0u) wet_words()[copy * group_total() + group] = s_wet;
}

// Whether a ghost beside workgroup (gx, gy) holds water: any bit of a ghost's depth along the
// workgroup's part of a side that has ghosts (edges_main has written this step's).
bool ghost_water(uint gx, uint gy) {
  const uint nx = g_step.nx;
  const uint ny = g_step.ny;
  const uint groups_y = (ny + k_group_side - 1u) / k_group_side;
  uint held = 0u;
  for (uint e = 0u; e < k_edge_count; ++e) {
    if (edge_kind(e) < k_edge_flux) continue;
    const bool beside = e == 0u   ? gx == 0u
                        : e == 1u ? gx + 1u == g_step.groups_x
                        : e == 2u ? gy == 0u
                                  : gy + 1u == groups_y;
    if (!beside) continue;
    const uint from = (e < 2u ? gy : gx) * k_group_side;
    const uint to = min(from + k_group_side, e < 2u ? ny : nx);
    for (uint k = from; k < to; ++k) {
      if (cell_kind(e, k) < k_edge_flux) continue;  // edges_main writes a split side's wall no ghost
      held |= asuint(((float4*)g_step.ghosts)[ghost_slot(e, k)].x);
    }
  }
  return held != 0u;
}

// The rule. A cell reads itself and its four neighbours, so a workgroup must run if either copy
// holds a bit in it (its own water, or an older state to be written over), if water comes to it from
// a source, a fall or a ghost, or if a neighbour's cells against it hold a depth. A corner is no
// neighbour. Mirrored by wet_groups.h's group_runs, operand for operand.
bool group_runs(uint here, uint before, uint input, uint west, uint east, uint south, uint north,
                bool ghost) {
  return ((here | before) & k_wet_any) != 0u || input != 0u || (west & k_wet_east) != 0u ||
         (east & k_wet_west) != 0u || (south & k_wet_north) != 0u || (north & k_wet_south) != 0u ||
         ghost;
}

bool group_due(uint group) {
  uint* words = wet_words();
  const uint total = group_total();
  const uint across = g_step.groups_x;
  const uint gx = group % across;
  const uint gy = group / across;
  uint* here = words + copy_in() * total;
  uint* before = words + (1u - copy_in()) * total;
  const uint input = words[2u * total + group] & g_step.flags;
  const uint west = gx > 0u ? here[group - 1u] : 0u;
  const uint east = gx + 1u < across ? here[group + 1u] : 0u;
  const uint south = gy > 0u ? here[group - across] : 0u;
  const uint north = group + across < total ? here[group + across] : 0u;
  return group_runs(here[group], before[group], input, west, east, south, north,
                    ghost_water(gx, gy));
}

groupshared uint s_due[k_group_cells];

// One workgroup: each thread counts the due workgroups of its own run of the grid's, then writes
// them behind those of the threads before it, so the list is in the grid's order with no atomic.
[shader("compute")]
[numthreads(256, 1, 1)]
void mark_main(uint3 lid : SV_GroupThreadID) {
  const uint t = lid.x;
  const uint total = group_total();
  const uint share = (total + k_group_cells - 1u) / k_group_cells;
  const uint first = min(t * share, total);
  const uint last = min(first + share, total);
  uint mine = 0u;
  for (uint g = first; g < last; ++g)
    if (group_due(g)) ++mine;
  s_due[t] = mine;
  GroupMemoryBarrierWithGroupSync();
  uint at = 0u;
  uint due = 0u;
  for (uint k = 0u; k < k_group_cells; ++k) {
    if (k < t) at += s_due[k];
    due += s_due[k];
  }
  uint* list = wet_words() + 3u * total;
  for (uint g = first; g < last; ++g) {
    if (!group_due(g)) continue;
    list[at] = g;
    ++at;
  }
  if (t != 0u) return;
  uint* args = (uint*)g_step.faces_y;
  args[0] = due;
  args[1] = 1u;
  args[2] = 1u;
}

#endif  // WATER_WET_GROUPS

// ---- a workgroup's record ---------------------------------------------------------------------

groupshared float s_speed_x[k_group_cells];
groupshared float s_speed_y[k_group_cells];
groupshared float s_source[k_group_cells];
groupshared float4 s_open[k_group_cells];  // each edge's own sum, a component each (W228)
groupshared float s_roundoff[k_group_cells];

// A fixed tree over the workgroup's 256 slots: the same pairs added in the same order every time.
// A maximum is exact in any order; a sum is the same bytes because the order is fixed. Each edge's
// sum is a tree of its own, so what one edge carries never rounds into another's.
void write_partial(uint local, uint group, float2 speeds, float source, float4 open, float roundoff) {
  s_speed_x[local] = speeds.x;
  s_speed_y[local] = speeds.y;
  s_source[local] = source;
  s_open[local] = open;
  s_roundoff[local] = roundoff;
  GroupMemoryBarrierWithGroupSync();
  [ForceUnroll]
  for (uint stride = k_group_cells / 2u; stride > 0u; stride >>= 1u) {
    if (local < stride) {
      s_speed_x[local] = max(s_speed_x[local], s_speed_x[local + stride]);
      s_speed_y[local] = max(s_speed_y[local], s_speed_y[local + stride]);
      precise float a = s_source[local] + s_source[local + stride];
      precise float4 b = s_open[local] + s_open[local + stride];
      precise float c = s_roundoff[local] + s_roundoff[local + stride];
      s_source[local] = a;
      s_open[local] = b;
      s_roundoff[local] = c;
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (local == 0u) {
    WaterPartial p;
    p.speed_x = s_speed_x[0];
    p.speed_y = s_speed_y[0];
    p.source_m3 = s_source[0];
    p.roundoff_m3 = s_roundoff[0];
    p.open_m3[0] = s_open[0].x;
    p.open_m3[1] = s_open[0].y;
    p.open_m3[2] = s_open[0].z;
    p.open_m3[3] = s_open[0].w;
    ((WaterPartial*)g_step.partials)[group] = p;
  }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void prime_main(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
  const uint local = lid.y * k_group_side + lid.x;
  const uint group = gid.y * g_step.groups_x + gid.x;
  float2 speeds = float2(0.0, 0.0);
  if (id.x < g_step.nx && id.y < g_step.ny) {
    const uint cells = g_step.nx * g_step.ny;
    const uint i = id.y * g_step.nx + id.x;
    float* state = (float*)g_step.state_in;
    speeds = cell_speeds(state[i], state[cells + i], state[2u * cells + i]);
  }
#ifdef WATER_WET_GROUPS
  if (local == 0u) s_wet = 0u;
#endif
  write_partial(local, group, speeds, 0.0, float4(0.0, 0.0, 0.0, 0.0), 0.0);
#ifdef WATER_WET_GROUPS
  uint bits = 0u;
  if (id.x < g_step.nx && id.y < g_step.ny)
    bits = cell_bits((float*)g_step.state_in, id.x, id.y, speeds);
  store_occupancy(local, group, copy_in(), bits);
#endif
}

// ---- the step's length and the ledger ---------------------------------------------------------

// Adds x to the pair (hi, lo): Knuth's TwoSum, then the pair renormalized (Dekker's Fast2Sum).
void pair_add(inout float hi, inout float lo, float x) {
  precise float s = hi + x;
  precise float bb = s - hi;
  precise float sa = s - bb;
  precise float da = hi - sa;
  precise float db = x - bb;
  precise float e = da + db;
  precise float l = lo + e;
  precise float h2 = s + l;
  precise float back = h2 - s;
  precise float l2 = l - back;
  hi = h2;
  lo = l2;
}

groupshared float s_a[k_group_cells];
groupshared float s_b[k_group_cells];
groupshared float s_src[k_group_cells];
groupshared float4 s_opn[k_group_cells];  // each edge's own sum (W228)
groupshared float s_rnd[k_group_cells];

[shader("compute")]
[numthreads(256, 1, 1)]
void dt_main(uint3 lid : SV_GroupThreadID) {
  const uint t = lid.x;
  WaterPartial* partials = (WaterPartial*)g_step.partials;
  float a = 0.0;
  float b = 0.0;
  float src = 0.0;
  float4 opn = float4(0.0, 0.0, 0.0, 0.0);
  float rnd = 0.0;
  for (uint g = t; g < g_step.group_count; g += k_group_cells) {
    const WaterPartial p = partials[g];
    a = max(a, p.speed_x);
    b = max(b, p.speed_y);
    precise float s1 = src + p.source_m3;
    precise float4 s2 = opn + float4(p.open_m3[0], p.open_m3[1], p.open_m3[2], p.open_m3[3]);
    precise float s3 = rnd + p.roundoff_m3;
    src = s1;
    opn = s2;
    rnd = s3;
    // Counted once: a flush followed by a step must not add the same volumes twice.
    partials[g].source_m3 = 0.0;
    [ForceUnroll]
    for (uint e = 0u; e < k_edge_count; ++e)
      partials[g].open_m3[e] = 0.0;
    partials[g].roundoff_m3 = 0.0;
  }
  s_a[t] = a;
  s_b[t] = b;
  s_src[t] = src;
  s_opn[t] = opn;
  s_rnd[t] = rnd;
  GroupMemoryBarrierWithGroupSync();
  [ForceUnroll]
  for (uint stride = k_group_cells / 2u; stride > 0u; stride >>= 1u) {
    if (t < stride) {
      s_a[t] = max(s_a[t], s_a[t + stride]);
      s_b[t] = max(s_b[t], s_b[t + stride]);
      precise float x = s_src[t] + s_src[t + stride];
      precise float4 y = s_opn[t] + s_opn[t + stride];
      precise float z = s_rnd[t] + s_rnd[t + stride];
      s_src[t] = x;
      s_opn[t] = y;
      s_rnd[t] = z;
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (t != 0u) return;
  WaterLedger* ledger = (WaterLedger*)g_step.ledger;
  WaterLedger l = ledger[0];
  pair_add(l.source_hi, l.source_lo, s_src[0]);
  pair_add(l.open_hi[0], l.open_lo[0], s_opn[0].x);
  pair_add(l.open_hi[1], l.open_lo[1], s_opn[0].y);
  pair_add(l.open_hi[2], l.open_lo[2], s_opn[0].z);
  pair_add(l.open_hi[3], l.open_lo[3], s_opn[0].w);
  pair_add(l.roundoff_hi, l.roundoff_lo, s_rnd[0]);
  // max_dt == 0 is a flush: the sums are folded in and no step is chosen.
  if (g_step.max_dt > 0.0) {
    float sa = s_a[0];
    float sb = s_b[0];
    if (any_ghost_edge()) {
      // The ghosts' speeds join the cells', as the reference's step takes them.
      const float4 gs = ((float4*)g_step.ghosts)[1];
      sa = max(sa, gs.x);
      sb = max(sb, gs.y);
    }
    precise float speed = sa + sb;
    precise float reach = g_step.cfl * g_step.cell_m;
    const float stable = speed > 0.0 ? div_op(reach, speed) : positive_infinity();
    float dt = min(stable, g_step.max_dt);
    dt = min(dt, l.remaining_s);
    precise float left = l.remaining_s - dt;
    l.remaining_s = left;
    l.dt = dt;
    pair_add(l.time_hi, l.time_lo, dt);
    l.steps = l.steps + (dt > 0.0 ? 1u : 0u);
  } else {
    l.dt = 0.0;
  }
  ledger[0] = l;
}

// ---- the faces, computed once each (k_flag_stored_faces) --------------------------------------

Face load_face(uint64_t address, uint f) {
  const float4 v = ((float4*)address)[f];
  Face out;
  out.h = v.x;
  out.nl = v.y;
  out.nr = v.z;
  out.t = v.w;
  out.g = 0.0;
  out.z = 0.0;
  out.w = 0.0;
  return out;
}

void store_face(uint64_t address, uint f, Face face) {
  ((float4*)address)[f] = float4(face.h, face.nl, face.nr, face.t);
}

// x faces: thread (f, y) for f in [0, nx], face f west of cell f; the reference's x_face_rows.
[shader("compute")]
[numthreads(16, 16, 1)]
void faces_x_main(uint3 id : SV_DispatchThreadID) {
  const uint nx = g_step.nx;
  if (id.x > nx || id.y >= g_step.ny) return;
  if (!(((WaterLedger*)g_step.ledger)[0].dt > 0.0)) return;
  const float g = g_step.gravity;
  const uint row = id.y * nx;
  Face f;
  if (id.x == 0u) {
    const Cell c = load_cell(row);
    f = edge_face(g, 0u, id.y, c, c.u, c.v);
  } else if (id.x == nx) {
    const Cell c = load_cell(row + nx - 1u);
    f = edge_face(g, 1u, id.y, c, c.u, c.v);
  } else {
    const Cell l = load_cell(row + id.x - 1u);
    const Cell r = load_cell(row + id.x);
    f = face(g, l.h, l.z, l.u, l.v, r.h, r.z, r.u, r.v);
  }
  store_face(g_step.faces_x, id.y * (nx + 1u) + id.x, f);
}

// y faces: thread (x, r) for r in [0, ny], row r south of cell row r; the reference's y_face_rows.
[shader("compute")]
[numthreads(16, 16, 1)]
void faces_y_main(uint3 id : SV_DispatchThreadID) {
  const uint nx = g_step.nx;
  const uint ny = g_step.ny;
  if (id.x >= nx || id.y > ny) return;
  if (!(((WaterLedger*)g_step.ledger)[0].dt > 0.0)) return;
  const float g = g_step.gravity;
  Face f;
  if (id.y == 0u) {
    const Cell c = load_cell(id.x);
    f = edge_face(g, 2u, id.x, c, c.v, c.u);
  } else if (id.y == ny) {
    const Cell c = load_cell((ny - 1u) * nx + id.x);
    f = edge_face(g, 3u, id.x, c, c.v, c.u);
  } else {
    const Cell s = load_cell((id.y - 1u) * nx + id.x);
    const Cell n = load_cell(id.y * nx + id.x);
    f = face(g, s.h, s.z, s.v, s.u, n.h, n.z, n.v, n.u);
  }
  store_face(g_step.faces_y, id.y * nx + id.x, f);
}

// ---- the carried quantities (W193) ------------------------------------------------------------

// Quantity k's flux through a face between cells l and r (the same cell at an edge): the face's
// mass flux times the concentration of the cell the water leaves, the reference's.
float carried_flux(float mass, uint l, uint r, uint k) {
  const uint cells = g_step.nx * g_step.ny;
  float* state = (float*)g_step.state_in;
  const uint up = mass > 0.0 ? l : r;
  const float h_up = state[up];
  const float conc =
      h_up >= g_step.dry_depth_m ? div_op(state[(k_first_carried + k) * cells + up], h_up) : 0.0;
  precise float f = mass * conc;
  return f;
}

// A face's energy flux against the cell's own bed z.
float energy_through(float g, Face f, float z) {
  precise float dz = f.z - z;
  precise float gz = g * dz;
  precise float lift = gz * f.h;
  precise float e = f.g + lift;
  return e;
}

// What the scheme lost in a cell over the transport, W/m^2, signed: minus the density times what
// its energy gained and its faces let out. h, hu and hv are the cell's after the transport and
// before anything is clamped or added.
float scheme_loss(float g, float dt, Cell c, float h, float hu, float hv, Face fw, Face fe, Face fs,
                  Face fn) {
  const bool wet = h >= g_step.dry_depth_m;
  const float u1 = wet ? div_op(hu, h) : 0.0;
  const float v1 = wet ? div_op(hv, h) : 0.0;
  precise float gained = energy(g, h > 0.0 ? h : 0.0, u1, v1) - energy(g, c.h, c.u, c.v);
  precise float ex = energy_through(g, fe, c.z) - energy_through(g, fw, c.z);
  precise float ey = energy_through(g, fn, c.z) - energy_through(g, fs, c.z);
  precise float through = ex + ey;
  precise float rate = div_op(gained, dt) + div_op(through, g_step.cell_m);
  precise float scaled = carried_params()[0].water_density * rate;
  precise float loss = -scaled;
  return loss;
}

// The cell's carried planes and its dissipation, after everything else of the step: the
// reference's loop over them in update_rows, in its order (transport, what the dissipation makes,
// decay). `loss` is scheme_loss's and `breaks` surface_breaks'; h, hu and hv the step's result.
void write_carried(uint x, uint y, float dt, float lam, float loss, bool breaks, float h, float hu,
                   float hv, Face fw, Face fe, Face fs, Face fn) {
  const uint nx = g_step.nx;
  const uint cells = nx * g_step.ny;
  const uint i = y * nx + x;
  float* state = (float*)g_step.state_in;
  float* out = (float*)g_step.state_out;
  CarriedParams* params = carried_params();
  float speed = 0.0;
  float friction = 0.0;
  if (h >= g_step.dry_depth_m) {
    precise float u = div_op(hu, h);
    precise float v = div_op(hv, h);
    precise float uu = u * u;
    precise float vv = v * v;
    precise float s2 = uu + vv;
    speed = sqrt_op(s2);
    if ((g_step.flags & k_flag_manning) != 0u) {
      // The bed friction's work, rho g n^2 |u|^3 / h^(1/3).
      const float nn = ((float*)g_step.manning)[i];
      precise float c1 = params[0].water_density * g_step.gravity;
      precise float c2 = c1 * nn;
      precise float c3 = c2 * nn;
      precise float c4 = c3 * speed;
      precise float coeff = div_op(c4, cbrt_op(h));
      precise float f1 = coeff * speed;
      precise float f2 = f1 * speed;
      friction = f2;
    }
  }
  const float lost = loss > 0.0 ? loss : 0.0;
  precise float dissipation = lost + friction;
  // The fastest water entering a front through this cell's faces, and entering one that stands; 0
  // beside none.
  const float front = max(max(abs(fw.w), abs(fe.w)), max(abs(fs.w), abs(fn.w)));
  const float stands = max(0.0, max(max(-fw.w, -fe.w), max(-fs.w, -fn.w)));
  const uint w = x > 0u ? i - 1u : i;
  const uint e = x + 1u < nx ? i + 1u : i;
  const uint s = y > 0u ? i - nx : i;
  const uint n = y + 1u < g_step.ny ? i + nx : i;
  for (uint k = 0u; k < k_carried; ++k) {
    const CarriedQuantity cc = params[0].quantity[k];
    const uint plane = (k_first_carried + k) * cells;
    precise float d1 = carried_flux(fe.h, i, e, k) - carried_flux(fw.h, w, i, k);
    precise float d2 = carried_flux(fn.h, i, n, k) - carried_flux(fs.h, s, i, k);
    precise float d = d1 + d2;
    precise float ld = lam * d;
    precise float moved = state[plane + i] - ld;
    float q = moved;
    // At fronts only: the scheme's own loss there, where the surface rises as a breaking wave's or
    // (k_carried_standing) the front stands, gated by the water entering the front.
    const bool fronts = (cc.fronts & k_carried_fronts) != 0u;
    const bool standing = (cc.fronts & k_carried_standing) != 0u;
    const float enters = breaks ? front : (standing ? stands : 0.0);
    const float at = fronts ? enters : speed;
    if (cc.per_joule > 0.0 && at >= cc.min_speed_m_per_s && (!fronts || enters > 0.0)) {
      precise float m1 = cc.per_joule * (fronts ? lost : dissipation);
      precise float made = m1 * dt;
      precise float q2 = q + made;
      q = q2;
    }
    if (cc.decay_s > 0.0) {
      precise float age = div_op(dt, cc.decay_s);
      precise float kept = q * exp_op(-age);
      q = kept;
    }
    out[plane + i] = q;
  }
  out[(k_first_carried + k_carried) * cells + i] = dissipation;
}

// ---- the step ---------------------------------------------------------------------------------

[shader("compute")]
[numthreads(16, 16, 1)]
#ifdef WATER_WET_GROUPS
// The dispatch is over mark_main's list: the workgroup and its cells are the list's, so `id` is made
// here and no dispatch thread's id is asked for.
void update_main(uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
  const uint local = lid.y * k_group_side + lid.x;
  const uint group = wet_words()[3u * group_total() + gid.x];
  const uint3 id = uint3((group % g_step.groups_x) * k_group_side + lid.x,
                         (group / g_step.groups_x) * k_group_side + lid.y, 0u);
  if (local == 0u) s_wet = 0u;
#else
void update_main(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 lid : SV_GroupThreadID) {
  const uint local = lid.y * k_group_side + lid.x;
  const uint group = gid.y * g_step.groups_x + gid.x;
#endif
  const uint nx = g_step.nx;
  const uint ny = g_step.ny;
  float2 speeds = float2(0.0, 0.0);
  float cell_source = 0.0;
  float4 cell_open = float4(0.0, 0.0, 0.0, 0.0);  // net out through each edge (W228)
  float cell_roundoff = 0.0;
  if (id.x < nx && id.y < ny) {
    const uint x = id.x;
    const uint y = id.y;
    const uint cells = nx * ny;
    const uint i = y * nx + x;
    const float g = g_step.gravity;
    const float dt = ((WaterLedger*)g_step.ledger)[0].dt;
    const uint flags = g_step.flags;
    float* state = (float*)g_step.state_in;
    float* out = (float*)g_step.state_out;
    if (!(dt > 0.0)) {
      // A step of no length (an advance's time has run out): the state as it is, to the bit.
      const float h0 = state[i];
      const float hu0 = state[cells + i];
      const float hv0 = state[2u * cells + i];
      out[i] = h0;
      out[cells + i] = hu0;
      out[2u * cells + i] = hv0;
      out[3u * cells + i] = state[3u * cells + i];
      if (k_carried != 0u) {
        // The quantities and the last step's dissipation with it.
        for (uint k = 0u; k <= k_carried; ++k)
          out[(k_first_carried + k) * cells + i] = state[(k_first_carried + k) * cells + i];
      }
      speeds = cell_speeds(h0, hu0, hv0);
    } else {
    const Cell c = load_cell(i);
    // The four faces, each the reference's: an edge face is the cell against its own ghost (a wall
    // mirrors the normal velocity, an open edge copies it).
    Face fw, fe, fs, fn;
    if ((flags & k_flag_stored_faces) != 0u) {
      fw = load_face(g_step.faces_x, y * (nx + 1u) + x);
      fe = load_face(g_step.faces_x, y * (nx + 1u) + x + 1u);
      fs = load_face(g_step.faces_y, y * nx + x);
      fn = load_face(g_step.faces_y, (y + 1u) * nx + x);
    } else {
    if (x == 0u) {
      fw = edge_face(g, 0u, y, c, c.u, c.v);
    } else {
      const Cell w = load_cell(i - 1u);
      fw = face(g, w.h, w.z, w.u, w.v, c.h, c.z, c.u, c.v);
    }
    if (x + 1u == nx) {
      fe = edge_face(g, 1u, y, c, c.u, c.v);
    } else {
      const Cell e = load_cell(i + 1u);
      fe = face(g, c.h, c.z, c.u, c.v, e.h, e.z, e.u, e.v);
    }
    if (y == 0u) {
      fs = edge_face(g, 2u, x, c, c.v, c.u);
    } else {
      const Cell s = load_cell(i - nx);
      fs = face(g, s.h, s.z, s.v, s.u, c.h, c.z, c.v, c.u);
    }
    if (y + 1u == ny) {
      fn = edge_face(g, 3u, x, c, c.v, c.u);
    } else {
      const Cell n = load_cell(i + nx);
      fn = face(g, c.h, c.z, c.v, c.u, n.h, n.z, n.v, n.u);
    }
    }
    const float area = g_step.cell_m * g_step.cell_m;
    precise float lam = div_op(dt, g_step.cell_m);
    precise float edge_volume = dt * g_step.cell_m;
    // Each edge's own sum, every edge but a wall: a corner cell on two such edges gives each its
    // own face's volume.
    if (x == 0u && cell_kind(0u, y) != k_edge_closed) {
      precise float o = fw.h * edge_volume;
      precise float r = cell_open.x - o;
      cell_open.x = r;
    }
    if (x + 1u == nx && cell_kind(1u, y) != k_edge_closed) {
      precise float o = fe.h * edge_volume;
      precise float r = cell_open.y + o;
      cell_open.y = r;
    }
    if (y == 0u && cell_kind(2u, x) != k_edge_closed) {
      precise float o = fs.h * edge_volume;
      precise float r = cell_open.z - o;
      cell_open.z = r;
    }
    if (y + 1u == ny && cell_kind(3u, x) != k_edge_closed) {
      precise float o = fn.h * edge_volume;
      precise float r = cell_open.w + o;
      cell_open.w = r;
    }
    // U' = U - dt/dx ((F_e - F_w) + (F_n - F_s)), the reference's update_rows.
    precise float dh1 = fe.h - fw.h;
    precise float dh2 = fn.h - fs.h;
    precise float dh = dh1 + dh2;
    precise float lh = lam * dh;
    precise float h = c.h - lh;
    precise float du1 = fe.nl - fw.nr;
    precise float du2 = fn.t - fs.t;
    precise float du = du1 + du2;
    precise float lu = lam * du;
    precise float hu = state[cells + i] - lu;
    precise float dv1 = fe.t - fw.t;
    precise float dv2 = fn.nl - fs.nr;
    precise float dv = dv1 + dv2;
    precise float lv = lam * dv;
    precise float hv = state[2u * cells + i] - lv;
    // The energy the transport lost and whether it raised the surface as a breaking wave does, taken
    // where the reference takes them: before the clamp and before any source adds water.
    float loss = 0.0;
    bool breaks = false;
    if (k_carried != 0u) {
      loss = scheme_loss(g, dt, c, h, hu, hv, fw, fe, fs, fn);
      breaks = surface_breaks(g, c.h, h, dt);
    }
    // What rounding leaves below zero is clamped and counted (water_state.md, "The step's length").
    if (h < 0.0) {
      precise float lost = h * area;
      precise float r = cell_roundoff - lost;
      cell_roundoff = r;
      h = 0.0;
    }
    float residual = 0.0;
    if ((flags & k_flag_compensate) != 0u) residual = state[3u * cells + i];
    if ((flags & k_flag_source) != 0u && (flags & k_flag_compensate) != 0u) {
      // The same source with its remainder: the target is what this step owes plus what earlier
      // steps' rounding left out; what reaches the depth is h' - h, exact by Sterbenz's lemma while
      // the step is small against the depth, and the rest is kept for the next step.
      precise float owed = ((float*)g_step.source)[i] * dt;
      precise float scaled = owed * g_step.source_scale;
      precise float target = scaled + residual;
      precise float h2 = h;
      if (target >= 0.0) {
        precise float t2 = h + target;
        h2 = t2;
      } else {
        precise float want = -target;
        precise float taken = want < h ? want : h;
        precise float t2 = h - taken;
        h2 = t2;
      }
      precise float applied = h2 - h;
      precise float left = target - applied;
      // A dry cell owes nothing more: a sink with no water to take keeps no debt.
      residual = (h2 == 0.0 && target < 0.0) ? 0.0 : left;
      precise float v = applied * area;
      precise float r = cell_source + v;
      cell_source = r;
      h = h2;
    } else if ((flags & k_flag_source) != 0u) {
      precise float owed = ((float*)g_step.source)[i] * dt;
      precise float added = owed * g_step.source_scale;
      if (added >= 0.0) {
        precise float h2 = h + added;
        h = h2;
        precise float v = added * area;
        precise float r = cell_source + v;
        cell_source = r;
      } else {
        precise float want = -added;
        precise float taken = want < h ? want : h;
        precise float h2 = h - taken;
        h = h2;
        precise float v = taken * area;
        precise float r = cell_source - v;
        cell_source = r;
      }
    }
    if ((flags & k_flag_feet) != 0u) {
      // What falls land here: their water after the pool's own source and apart from it, then its
      // momentum, before the ground takes any: the reference's order (update_rows,
      // Inputs::landing_m_per_s; water_state.md, "The foot's momentum").
      float* feet = (float*)g_step.source;
      precise float fallen = feet[cells + i] * dt;
      precise float h2 = h + fallen;
      h = h2;
      precise float v = fallen * area;
      precise float r = cell_source + v;
      cell_source = r;
      precise float px = feet[2u * cells + i] * dt;
      precise float py = feet[3u * cells + i] * dt;
      precise float hu2 = hu + px;
      precise float hv2 = hv + py;
      hu = hu2;
      hv = hv2;
    }
    if (h >= g_step.dry_depth_m) {
      if ((flags & k_flag_manning) != 0u) {
        // (hu)' = (hu)* / (1 + dt g n^2 |u*| / h^(4/3)), the reference's form and order.
        const float nn = ((float*)g_step.manning)[i];
        precise float u = div_op(hu, h);
        precise float v = div_op(hv, h);
        precise float uu = u * u;
        precise float vv = v * v;
        precise float s2 = uu + vv;
        precise float sp = sqrt_op(s2);
        precise float cb = cbrt_op(h);
        precise float k1 = g * nn;
        precise float k2 = k1 * nn;
        precise float k3 = k2 * sp;
        precise float k4 = h * cb;
        precise float k = div_op(k3, k4);
        precise float dk = dt * k;
        precise float denom = 1.0 + dk;
        precise float hu2 = div_op(hu, denom);
        precise float hv2 = div_op(hv, denom);
        hu = hu2;
        hv = hv2;
      }
    } else {
      hu = 0.0;
      hv = 0.0;
    }
    out[i] = h;
    out[cells + i] = hu;
    out[2u * cells + i] = hv;
    if ((flags & k_flag_compensate) != 0u) out[3u * cells + i] = residual;
    if (k_carried != 0u)
      write_carried(x, y, dt, lam, loss, breaks, h, hu, hv, fw, fe, fs, fn);
    speeds = cell_speeds(h, hu, hv);
    }
  }
  write_partial(local, group, speeds, cell_source, cell_open, cell_roundoff);
#ifdef WATER_WET_GROUPS
  uint bits = 0u;
  if (id.x < nx && id.y < ny) bits = cell_bits((float*)g_step.state_out, id.x, id.y, speeds);
  store_occupancy(local, group, 1u - copy_in(), bits);
#endif
}
