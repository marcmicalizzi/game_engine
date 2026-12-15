// A fixture's photometric web (photometric.h; roadmap R389; docs/subsystems/assets.md,
// "Photometric webs"): LM-63 and EULUMDAT read, unfolded, integrated and resampled.

#include <core/math/deterministic.h>
#include <domain/assets/photometric.h>
#include <domain/geometry/cluster.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>
#include <system_error>

namespace engine::assets {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;
constexpr f64 k_degree = k_pi / 180.0;
// Two unfolded planes closer than this are one (a mirror maps a plane on its own symmetry line,
// 0, 90, 180 or 270, onto itself exactly; this only guards a file's own near-duplicates).
constexpr f64 k_same_plane_deg = 1.0e-9;

bool fail(std::string* error, std::string what) {
  if (error != nullptr) *error = std::move(what);
  return false;
}

bool is_space(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view trim(std::string_view s) noexcept {
  while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
  while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
  return s;
}

// One number, the whole of `token`: `std::from_chars` (correctly rounded, no locale), a leading
// '+' allowed as a C library's reader would.
bool parse_number(std::string_view token, f64& out) noexcept {
  token = trim(token);
  if (!token.empty() && token.front() == '+') token.remove_prefix(1);
  if (token.empty()) return false;
  const char* first = token.data();
  const char* last = token.data() + token.size();
  const std::from_chars_result r = std::from_chars(first, last, out);
  return r.ec == std::errc{} && r.ptr == last && std::isfinite(out);
}

// A count: a whole number in [1, k_web_max_angles] (or [0, limit] where zero is allowed).
bool as_count(f64 v, u32 lo, u32 hi, u32& out) noexcept {
  if (!(v >= static_cast<f64>(lo) && v <= static_cast<f64>(hi))) return false;
  if (v != std::floor(v)) return false;
  out = static_cast<u32>(v);
  return true;
}

void split_lines(std::string_view text, Vector<std::string_view>& out) {
  out.clear();
  size_t start = 0;
  while (start <= text.size()) {
    const size_t end = text.find('\n', start);
    const size_t stop = end == std::string_view::npos ? text.size() : end;
    std::string_view line = text.substr(start, stop - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    out.push_back(line);
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
}

// How a file's stored planes unfold to the circle.
enum class Symmetry : u8 {
  axial,     // one plane, the same at every C
  quadrant,  // about the C0-C180 plane and the C90-C270 plane
  plane_c0,  // about the C0-C180 plane: I(C) = I(360 - C)
  plane_c90, // about the C90-C270 plane: I(C) = I(180 - C)
  none,      // every plane stored
};

f64 wrap_360(f64 c) noexcept {
  while (c < 0.0) c += 360.0;
  while (c >= 360.0) c -= 360.0;
  return c;
}

struct Image {
  f64 c = 0.0;
  u32 plane = 0;  // into the stored planes
};

// The stored planes (`stored_c`, their values a plane at a time, `gammas` each) into `out`'s
// unfolded `c_deg` and `candela`: every stored plane and its mirrors, sorted by angle, a duplicate
// keeping the first written (a stored plane before a mirror's image of another).
void unfold(const Vector<f64>& stored_c, const Vector<f64>& stored_values, u32 gammas,
            Symmetry symmetry, PhotometricWeb& out) {
  out.c_deg.clear();
  out.candela.clear();
  if (symmetry == Symmetry::axial) {
    out.c_deg.push_back(0.0);
    for (u32 g = 0; g < gammas; ++g) out.candela.push_back(stored_values[g]);
    return;
  }
  Vector<Image> images;
  const u32 planes = static_cast<u32>(stored_c.size());
  for (u32 p = 0; p < planes; ++p) images.push_back(Image{wrap_360(stored_c[p]), p});
  for (u32 p = 0; p < planes; ++p) {
    const f64 c = stored_c[p];
    if (symmetry == Symmetry::quadrant) {
      images.push_back(Image{wrap_360(180.0 - c), p});
      images.push_back(Image{wrap_360(180.0 + c), p});
      images.push_back(Image{wrap_360(360.0 - c), p});
    } else if (symmetry == Symmetry::plane_c0) {
      images.push_back(Image{wrap_360(360.0 - c), p});
    } else if (symmetry == Symmetry::plane_c90) {
      images.push_back(Image{wrap_360(180.0 - c), p});
    }
  }
  std::stable_sort(images.begin(), images.end(),
                   [](const Image& a, const Image& b) { return a.c < b.c; });
  f64 last = -1.0;
  for (const Image& image : images) {
    if (!out.c_deg.empty() && image.c - last <= k_same_plane_deg) continue;
    out.c_deg.push_back(image.c);
    last = image.c;
    const u32 base = image.plane * gammas;
    for (u32 g = 0; g < gammas; ++g) out.candela.push_back(stored_values[base + g]);
  }
}

bool ascending(const Vector<f64>& v, f64 lo, f64 hi) noexcept {
  for (u32 i = 0; i < v.size(); ++i) {
    if (!(v[i] >= lo && v[i] <= hi)) return false;
    if (i > 0 && !(v[i] > v[i - 1])) return false;
  }
  return true;
}

// The γ angles and the candela checked alike for both formats: a γ outside [0, 180] or not
// strictly ascending, a candela negative.
bool check_web(const PhotometricWeb& web, const char* format, std::string* error) {
  if (!ascending(web.gamma_deg, 0.0, 180.0))
    return fail(error, std::string(format) +
                           ": the vertical angles are not strictly ascending in [0, 180]");
  for (const f64 v : web.candela) {
    if (!(v >= 0.0)) return fail(error, std::string(format) + ": a negative candela value");
  }
  return true;
}

}  // namespace

bool parse_lm63(std::string_view text, PhotometricWeb& out, std::string* error) {
  out = PhotometricWeb{};
  out.format = PhotometricFormat::Lm63;
  Vector<std::string_view> lines;
  split_lines(text, lines);
  // The header: a version line, keyword lines ("[TEST] ..."), and for 1986's files free text, up
  // to the TILT line.
  u32 tilt = static_cast<u32>(lines.size());
  for (u32 i = 0; i < lines.size(); ++i) {
    if (trim(lines[i]).substr(0, 5) == "TILT=") {
      tilt = i;
      break;
    }
  }
  if (tilt == lines.size()) return fail(error, "LM-63: no TILT= line");
  const std::string_view tilt_value = trim(trim(lines[tilt]).substr(5));
  if (tilt_value == "INCLUDE")
    return fail(error, "LM-63: TILT=INCLUDE is not read (a lamp whose output changes with its "
                       "tilt; only TILT=NONE)");
  if (tilt_value != "NONE")
    return fail(error, "LM-63: a tilt file (TILT=" + std::string(tilt_value) +
                           ") is not read; only TILT=NONE");
  // Everything after the TILT line is numbers, separated by blanks, line ends or commas.
  Vector<f64> numbers;
  for (u32 i = tilt + 1; i < lines.size(); ++i) {
    std::string_view line = lines[i];
    size_t at = 0;
    while (at < line.size()) {
      while (at < line.size() && (is_space(line[at]) || line[at] == ',')) ++at;
      size_t end = at;
      while (end < line.size() && !is_space(line[end]) && line[end] != ',') ++end;
      if (end > at) {
        f64 v = 0.0;
        if (!parse_number(line.substr(at, end - at), v))
          return fail(error, "LM-63: line " + std::to_string(i + 1) + ": '" +
                                 std::string(line.substr(at, end - at)) + "' is not a number");
        numbers.push_back(v);
      }
      at = end;
    }
  }
  if (numbers.size() < 13) return fail(error, "LM-63: the lamp and ballast lines are incomplete");
  const f64 lumens = numbers[1];
  const f64 multiplier = numbers[2];
  u32 n_vertical = 0, n_horizontal = 0;
  if (!as_count(numbers[3], 1, k_web_max_angles, n_vertical))
    return fail(error, "LM-63: the number of vertical angles is not a count in [1, 1024]");
  if (!as_count(numbers[4], 1, k_web_max_angles, n_horizontal))
    return fail(error, "LM-63: the number of horizontal angles is not a count in [1, 1024]");
  if (numbers[5] != 1.0)
    return fail(error, "LM-63: photometric type " + std::to_string(numbers[5]) +
                           " is not read; only type C (1)");
  const f64 unit = numbers[6] == 1.0 ? 0.3048 : (numbers[6] == 2.0 ? 1.0 : 0.0);
  if (unit == 0.0) return fail(error, "LM-63: the units are neither feet (1) nor metres (2)");
  out.opening_width_m = std::fabs(numbers[7]) * unit;
  out.opening_length_m = std::fabs(numbers[8]) * unit;
  const f64 ballast = numbers[10];
  const f64 ballast_lamp = numbers[11];
  const f64 scale = multiplier * ballast * ballast_lamp;
  if (!(scale > 0.0) || !std::isfinite(scale))
    return fail(error, "LM-63: the candela multiplier times the ballast factors is not positive");
  out.absolute = lumens < 0.0;
  const u32 need = 13u + n_vertical + n_horizontal + n_vertical * n_horizontal;
  if (numbers.size() < need)
    return fail(error, "LM-63: " + std::to_string(numbers.size() - 13) + " angles and values, " +
                           std::to_string(need - 13) + " expected");
  if (numbers.size() > need)
    return fail(error, "LM-63: more numbers than the angles and values the lamp line counts");
  u32 at = 13;
  for (u32 i = 0; i < n_vertical; ++i) out.gamma_deg.push_back(numbers[at++]);
  Vector<f64> horizontal;
  for (u32 i = 0; i < n_horizontal; ++i) horizontal.push_back(numbers[at++]);
  if (horizontal[0] != 0.0)
    return fail(error, "LM-63: horizontal angles that start at " + std::to_string(horizontal[0]) +
                           " are not read; only those starting at 0");
  if (!ascending(horizontal, 0.0, 360.0))
    return fail(error, "LM-63: the horizontal angles are not strictly ascending in [0, 360]");
  const f64 last = horizontal[n_horizontal - 1];
  Symmetry symmetry = Symmetry::none;
  if (last == 0.0) {
    symmetry = Symmetry::axial;
  } else if (last == 90.0) {
    symmetry = Symmetry::quadrant;
  } else if (last == 180.0) {
    symmetry = Symmetry::plane_c0;
  } else if (!(last > 180.0)) {
    return fail(error, "LM-63: a last horizontal angle of " + std::to_string(last) +
                           " names no symmetry (0, 90, 180, or past 180 to 360)");
  }
  Vector<f64> values;
  for (u32 i = 0; i < n_vertical * n_horizontal; ++i)
    values.push_back(numbers[at++] * scale);
  unfold(horizontal, values, n_vertical, symmetry, out);
  return check_web(out, "LM-63", error);
}

bool parse_eulumdat(std::string_view text, PhotometricWeb& out, std::string* error) {
  out = PhotometricWeb{};
  out.format = PhotometricFormat::Eulumdat;
  Vector<std::string_view> lines;
  split_lines(text, lines);
  u32 line = 0;  // the next line to read, 0-based
  const auto number = [&](const char* field, f64& value) {
    if (line >= lines.size())
      return fail(error, std::string("EULUMDAT: the file ends before ") + field);
    if (!parse_number(lines[line], value))
      return fail(error, "EULUMDAT: line " + std::to_string(line + 1) + " (" + field + "): '" +
                             std::string(trim(lines[line])) + "' is not a number");
    ++line;
    return true;
  };
  const auto skip = [&](u32 count) { line += count; };
  f64 v = 0.0;
  skip(1);  // the company line
  if (!number("Ityp", v)) return false;
  f64 isym_value = 0.0;
  if (!number("Isym", isym_value)) return false;
  u32 isym = 0;
  if (!as_count(isym_value, 0, 4, isym))
    return fail(error, "EULUMDAT: a symmetry indicator Isym outside 0 to 4");
  out.eulumdat_isym = isym;
  u32 mc = 0, ng = 0;
  if (!number("Mc", v)) return false;
  if (!as_count(v, 1, k_web_max_angles, mc))
    return fail(error, "EULUMDAT: Mc is not a count of C-planes in [1, 1024]");
  if (!number("Dc", v)) return false;
  if (!number("Ng", v)) return false;
  if (!as_count(v, 1, k_web_max_angles, ng))
    return fail(error, "EULUMDAT: Ng is not a count of intensities a plane in [1, 1024]");
  if (!number("Dg", v)) return false;
  skip(5);  // the report number, the luminaire's name and number, the file name, date and user
  for (const char* field : {"the luminaire's length", "the luminaire's width",
                            "the luminaire's height"}) {
    if (!number(field, v)) return false;
  }
  f64 area_length = 0.0, area_width = 0.0;
  if (!number("the luminous area's length", area_length)) return false;
  if (!number("the luminous area's width", area_width)) return false;
  out.opening_length_m = std::fabs(area_length) * 0.001;
  out.opening_width_m = std::fabs(area_width) * 0.001;
  for (const char* field : {"the luminous area's height at C0", "its height at C90",
                            "its height at C180", "its height at C270",
                            "the downward flux fraction", "the light output ratio"}) {
    if (!number(field, v)) return false;
  }
  f64 conversion = 0.0;
  if (!number("the conversion factor", conversion)) return false;
  if (!number("the tilt during measurement", v)) return false;
  u32 sets = 0;
  if (!number("the number of lamp sets", v)) return false;
  if (!as_count(v, 1, 20, sets))
    return fail(error, "EULUMDAT: the number of lamp sets is not a count in [1, 20]");
  // The sets field by field (26a to 26f, each `n` values wide): every set's count, every set's
  // type, every set's flux, their colours, their rendering and their watts. The first set's count
  // says absolute photometry by its sign, and its flux scales cd/klm to candela.
  f64 lamps = 0.0, flux = 0.0;
  for (u32 s = 0; s < sets; ++s) {
    if (!number("a lamp set's number of lamps (26a)", v)) return false;
    if (s == 0) lamps = v;
  }
  skip(sets);  // 26b, the lamps' types, text
  for (u32 s = 0; s < sets; ++s) {
    if (!number("a lamp set's flux (26c)", v)) return false;
    if (s == 0) flux = v;
  }
  skip(2 * sets);  // 26d and 26e, colour appearance and rendering, text
  for (u32 s = 0; s < sets; ++s) {
    if (!number("a lamp set's wattage (26f)", v)) return false;
  }
  out.absolute = lamps < 0.0;
  const f64 scale = conversion * std::fabs(flux) / 1000.0;
  if (!(scale > 0.0) || !std::isfinite(scale))
    return fail(error, "EULUMDAT: the conversion factor times the first lamp set's flux is not "
                       "positive");
  skip(10);  // the direct ratios
  Vector<f64> c_angles;
  for (u32 i = 0; i < mc; ++i) {
    if (!number("a C angle", v)) return false;
    c_angles.push_back(v);
  }
  if (c_angles[0] != 0.0 || !ascending(c_angles, 0.0, 360.0) || !(c_angles[mc - 1] < 360.0))
    return fail(error, "EULUMDAT: the C angles do not ascend strictly from 0 below 360");
  for (u32 i = 0; i < ng; ++i) {
    if (!number("a gamma angle", v)) return false;
    out.gamma_deg.push_back(v);
  }
  // The planes each indicator stores, 1-based into the C angles and wrapping past Mc (Isym 3's
  // run goes from C270 through C0 to C90).
  u32 mc1 = 1, mc2 = mc;
  Symmetry symmetry = Symmetry::none;
  switch (isym) {
    case 0:
      break;
    case 1:
      mc2 = 1;
      symmetry = Symmetry::axial;
      break;
    case 2:
      if (mc % 2 != 0) return fail(error, "EULUMDAT: Isym 2 with an odd number of C-planes");
      mc2 = mc / 2 + 1;
      symmetry = Symmetry::plane_c0;
      break;
    case 3:
      if (mc % 4 != 0) return fail(error, "EULUMDAT: Isym 3 with C-planes not a multiple of 4");
      mc1 = 3 * mc / 4 + 1;
      mc2 = mc1 + mc / 2;
      symmetry = Symmetry::plane_c90;
      break;
    default:  // 4, checked above
      if (mc % 4 != 0) return fail(error, "EULUMDAT: Isym 4 with C-planes not a multiple of 4");
      mc2 = mc / 4 + 1;
      symmetry = Symmetry::quadrant;
      break;
  }
  Vector<f64> stored_c;
  Vector<f64> values;
  for (u32 k = mc1; k <= mc2; ++k) {
    stored_c.push_back(c_angles[(k - 1) % mc]);
    for (u32 g = 0; g < ng; ++g) {
      if (!number("an intensity", v)) return false;
      values.push_back(v * scale);
    }
  }
  for (u32 i = line; i < lines.size(); ++i) {
    if (!trim(lines[i]).empty())
      return fail(error, "EULUMDAT: more lines than the planes Isym stores (line " +
                             std::to_string(i + 1) + ")");
  }
  unfold(stored_c, values, ng, symmetry, out);
  return check_web(out, "EULUMDAT", error);
}

bool read_photometric_web(std::string_view path, PhotometricWeb& out, std::string* error) {
  std::string contents;
  const io::Status status = io::read_file(path, contents);
  if (status != io::Status::Ok)
    return fail(error, "cannot read '" + std::string(path) + "': " + io::status_name(status));
  std::string extension;
  const size_t dot = path.rfind('.');
  if (dot != std::string_view::npos) {
    for (const char c : path.substr(dot + 1))
      extension.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  }
  std::string why;
  bool ok = false;
  if (extension == "ies") {
    ok = parse_lm63(contents, out, &why);
  } else if (extension == "ldt") {
    ok = parse_eulumdat(contents, out, &why);
  } else {
    why = "a photometric file is an .ies (LM-63) or an .ldt (EULUMDAT)";
  }
  if (!ok) return fail(error, "'" + std::string(path) + "': " + why);
  return true;
}

f64 web_candela(const PhotometricWeb& web, f64 gamma_deg, f64 c_deg) noexcept {
  const u32 ng = static_cast<u32>(web.gamma_deg.size());
  const u32 nc = static_cast<u32>(web.c_deg.size());
  if (ng == 0 || nc == 0 || web.candela.size() != ng * nc) return 0.0;
  if (!(gamma_deg >= web.gamma_deg[0] && gamma_deg <= web.gamma_deg[ng - 1])) return 0.0;
  // The largest node at or below each angle, so a node is read exactly (t = 0).
  u32 g = 0;
  while (g + 1 < ng && web.gamma_deg[g + 1] <= gamma_deg) ++g;
  const f64 tg = g + 1 < ng ? (gamma_deg - web.gamma_deg[g]) /
                                  (web.gamma_deg[g + 1] - web.gamma_deg[g])
                            : 0.0;
  const u32 g1 = g + 1 < ng ? g + 1 : g;
  const auto plane = [&](u32 p) {
    const f64 a = web.candela[p * ng + g];
    const f64 b = web.candela[p * ng + g1];
    return tg == 0.0 ? a : a + (b - a) * tg;
  };
  if (nc == 1) return plane(0);
  const f64 c = c_deg - 360.0 * std::floor(c_deg / 360.0);
  u32 p = 0;
  while (p + 1 < nc && web.c_deg[p + 1] <= c) ++p;
  const u32 p1 = p + 1 < nc ? p + 1 : 0;
  const f64 c1 = p + 1 < nc ? web.c_deg[p + 1] : 360.0;
  const f64 tc = (c - web.c_deg[p]) / (c1 - web.c_deg[p]);
  const f64 a = plane(p);
  if (tc == 0.0) return a;
  const f64 b = plane(p1);
  return a + (b - a) * tc;
}

f64 web_flux_lm(const PhotometricWeb& web) noexcept {
  const u32 ng = static_cast<u32>(web.gamma_deg.size());
  const u32 nc = static_cast<u32>(web.c_deg.size());
  if (ng < 2 || nc == 0 || web.candela.size() != ng * nc) return 0.0;
  // Round C: the integral of the piecewise-linear planes is the trapezoid's, a weight a plane
  // (half each neighbouring gap, in radians, wrapping), so at every γ node it is one weighted sum.
  Vector<f64> weight;
  weight.resize(nc, 0.0);
  if (nc == 1) {
    weight[0] = 2.0 * k_pi;
  } else {
    for (u32 p = 0; p < nc; ++p) {
      const f64 next = p + 1 < nc ? web.c_deg[p + 1] : 360.0;
      const f64 gap = (next - web.c_deg[p]) * k_degree;
      weight[p] += 0.5 * gap;
      weight[p + 1 < nc ? p + 1 : 0] += 0.5 * gap;
    }
  }
  // Down γ: that sum is piecewise linear on the same nodes, W(γ) = wa + s (γ - a) on [a, b], and
  // its integral against sin γ is [-(wa + s (γ - a)) cos γ + s sin γ] from a to b.
  f64 flux = 0.0;
  f64 w_prev = 0.0;
  for (u32 g = 0; g < ng; ++g) {
    f64 w = 0.0;
    for (u32 p = 0; p < nc; ++p) w += weight[p] * web.candela[p * ng + g];
    if (g > 0) {
      const f64 a = web.gamma_deg[g - 1] * k_degree;
      const f64 b = web.gamma_deg[g] * k_degree;
      const f64 s = (w - w_prev) / (b - a);
      flux += -(w * det::cos(b) - w_prev * det::cos(a)) + s * (det::sin(b) - det::sin(a));
    }
    w_prev = w;
  }
  return flux;
}

bool resample_web(const PhotometricWeb& web, WebImage& out, std::string* error) {
  out = WebImage{};
  // The image is in LM-63's angles (photometric.h, "The web's image"): an EULUMDAT web is read a
  // quarter turn on, its C90 onto C0, where that turn's sign decides nothing the definitions
  // leave open.
  const bool eulumdat = web.format == PhotometricFormat::Eulumdat;
  if (eulumdat && (web.eulumdat_isym == 0 || web.eulumdat_isym == 3)) {
    return fail(error, "EULUMDAT: Isym " + std::to_string(web.eulumdat_isym) +
                           " is refused: its C0 lies on the luminaire's short axis and LM-63's on "
                           "its length, and no definition read says which end of the length is "
                           "LM-63's C0, which for this symmetry turns the front to the back; "
                           "write the file as LM-63, or with Isym 1, 2 or 4");
  }
  const f64 turn = eulumdat ? 90.0 : 0.0;
  Vector<f64> texels;
  texels.resize(k_web_rows * k_web_columns, 0.0);
  f64 peak = 0.0;
  for (u32 r = 0; r < k_web_rows; ++r) {
    const f64 gamma = static_cast<f64>(r) * (180.0 / 128.0);  // exact: 1.40625 a row
    for (u32 j = 0; j < k_web_columns; ++j) {
      const f64 c = static_cast<f64>(j) * (360.0 / 128.0);  // exact: 2.8125 a column
      const f64 v = web_candela(web, gamma, c + turn);  // exact: a sum of multiples of 2^-6
      texels[r * k_web_columns + j] = v;
      peak = std::max(peak, v);
    }
  }
  if (!(peak > 0.0) || !std::isfinite(peak))
    return fail(error, "the web is zero at every texel of its image");
  out.peak_cd = static_cast<f32>(peak);
  out.halves.resize(texels.size(), u16{0});
  for (u32 i = 0; i < texels.size(); ++i)
    out.halves[i] = geometry::f32_to_f16(static_cast<f32>(texels[i] / peak));
  return true;
}

}  // namespace engine::assets
