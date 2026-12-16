// A fixture's photometric web (photometric.h; roadmap R389; docs/subsystems/assets.md,
// "Photometric webs"). No maker's file: every file here is written by the case from the formats'
// published layouts (the experiment page, "What was read"), with tables whose answers are known —
// a symmetric file against the same table written whole, a flux in closed form, a texel at a node.

#include <domain/assets/photometric.h>
#include <domain/geometry/cluster.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::assets;

namespace {

constexpr f64 k_pi_d = 3.14159265358979323846;

// A double as its shortest round-trip text: `from_chars` reads back the very same double.
std::string num(f64 v) {
  char buffer[64];
  const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), v);
  return std::string(buffer, r.ptr);
}

std::string joined(const std::vector<f64>& values) {
  std::string s;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) s += ' ';
    s += num(values[i]);
  }
  return s;
}

struct Lm63 {
  std::vector<f64> gammas;
  std::vector<f64> horizontals;
  std::vector<f64> values;  // a horizontal plane at a time, γ ascending
  f64 lumens = -1.0;
  f64 multiplier = 1.0;
  f64 ballast = 1.0;
  std::string tilt = "NONE";
  f64 type = 1.0;
};

// LM-63-2002's layout as the experiment page read it: the version line, a keyword, TILT, the lamp
// line, the ballast line, the angles and the values.
std::string lm63_text(const Lm63& f) {
  std::string s = "IESNA:LM-63-2002\n[TEST] synthetic, written by the case\n[MANUFAC] none\n";
  s += "TILT=" + f.tilt + "\n";
  s += "1 " + num(f.lumens) + " " + num(f.multiplier) + " " + std::to_string(f.gammas.size()) +
       " " + std::to_string(f.horizontals.size()) + " " + num(f.type) + " 2 0.5 0.4 0.1\n";
  s += num(f.ballast) + " 1 100\n";
  s += joined(f.gammas) + "\n" + joined(f.horizontals) + "\n";
  const size_t ng = f.gammas.size();
  for (size_t p = 0; p < f.horizontals.size(); ++p) {
    std::vector<f64> plane(f.values.begin() + static_cast<std::ptrdiff_t>(p * ng),
                           f.values.begin() + static_cast<std::ptrdiff_t>((p + 1) * ng));
    s += joined(plane) + "\n";
  }
  return s;
}

struct Ldt {
  u32 isym = 0;
  std::vector<f64> c_angles;  // all Mc of them
  std::vector<f64> gammas;
  std::vector<f64> values;  // the stored planes, Mc1 to Mc2, a plane at a time
  f64 lamps = 1.0;
  f64 flux = 1000.0;
  f64 conversion = 1.0;
  // Lamp sets past the first, each two lamps of another type at 7,777.5 lm and 25 W: a flux the
  // web must not take, and a type that is not a number, so a reader taking the sets set after set
  // reads the second set's count as the first's type and then that type as its flux, and fails.
  u32 extra_sets = 0;
};

// EULUMDAT's thirty fields, one a line, as the experiment page read them; the lamp sets field by
// field (26a to 26f, every set's count, then every set's type, and so on).
std::string ldt_text(const Ldt& f) {
  std::string s;
  const auto line = [&](const std::string& v) { s += v + "\n"; };
  line("synthetic, written by the case");
  line("1");
  line(std::to_string(f.isym));
  line(std::to_string(f.c_angles.size()));
  line(f.c_angles.size() > 1 ? num(f.c_angles[1] - f.c_angles[0]) : "0");
  line(std::to_string(f.gammas.size()));
  line(f.gammas.size() > 1 ? num(f.gammas[1] - f.gammas[0]) : "0");
  for (const char* text : {"report", "luminaire", "number", "file", "date"})
    line(text);
  for (const char* mm : {"600", "300", "100", "500", "250", "0", "0", "0", "0"})
    line(mm);
  line("100");  // downward flux fraction
  line("80");   // light output ratio
  line(num(f.conversion));
  line("0");                                // tilt
  line(std::to_string(1u + f.extra_sets));  // 26, the number of lamp sets
  const auto field = [&](const std::string& first, const char* extra) {
    line(first);
    for (u32 k = 0; k < f.extra_sets; ++k)
      line(extra);
  };
  field(num(f.lamps), "2");      // 26a
  field("LED", "LED B");         // 26b
  field(num(f.flux), "7777.5");  // 26c
  field("4000K", "3000K");       // 26d
  field("80", "90");             // 26e
  field("40", "25");             // 26f
  for (int i = 0; i < 10; ++i)
    line("0.5");
  for (const f64 c : f.c_angles)
    line(num(c));
  for (const f64 g : f.gammas)
    line(num(g));
  for (const f64 v : f.values)
    line(num(v));
  return s;
}

PhotometricWeb parse_ok(const std::string& text, bool lm63) {
  PhotometricWeb web;
  std::string error;
  const bool ok = lm63 ? parse_lm63(text, web, &error) : parse_eulumdat(text, web, &error);
  REQUIRE_MESSAGE(ok, error);
  return web;
}

std::vector<f64> gammas_0_to(f64 last, f64 step) {
  std::vector<f64> g;
  for (f64 v = 0.0; v <= last; v += step)
    g.push_back(v);
  return g;
}

// Every probe a whole-table web and a symmetric one must agree on, to the bit: on the nodes, half
// way between them, and at angles round the circle outside [0, 360); and, with `images`, their
// images (an EULUMDAT web of `Isym` 3 has none: photometric.h, "The web's image").
void same_web(const PhotometricWeb& a, const PhotometricWeb& b, bool images = true) {
  REQUIRE(a.c_deg.size() == b.c_deg.size());
  for (u32 p = 0; p < a.c_deg.size(); ++p)
    CHECK(a.c_deg[p] == b.c_deg[p]);
  u32 probes = 0;
  for (f64 g = 0.0; g <= 180.0; g += 2.5) {
    for (f64 c = -45.0; c <= 400.0; c += 7.5) {
      const f64 x = web_candela(a, g, c);
      const f64 y = web_candela(b, g, c);
      if (x != y) MESSAGE("at gamma " << g << ", C " << c << ": " << x << " against " << y);
      CHECK(x == y);
      ++probes;
    }
  }
  CHECK(probes > 3000);
  if (!images) return;
  WebImage ia, ib;
  REQUIRE(resample_web(a, ia));
  REQUIRE(resample_web(b, ib));
  CHECK(ia.peak_cd == ib.peak_cd);
  const bool same_halves = ia.halves == ib.halves;
  CHECK(same_halves);
}

// A stored table with a value of its own at every (γ, plane), so that a plane read from the wrong
// index shows: 10 + the γ's index + a quarter of C (every C a multiple of 15, every value exact).
f64 stored_value(u32 g, f64 c) { return 10.0 + static_cast<f64>(g) + 0.25 * c; }

// Where a symmetry's indicator takes an angle of the whole circle back into the planes it stores
// (the formats' definitions of the symmetries; Isym 3's stored run is C270 through C0 to C90).
f64 reduce(u32 isym, f64 c) {
  switch (isym) {
    case 1: return 0.0;
    case 2: return c <= 180.0 ? c : 360.0 - c;
    case 3: {
      if (c > 90.0 && c < 270.0) {
        const f64 m = 180.0 - c;  // in (-90, 90)
        return m < 0.0 ? m + 360.0 : m;
      }
      return c;
    }
    case 4: {
      const f64 h = c <= 180.0 ? c : 360.0 - c;
      return h <= 90.0 ? h : 180.0 - h;
    }
    default: return c;
  }
}

}  // namespace

TEST_CASE("photometric: each EULUMDAT symmetry unfolds to the table written whole") {
  const std::vector<f64> gammas = gammas_0_to(180.0, 15.0);
  const u32 ng = static_cast<u32>(gammas.size());
  std::vector<f64> c_angles;
  for (f64 c = 0.0; c < 360.0; c += 15.0)
    c_angles.push_back(c);  // Mc = 24
  const u32 mc = static_cast<u32>(c_angles.size());
  for (const u32 isym : {1u, 2u, 3u, 4u}) {
    CAPTURE(isym);
    // The whole table (Isym 0): every plane's values its stored plane's.
    Ldt whole;
    whole.isym = 0;
    whole.c_angles = c_angles;
    whole.gammas = gammas;
    for (const f64 c : c_angles) {
      for (u32 g = 0; g < ng; ++g)
        whole.values.push_back(stored_value(g, reduce(isym, c)));
    }
    // The symmetric file: the planes Mc1 to Mc2 its indicator stores, wrapping past Mc.
    Ldt part = whole;
    part.isym = isym;
    part.values.clear();
    u32 mc1 = 1, mc2 = mc;
    if (isym == 1) mc2 = 1;
    if (isym == 2) mc2 = mc / 2 + 1;
    if (isym == 3) {
      mc1 = 3 * mc / 4 + 1;
      mc2 = mc1 + mc / 2;
    }
    if (isym == 4) mc2 = mc / 4 + 1;
    for (u32 k = mc1; k <= mc2; ++k) {
      const f64 c = c_angles[(k - 1) % mc];
      for (u32 g = 0; g < ng; ++g)
        part.values.push_back(stored_value(g, reduce(isym, c)));
    }
    PhotometricWeb a = parse_ok(ldt_text(whole), false);
    const PhotometricWeb b = parse_ok(ldt_text(part), false);
    CHECK(b.eulumdat_isym == isym);
    // Written whole, the table is still that symmetry's, and its image is read as that one's is.
    a.eulumdat_isym = isym;
    if (isym == 3) {
      // The quarter turn's sign would turn this luminaire's front to its back: refused by name.
      WebImage none;
      std::string why;
      CHECK_FALSE(resample_web(b, none, &why));
      CHECK(why.find("Isym 3") != std::string::npos);
    }
    if (isym == 1) {
      // An axial web is one plane; the whole table's planes are all that plane.
      REQUIRE(b.c_deg.size() == 1);
      for (f64 g = 0.0; g <= 180.0; g += 2.5) {
        for (f64 c = 0.0; c < 360.0; c += 7.5)
          CHECK(web_candela(a, g, c) == web_candela(b, g, 0.0));
      }
    } else {
      same_web(a, b, isym != 3);
    }
  }
}

// **Two lamp sets**, laid out field by field: the web is the one-set file's, scaled by the first
// set's flux and not the second's (7,777.5 lm), and its absolute flag the first set's count's.
TEST_CASE("photometric: an EULUMDAT file of two lamp sets reads its sets field by field") {
  Ldt one;
  one.isym = 1;
  one.c_angles = {0.0};
  one.gammas = gammas_0_to(180.0, 10.0);
  one.values.assign(one.gammas.size(), 100.0);
  one.flux = 2000.0;
  Ldt two = one;
  two.extra_sets = 1;
  const PhotometricWeb a = parse_ok(ldt_text(one), false);
  const PhotometricWeb b = parse_ok(ldt_text(two), false);
  CHECK(web_candela(b, 37.0, 0.0) == web_candela(a, 37.0, 0.0));
  CHECK(web_candela(b, 37.0, 0.0) == doctest::Approx(200.0).epsilon(1e-15));
  CHECK(web_flux_lm(b) == web_flux_lm(a));
  CHECK_FALSE(b.absolute);
  // Three sets, the first absolute: still the first set's.
  Ldt three = two;
  three.extra_sets = 2;
  three.lamps = -1.0;
  const PhotometricWeb c = parse_ok(ldt_text(three), false);
  CHECK(c.absolute);
  CHECK(web_candela(c, 37.0, 0.0) == web_candela(a, 37.0, 0.0));
}

// **Where C0 lies**: LM-63's horizontal 0° along the luminaire's length, EULUMDAT's C0 along its
// short axis (the experiment page, "Where C0 lies"). One luminaire with quadrant symmetry, written
// in each format's own angles — the EULUMDAT file's plane at C' the LM-63 file's at C' - 90° —
// makes one image, to the bit, though the two files' tables differ at every C but the diagonals. A
// reader that took the two C0s for one axis would make the image turned a quarter.
TEST_CASE("photometric: the two formats' C0 axes are a quarter turn apart, and one image") {
  const std::vector<f64> gammas = gammas_0_to(180.0, 15.0);
  const u32 ng = static_cast<u32>(gammas.size());
  // LM-63: the stored quadrant 0..90, every 15 degrees, values brightest along the length.
  Lm63 ies;
  ies.gammas = gammas;
  for (f64 c = 0.0; c <= 90.0; c += 15.0) {
    ies.horizontals.push_back(c);
    for (u32 g = 0; g < ng; ++g)
      ies.values.push_back(stored_value(g, 90.0 - c));
  }
  // EULUMDAT, Isym 4: the stored quadrant C' in 0..90 is the LM-63 luminaire's C' - 90, which its
  // mirror about C0 takes to 90 - C'.
  Ldt ldt;
  ldt.isym = 4;
  for (f64 c = 0.0; c < 360.0; c += 15.0)
    ldt.c_angles.push_back(c);
  ldt.gammas = gammas;
  for (f64 c = 0.0; c <= 90.0; c += 15.0) {
    for (u32 g = 0; g < ng; ++g)
      ldt.values.push_back(stored_value(g, c));
  }
  const PhotometricWeb a = parse_ok(lm63_text(ies), true);
  const PhotometricWeb b = parse_ok(ldt_text(ldt), false);
  // The files differ: the length's plane is C0 in the one and C90 in the other.
  CHECK(web_candela(a, 45.0, 0.0) != web_candela(b, 45.0, 0.0));
  CHECK(web_candela(a, 45.0, 0.0) == web_candela(b, 45.0, 90.0));
  WebImage ia, ib;
  REQUIRE(resample_web(a, ia));
  REQUIRE(resample_web(b, ib));
  CHECK(ia.peak_cd == ib.peak_cd);
  const bool same_halves = ia.halves == ib.halves;
  CHECK(same_halves);
}

// **The image's columns are C, counted the web's way**: an LM-63 web with no symmetry, brighter
// towards C90 than towards C270, every texel held to the function the table samples — 10 + γ/10
// plus, for C in [0, 180], a tent of a quarter of min(C, 180 - C) — computed here and not by the
// reader. The table's nodes (every 10° of γ, every 15° of C) sit on that function's kinks, so its
// piecewise-linear web is the function itself. A texel is a half of the value over the peak
// (10 + 18 + 22.5 at γ 180, C 90): within its rounding, 2^-11 of it, and 2^-20 more for the double
// rounding through f32.
TEST_CASE("photometric: the image's columns are the web's C, its lopsided side where it was") {
  const auto tent = [](f64 c) { return c <= 180.0 ? 0.25 * std::min(c, 180.0 - c) : 0.0; };
  Lm63 f;
  f.gammas = gammas_0_to(180.0, 10.0);
  for (f64 c = 0.0; c <= 360.0; c += 15.0)
    f.horizontals.push_back(c);
  for (const f64 c : f.horizontals) {
    for (const f64 g : f.gammas)
      f.values.push_back(10.0 + g / 10.0 + tent(c));
  }
  const PhotometricWeb web = parse_ok(lm63_text(f), true);
  WebImage image;
  REQUIRE(resample_web(web, image));
  CHECK(image.peak_cd == 50.5f);
  u32 checked = 0;
  for (u32 r = 0; r < k_web_rows; ++r) {
    const f64 gamma = static_cast<f64>(r) * 1.40625;
    for (u32 j = 0; j < k_web_columns; ++j) {
      const f64 c = static_cast<f64>(j) * 2.8125;
      const f64 want = (10.0 + gamma / 10.0 + tent(c)) / 50.5;
      const f64 got = static_cast<f64>(geometry::f16_to_f32(image.halves[r * k_web_columns + j]));
      const bool within = std::fabs(got - want) <= want * (1.0 / 2048.0 + 1.0 / 1048576.0);
      if (!within) MESSAGE("row " << r << ", column " << j << ": " << got << " against " << want);
      CHECK(within);
      ++checked;
    }
  }
  CHECK(checked == k_web_rows * k_web_columns);
  // Column 32 is C90, the bright side; column 96 is C270, the plain one.
  const f64 bright = static_cast<f64>(geometry::f16_to_f32(image.halves[64 * k_web_columns + 32]));
  const f64 plain = static_cast<f64>(geometry::f16_to_f32(image.halves[64 * k_web_columns + 96]));
  CHECK(bright > plain);
}

TEST_CASE("photometric: each LM-63 symmetry unfolds to the table written whole") {
  const std::vector<f64> gammas = gammas_0_to(90.0, 5.0);
  const u32 ng = static_cast<u32>(gammas.size());
  // Last horizontal angle 0 (axial), 90 (a quadrant), 180 (about C0-C180), against 0..360.
  const struct {
    f64 last;
    u32 isym;  // the same symmetry's EULUMDAT indicator, for `reduce`
  } cases[] = {{0.0, 1u}, {90.0, 4u}, {180.0, 2u}};
  for (const auto& k : cases) {
    CAPTURE(k.last);
    Lm63 whole;
    whole.gammas = gammas;
    for (f64 c = 0.0; c <= 360.0; c += 15.0)
      whole.horizontals.push_back(c);
    for (const f64 c : whole.horizontals) {
      const f64 r = reduce(k.isym, c >= 360.0 ? c - 360.0 : c);
      for (u32 g = 0; g < ng; ++g)
        whole.values.push_back(stored_value(g, r));
    }
    Lm63 part = whole;
    part.horizontals.clear();
    part.values.clear();
    for (f64 c = 0.0; c <= k.last; c += 15.0) {
      part.horizontals.push_back(c);
      for (u32 g = 0; g < ng; ++g)
        part.values.push_back(stored_value(g, reduce(k.isym, c)));
    }
    const PhotometricWeb a = parse_ok(lm63_text(whole), true);
    const PhotometricWeb b = parse_ok(lm63_text(part), true);
    // The whole table's plane at 360 is its plane at 0 again, kept once.
    CHECK(a.c_deg.size() == 24);
    if (k.last == 0.0) {
      REQUIRE(b.c_deg.size() == 1);
      for (f64 g = 0.0; g <= 90.0; g += 2.5) {
        for (f64 c = 0.0; c < 360.0; c += 7.5)
          CHECK(web_candela(a, g, c) == web_candela(b, g, 0.0));
      }
    } else {
      same_web(a, b);
    }
  }
}

// The flux in closed form. An isotropic web of I candela gives 4πI lumens; a downlight falling
// linearly from I at the nadir to nothing at 90° — exactly piecewise linear, so the reader's
// interpolation is the function — gives 2πI ∫(1 - 2γ/π) sin γ dγ over [0, π/2] = I (2π - 4).
TEST_CASE("photometric: the flux is the closed form's, for an isotropic web and a linear one") {
  Lm63 iso;
  iso.gammas = gammas_0_to(180.0, 10.0);
  iso.horizontals = {0.0};
  iso.values.assign(iso.gammas.size(), 100.0);
  const PhotometricWeb a = parse_ok(lm63_text(iso), true);
  const f64 flux_iso = web_flux_lm(a);
  CHECK(flux_iso == doctest::Approx(4.0 * k_pi_d * 100.0).epsilon(1e-12));

  Lm63 ramp;
  ramp.gammas = gammas_0_to(90.0, 10.0);
  ramp.horizontals = {0.0, 90.0, 180.0, 270.0, 360.0};
  for (size_t p = 0; p < ramp.horizontals.size(); ++p) {
    for (const f64 g : ramp.gammas)
      ramp.values.push_back(1000.0 * (1.0 - g / 90.0));
  }
  const PhotometricWeb b = parse_ok(lm63_text(ramp), true);
  CHECK(web_flux_lm(b) == doctest::Approx(1000.0 * (2.0 * k_pi_d - 4.0)).epsilon(1e-12));
  // Above its last vertical angle the web throws nothing.
  CHECK(web_candela(b, 95.0, 0.0) == 0.0);
  CHECK(web_candela(b, 90.0, 0.0) == 0.0);
  CHECK(web_candela(b, 0.0, 123.0) == 1000.0);

  // EULUMDAT's cd/klm to candela: values of 100 cd/klm for a 2,000 lm set at a conversion of 1.5
  // are 300 cd, so the isotropic flux is 4π 300; absolute photometry (a negative count) the same
  // product, and said.
  Ldt ldt;
  ldt.isym = 1;
  ldt.c_angles = {0.0};
  ldt.gammas = gammas_0_to(180.0, 10.0);
  ldt.values.assign(ldt.gammas.size(), 100.0);
  ldt.flux = 2000.0;
  ldt.conversion = 1.5;
  const PhotometricWeb c = parse_ok(ldt_text(ldt), false);
  CHECK_FALSE(c.absolute);
  CHECK(web_candela(c, 37.0, 0.0) == doctest::Approx(300.0).epsilon(1e-15));
  CHECK(web_flux_lm(c) == doctest::Approx(4.0 * k_pi_d * 300.0).epsilon(1e-12));
  ldt.lamps = -1.0;
  const PhotometricWeb d = parse_ok(ldt_text(ldt), false);
  CHECK(d.absolute);
  CHECK(web_candela(d, 37.0, 0.0) == web_candela(c, 37.0, 0.0));
  // LM-63's multiplier and ballast factor multiply every value; its lumens of -1 say absolute.
  Lm63 scaled = iso;
  scaled.multiplier = 2.0;
  scaled.ballast = 0.75;
  const PhotometricWeb e = parse_ok(lm63_text(scaled), true);
  CHECK(e.absolute);
  CHECK(web_candela(e, 45.0, 10.0) == doctest::Approx(150.0).epsilon(1e-15));
}

// The image: rows of γ every 1.40625° (90° is row 64), columns of C every 2.8125°, each texel the
// web's candela over the peak as a half. The linear downlight's texel at row r is 1 - γ_r / 90 to
// within a half's rounding (2^-11 of it, or 2^-24 near zero), and zero from row 64 on.
TEST_CASE("photometric: the image's texels are the web's, normalised by its peak, as halves") {
  Lm63 ramp;
  ramp.gammas = gammas_0_to(90.0, 10.0);
  ramp.horizontals = {0.0};
  for (const f64 g : ramp.gammas)
    ramp.values.push_back(1000.0 * (1.0 - g / 90.0));
  const PhotometricWeb web = parse_ok(lm63_text(ramp), true);
  WebImage image;
  REQUIRE(resample_web(web, image));
  REQUIRE(image.halves.size() == k_web_rows * k_web_columns);
  CHECK(image.peak_cd == 1000.0f);
  for (u32 r = 0; r < k_web_rows; ++r) {
    const f64 gamma = static_cast<f64>(r) * 1.40625;
    const f64 want = gamma < 90.0 ? 1.0 - gamma / 90.0 : 0.0;
    for (u32 j = 0; j < k_web_columns; j += 17) {
      const f64 got = static_cast<f64>(geometry::f16_to_f32(image.halves[r * k_web_columns + j]));
      CHECK(std::fabs(got - want) <= want * (1.0 / 2048.0) + 1.0 / 16777216.0);
    }
  }
  // An all-zero web has no peak and is refused.
  Lm63 dark = ramp;
  for (f64& v : dark.values)
    v = 0.0;
  WebImage none;
  std::string error;
  CHECK_FALSE(resample_web(parse_ok(lm63_text(dark), true), none, &error));
  CHECK(error.find("zero") != std::string::npos);
}

// The same file read twice is the same bytes; that it is the same bytes on every toolchain rests
// on the parse (`from_chars`), the arithmetic (no contraction, no C library call deciding a byte)
// and the integral's `det` sines, and is held across compilers by the texels' exact values above.
TEST_CASE("photometric: a file read twice from disk is the same web and the same image") {
  const test::TempDir dir("assets_photometric_twice");
  Lm63 f;
  f.gammas = gammas_0_to(180.0, 2.5);
  for (f64 c = 0.0; c <= 180.0; c += 10.0)
    f.horizontals.push_back(c);
  for (size_t p = 0; p < f.horizontals.size(); ++p) {
    for (size_t g = 0; g < f.gammas.size(); ++g)
      f.values.push_back(static_cast<f64>((p * 37 + g * 11) % 97) + 0.125);
  }
  const std::string path = dir.file("synthetic.ies");
  REQUIRE(io::write_file(path, lm63_text(f)) == io::Status::Ok);
  PhotometricWeb a, b;
  std::string error;
  REQUIRE_MESSAGE(read_photometric_web(path, a, &error), error);
  REQUIRE_MESSAGE(read_photometric_web(path, b, &error), error);
  WebImage ia, ib;
  REQUIRE(resample_web(a, ia));
  REQUIRE(resample_web(b, ib));
  const bool same = ia.halves == ib.halves && ia.peak_cd == ib.peak_cd;
  CHECK(same);
  CHECK(web_flux_lm(a) == web_flux_lm(b));
}

TEST_CASE("photometric: what is not read is refused by name") {
  Lm63 good;
  good.gammas = gammas_0_to(90.0, 30.0);
  good.horizontals = {0.0};
  good.values = {100.0, 80.0, 40.0, 0.0};
  const auto refused = [](const std::string& text, bool lm63, const char* phrase) {
    PhotometricWeb web;
    std::string error;
    const bool ok = lm63 ? parse_lm63(text, web, &error) : parse_eulumdat(text, web, &error);
    CHECK_FALSE(ok);
    MESSAGE(error);
    CHECK_MESSAGE(error.find(phrase) != std::string::npos, phrase);
  };
  Lm63 f = good;
  f.tilt = "INCLUDE";
  refused(lm63_text(f), true, "TILT=INCLUDE");
  f = good;
  f.tilt = "lamp.tlt";
  refused(lm63_text(f), true, "tilt file");
  f = good;
  f.type = 2.0;
  refused(lm63_text(f), true, "photometric type");
  f = good;
  f.horizontals = {90.0};
  refused(lm63_text(f), true, "start at");
  f = good;
  f.horizontals = {0.0, 45.0};
  f.values.insert(f.values.end(), good.values.begin(), good.values.end());
  refused(lm63_text(f), true, "names no symmetry");
  f = good;
  f.values[2] = -1.0;
  refused(lm63_text(f), true, "negative");
  f = good;
  f.gammas = {0.0, 60.0, 30.0, 90.0};
  refused(lm63_text(f), true, "strictly ascending");
  std::string short_text = lm63_text(good);
  short_text.resize(short_text.size() - 4);  // the last value cut off
  refused(short_text, true, "expected");

  Ldt ldt;
  ldt.isym = 4;
  ldt.c_angles = {0.0, 60.0, 120.0, 180.0, 240.0, 300.0};  // Mc 6, not a multiple of 4
  ldt.gammas = {0.0, 90.0};
  ldt.values = {1.0, 1.0, 1.0, 1.0};
  refused(ldt_text(ldt), false, "multiple of 4");
  ldt.isym = 5;
  refused(ldt_text(ldt), false, "Isym");

  const test::TempDir dir("assets_photometric_refused");
  PhotometricWeb web;
  std::string error;
  const std::string txt = dir.file("head.txt");
  REQUIRE(io::write_file(txt, lm63_text(good)) == io::Status::Ok);
  CHECK_FALSE(read_photometric_web(txt, web, &error));
  CHECK(error.find(".ies") != std::string::npos);
  CHECK_FALSE(read_photometric_web(dir.file("absent.ies"), web, &error));
  CHECK(error.find("cannot read") != std::string::npos);
}
