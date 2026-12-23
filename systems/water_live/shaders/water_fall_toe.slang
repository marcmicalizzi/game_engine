// The toe's branch of a fall's foot on the card (roadmap W377; docs/subsystems/water_state.md, "The
// toe's branch"): water_state::add_foot_toe in single precision, for a foot that has just been
// landed on. Recorded behind fall_release (shaders/water_fall.slang), and only for a fall whose toe
// is not the jet's alone: a fall at the default makes neither this module nor its pass.
//
// One thread, as the ring's entries are: a foot is a few dozen cells, and a cell under two falls
// adds them in the order the host records them. Fixed arithmetic alone, so the push is the same
// bits on every device whatever the step's own operations are.
//
// Compiled with `-fp-mode precise` as water_step.slang is.

struct WaterFallToeParams {
  uint64_t ring;    // the fall's FallRecord (water_fall.slang), whose last landing is read
  uint64_t source;  // the lower grid's source buffer: its own plane, then the feet's three
  uint64_t cells;   // the foot's cells, then as many again: the cell behind each
  uint64_t state;   // the lower grid's state as the tick finds it, its first plane the depth
  uint64_t bed;     // the lower grid's bed
  uint foot_cells;
  uint pool_cells;  // the lower grid's nx * ny
  uint toe;         // water_state::FootToe: 1 Rand's toe, 2 his water behind the nappe
  uint pad;
  float gravity;
  float wall_m;       // the lip's bed over the foot's
  float per_drop;     // 1 / (g wall^3): q^2 times it is the drop number
  float per_lip;      // 1 / (tick * width): a landing's volume times it is q
  float per_cell;     // width / (foot cells * cell^2): a metre's force to a cell's rate
  float direction_x;  // the jet's way in the lower grid, a unit vector
  float direction_y;
  float spare;
};
[[vk::push_constant]] ConstantBuffer<WaterFallToeParams> g_toe;

// FallRecord::landed_m3's word (device_fall.cpp's static_assert).
static const uint k_record_landed = 16u;

// Rand's fits and Rouse's brink, fall_link.cpp's own constants.
static const float k_rand_toe = 0.54;
static const float k_rand_toe_power = 0.425;
static const float k_rand_pool_power = 0.22;
static const float k_brink_over_critical = 0.715;

// ---- water_step.slang's own arithmetic, repeated: rcp_fixed, rsqrt_fixed and cbrt_fixed ---------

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

// A normal number over zero: what the operations above are written for.
bool normal_positive(float x) {
  const uint bits = asuint(x);
  return x > 0.0 && bits >= 0x00800000u && bits < 0x7e800000u;
}

// x^p for a normal x > 0 and a p in (0, 1). log2 x = e + ln m / ln 2 with m in [0.707, 1.414):
// ln m = 2 (t + t^3/3 + t^5/5 + t^7/7 + t^9/9), t = (m - 1) / (m + 1) under 0.172, whose next term
// is 7e-10. Then 2^y = 2^n e^r with |r| under 0.347, the series to r^7 as water_step.slang's exp_op
// has it. A drop number of 1e-5 has |log2| 16.6, whose rounding is 1e-6, and the answer's relative
// error p ln 2 of that: under 1e-6.
float pow_fixed(float x, float p) {
  uint bits = asuint(x);
  int e = int(bits >> 23u) - 127;
  uint fraction = bits & 0x007fffffu;
  // Past the root of two the mantissa is halved, so t is small on both sides of one.
  if (fraction >= 0x003504f3u) {
    e += 1;
    fraction |= 0x3f000000u;
  } else {
    fraction |= 0x3f800000u;
  }
  precise float m = asfloat(fraction);
  precise float over = m - 1.0;
  precise float under = m + 1.0;
  precise float t = over * rcp_fixed(under);
  precise float tt = t * t;
  precise float s = 0.111111112;
  s = 0.142857149 + tt * s;
  s = 0.200000003 + tt * s;
  s = 0.333333343 + tt * s;
  s = 1.0 + tt * s;
  precise float twice = t + t;
  precise float ln_m = twice * s;
  precise float log2_m = ln_m * 1.44269504;
  precise float l = float(e) + log2_m;
  precise float y = p * l;
  precise float shifted = y + 0.5;
  const float n = floor(shifted);
  if (n < -126.0) return 0.0;
  precise float f = y - n;
  precise float r = f * 0.693147182;
  precise float c = 1.98412701e-4;
  c = 1.38888892e-3 + r * c;
  c = 8.33333377e-3 + r * c;
  c = 4.16666679e-2 + r * c;
  c = 0.166666672 + r * c;
  c = 0.5 + r * c;
  c = 1.0 + r * c;
  c = 1.0 + r * c;
  precise float answer = c * asfloat(uint(int(n) + 127) << 23u);
  return answer;
}

// water_state::wall_push_m3_per_s2.
float wall_push(float q) {
  if (!normal_positive(q)) return 0.0;
  precise float cubed = g_toe.gravity * q;
  precise float qq = q * q;
  precise float number = qq * g_toe.per_drop;
  if (!normal_positive(cubed) || !normal_positive(number)) return 0.0;
  const float critical = cbrt_fixed(cubed);
  precise float brink = critical * (1.0 / k_brink_over_critical);
  precise float jet = q * brink;
  precise float half_g = 0.5 * g_toe.gravity;
  precise float push = 0.0;
  if (g_toe.toe == 1u) {
    precise float y = k_rand_toe * g_toe.wall_m;
    y = y * pow_fixed(number, k_rand_toe_power);
    if (!normal_positive(y)) return 0.0;
    precise float carried = qq * rcp_fixed(y);
    precise float a = half_g * y;
    precise float pressure = a * y;
    precise float force = carried + pressure;
    push = force - jet;
  } else {
    precise float y = g_toe.wall_m * pow_fixed(number, k_rand_pool_power);
    precise float a = half_g * y;
    push = a * y;
  }
  // No faster than the fall's whole energy, sqrt(2 g H + 3 v_c^2).
  precise float vv = critical * critical;
  precise float fall = 4.0 * half_g;
  precise float head = fall * g_toe.wall_m;
  precise float section = 3.0 * vv;
  precise float speed2 = head + section;
  precise float speed = speed2 * rsqrt_fixed(speed2);
  precise float whole = q * speed;
  precise float most = whole - jet;
  push = min(push, most);
  return max(push, 0.0);
}

// water_state::foot_behind_m.
float behind(float bed_at, float depth_at, float bed_back, float depth_back) {
  precise float surface = bed_at + depth_at;
  if (bed_back >= surface) return depth_at;
  precise float rise = bed_back - bed_at;
  precise float over = depth_back + rise;
  return max(over, 0.0);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_toe() {
  float* record = (float*)g_toe.ring;
  float* source = (float*)g_toe.source;
  uint* cells = (uint*)g_toe.cells;
  float* depth = (float*)g_toe.state;
  float* bed = (float*)g_toe.bed;
  precise float q = record[k_record_landed] * g_toe.per_lip;
  const float push = wall_push(q);
  if (!(push > 0.0)) return;
  precise float half_g = 0.5 * g_toe.gravity;
  for (uint k = 0u; k < g_toe.foot_cells; ++k) {
    const uint at = cells[k];
    const uint back = cells[g_toe.foot_cells + k];
    const float h = behind(bed[at], depth[at], bed[back], depth[back]);
    precise float a = half_g * h;
    precise float held = a * h;
    precise float owed = push - held;
    if (!(owed > 0.0)) continue;  // the step holds the whole push: the jet's momentum alone
    precise float rate = owed * g_toe.per_cell;
    precise float rate_x = rate * g_toe.direction_x;
    precise float rate_y = rate * g_toe.direction_y;
    const uint x_at = 2u * g_toe.pool_cells + at;
    const uint y_at = 3u * g_toe.pool_cells + at;
    precise float x = source[x_at] + rate_x;
    precise float y = source[y_at] + rate_y;
    source[x_at] = x;
    source[y_at] = y;
  }
}
