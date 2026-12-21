// A fall's ring on the card (roadmap W255; docs/subsystems/water_live.md, "The ring on the card").
//
// water_state::FallLink's volumes and momenta, in single precision, beside the step: each entry a
// tick's water on its way down. The windows they land over are the host's (FallWindows), which
// knows every tick's length without a read-back, so a pass is told which entries land whole, which
// two at most are split and by what share. Nothing here depends on which end sleeps but two flags:
// where the lip's sum is read from, and whether what lands goes to the cells or to a count.
//
// Each entry is one thread: a ring's landing is a few entries and a foot a few dozen cells, and a
// sum taken by one thread has one order. The host puts the falls' passes in ascending id, so a cell
// under two falls adds them in one order as well (src/device_fall.cpp).
//
//   fall_mark     the upper grid's ledger as it stands: what crosses the lip after this is a tick's
//   fall_release  what lands this tick, into the lower grid's planes or the sleeping foot's count
//   fall_push     what the lip let out this tick, or a volume the host gives, into the ring
//   fall_drop     the ring emptied and counted (a save, or a link that rests)
//   fall_clear    the foot's cells back to zero once the lower grid has stepped
//
// Compiled with `-fp-mode precise` as water_step.slang is: the split below is exact only when no
// multiply and add is fused.

struct WaterFallParams {
  uint64_t ring;    // one FallRecord, then a float2 {m^3, m^4/s} an entry
  uint64_t ledger;  // the upper grid's WaterLedger, as floats
  uint64_t source;  // the lower grid's source buffer: its own plane, then the feet's three
  uint64_t cells;   // the foot's cells, a uint each
  uint side;        // the lip's edge, k_edge_count's order
  uint foot_cells;
  uint pool_cells;  // the lower grid's nx * ny
  uint capacity;
  uint first;  // the oldest entry; `whole` entries from it land, then `split` in part
  uint whole;
  uint split;
  uint slot;  // where this tick's push goes
  float share0;
  float share1;
  float per_cell;  // 1 / (the foot's area * the tick)
  float per_lip;   // 1 / (the lip's width * the time the volume left over)
  float gravity;
  float direction_x;
  float direction_y;
  float given_m3;
  uint flags;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<WaterFallParams> g_fall;

static const uint k_fall_given = 1u;   // the push is given_m3, not the ledger's
static const uint k_fall_asleep = 2u;  // the foot sleeps: what lands is counted
static const uint k_fall_merge = 4u;   // the ring is full: the push joins the slot's entry
static const uint k_fall_fill = 8u;    // the push is the woken ring's first water

// Mirrored by water_live::FallRecord. Each sum a pair, hi + lo, as the ledger's.
struct FallRecord {
  float in_hi;
  float in_lo;
  float out_hi;
  float out_lo;
  float filled_hi;
  float filled_lo;
  float dropped_hi;
  float dropped_lo;
  float backflow_hi;
  float backflow_lo;
  float asleep_hi;
  float asleep_lo;
  float roundoff_hi;
  float roundoff_lo;
  float seen_hi;  // the upper ledger's pair for the lip when last read
  float seen_lo;
  float landed_m3;  // this tick's landing, and its momentum
  float landed_m4_per_s;
  float lip_m3;  // this tick's push
  uint pushes;
};
static const uint k_record_bytes = 80u;

// WaterLedger's words: the edges' pairs (water_step.slang; water_live.h's static_asserts).
static const uint k_ledger_open_hi = 6u;
static const uint k_ledger_open_lo = 10u;

float2* ring_entries() { return (float2*)(g_fall.ring + k_record_bytes); }

// ---- water_step.slang's own arithmetic, repeated: pair_add, rcp_fixed and cbrt_fixed ------------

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

// The part of `held` that lands: held - (held - estimate), which with what stays adds up to `held`
// exactly (fall_link.cpp, `split`).
float landed_part(float held, float share, out float rest) {
  precise float estimate = held * share;
  estimate = min(max(estimate, 0.0), held);
  precise float stays = held - estimate;
  precise float lands = held - stays;
  rest = stays;
  return lands;
}

// The momentum of `volume` leaving the brink at (g q)^(1/3) / 0.715, q its discharge a metre
// (live-falls-grounding.md, Rouse's brink depth; water_state::brink_speed_m_per_s).
float brink_momentum(float volume) {
  precise float q = volume * g_fall.per_lip;
  precise float cubed = g_fall.gravity * q;
  if (!(asuint(cubed) >= 0x00800000u && cubed > 0.0)) return 0.0;
  precise float speed = cbrt_fixed(cubed) * (1.0 / 0.715);
  precise float m = volume * speed;
  return m;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_mark() {
  FallRecord* record = (FallRecord*)g_fall.ring;
  float* ledger = (float*)g_fall.ledger;
  record[0].seen_hi = ledger[k_ledger_open_hi + g_fall.side];
  record[0].seen_lo = ledger[k_ledger_open_lo + g_fall.side];
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_release() {
  FallRecord* record = (FallRecord*)g_fall.ring;
  float2* ring = ring_entries();
  FallRecord r = record[0];
  float total = 0.0;
  float lost = 0.0;
  float momentum = 0.0;
  for (uint k = 0u; k < g_fall.whole; ++k) {
    const uint at = (g_fall.first + k) % g_fall.capacity;
    const float2 entry = ring[at];
    pair_add(total, lost, entry.x);
    precise float m = momentum + entry.y;
    momentum = m;
    ring[at] = float2(0.0, 0.0);
  }
  for (uint s = 0u; s < g_fall.split; ++s) {
    const uint at = (g_fall.first + g_fall.whole + s) % g_fall.capacity;
    const float share = s == 0u ? g_fall.share0 : g_fall.share1;
    const float2 entry = ring[at];
    float water_left = 0.0;
    float carried_left = 0.0;
    const float water = landed_part(entry.x, share, water_left);
    const float carried = landed_part(entry.y, share, carried_left);
    pair_add(total, lost, water);
    precise float m = momentum + carried;
    momentum = m;
    ring[at] = float2(water_left, carried_left);
  }
  r.landed_m3 = total;
  r.landed_m4_per_s = momentum;
  pair_add(r.out_hi, r.out_lo, total);
  pair_add(r.roundoff_hi, r.roundoff_lo, lost);
  if ((g_fall.flags & k_fall_asleep) != 0u) {
    pair_add(r.asleep_hi, r.asleep_lo, total);
  } else {
    float* source = (float*)g_fall.source;
    uint* cells = (uint*)g_fall.cells;
    precise float rate = total * g_fall.per_cell;
    precise float push = momentum * g_fall.per_cell;
    precise float push_x = push * g_fall.direction_x;
    precise float push_y = push * g_fall.direction_y;
    for (uint k = 0u; k < g_fall.foot_cells; ++k) {
      const uint cell = cells[k];
      const uint water_at = g_fall.pool_cells + cell;
      const uint x_at = 2u * g_fall.pool_cells + cell;
      const uint y_at = 3u * g_fall.pool_cells + cell;
      precise float w = source[water_at] + rate;
      precise float x = source[x_at] + push_x;
      precise float y = source[y_at] + push_y;
      source[water_at] = w;
      source[x_at] = x;
      source[y_at] = y;
    }
  }
  record[0] = r;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_push() {
  FallRecord* record = (FallRecord*)g_fall.ring;
  float2* ring = ring_entries();
  FallRecord r = record[0];
  float lip = g_fall.given_m3;
  if ((g_fall.flags & k_fall_given) == 0u) {
    // What crossed the lip's edge since it was last read: the difference of the ledger's pairs, its
    // two halves apart, so a long run's sum costs a tick none of its bits.
    float* ledger = (float*)g_fall.ledger;
    const float hi = ledger[k_ledger_open_hi + g_fall.side];
    const float lo = ledger[k_ledger_open_lo + g_fall.side];
    precise float dh = hi - r.seen_hi;
    precise float dl = lo - r.seen_lo;
    precise float d = dh + dl;
    lip = d;
    r.seen_hi = hi;
    r.seen_lo = lo;
  }
  r.lip_m3 = lip;
  if (lip < 0.0) {
    // Water back over the lip is the upper grid's: counted, never sent down.
    pair_add(r.backflow_hi, r.backflow_lo, -lip);
    lip = 0.0;
  }
  if ((g_fall.flags & k_fall_fill) != 0u)
    pair_add(r.filled_hi, r.filled_lo, lip);
  else
    pair_add(r.in_hi, r.in_lo, lip);
  const float carried = brink_momentum(lip);
  if ((g_fall.flags & k_fall_merge) != 0u) {
    float sum = ring[g_fall.slot].x;
    float lost = 0.0;
    pair_add(sum, lost, lip);
    precise float m = ring[g_fall.slot].y + carried;
    ring[g_fall.slot] = float2(sum, m);
    pair_add(r.roundoff_hi, r.roundoff_lo, lost);
  } else {
    ring[g_fall.slot] = float2(lip, carried);
  }
  r.pushes = r.pushes + 1u;
  record[0] = r;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_drop() {
  FallRecord* record = (FallRecord*)g_fall.ring;
  float2* ring = ring_entries();
  FallRecord r = record[0];
  for (uint k = 0u; k < g_fall.capacity; ++k) {
    pair_add(r.dropped_hi, r.dropped_lo, ring[k].x);
    ring[k] = float2(0.0, 0.0);
  }
  record[0] = r;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void fall_clear() {
  float* source = (float*)g_fall.source;
  uint* cells = (uint*)g_fall.cells;
  for (uint k = 0u; k < g_fall.foot_cells; ++k) {
    source[g_fall.pool_cells + cells[k]] = 0.0;
    source[2u * g_fall.pool_cells + cells[k]] = 0.0;
    source[3u * g_fall.pool_cells + cells[k]] = 0.0;
  }
}
