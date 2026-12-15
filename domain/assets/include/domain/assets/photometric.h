#pragma once

// **A fixture's photometric web** (roadmap R389; docs/subsystems/assets.md, "Photometric webs";
// docs/experiments/photometric-fixtures-grounding.md): the table of luminous intensity a maker
// measures round a luminaire, read from an IES LM-63 file (`.ies`, TILT=NONE) or a EULUMDAT file
// (`.ldt`), unfolded to the whole sphere and resampled once onto the even grid a lamp's light reads.
//
// Both formats are the C-γ system: γ from the nadir (0° straight down the luminaire's axis, 180°
// straight up), C round that axis from the luminaire's C0 plane, counter-clockwise seen from the
// luminaire's back, looking along its nadir (a direction no definition read states: the
// experiment page, "Which way C turns"). **The two put C0 on different axes**: LM-63's horizontal
// 0° lies along the luminaire's length, EULUMDAT's C0 along its short axis (the experiment page,
// "Where C0 lies"). A web is kept in its file's own angles; its image is in LM-63's, so an
// EULUMDAT web is read a quarter turn on (`resample_web`), and one image means one thing
// whichever format it came from. A file stores the planes its symmetry needs and the
// reader unfolds them to the whole circle; between the file's angles the web is piecewise linear in
// γ and in C (C wrapping at 360°), and outside its range of γ it is zero (a downlight's file that
// ends at 90° throws nothing above its horizontal). Every value comes to candela by one product read
// from the file: LM-63's multiplier and ballast factors, or EULUMDAT's cd/klm times its conversion
// factor and its first lamp set's flux over 1,000 (the flux is the luminaire's where the count is
// negative, absolute photometry, and the lamps' otherwise: the values are per kilolumen of it
// either way).
//
// Determinism: the parse reads numbers with `std::from_chars` (correctly rounded, no locale), the
// unfold and the resample are additions, products and divisions, and the flux's integral takes its
// sines and cosines from `engine::det`, so a file gives the same bytes on every toolchain (the
// content build's rule; AGENTS.md, "Floating-point contraction is off"). No C library call decides
// a byte. CPU only: the image's upload is the renderer's.
//
// No maker's file is in the repository: the tests write their own tables (the experiment page,
// "Licences").

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <string>
#include <string_view>

namespace engine::assets {

enum class PhotometricFormat : u8 { Lm63 = 0, Eulumdat = 1 };

// The web as the file gave it, its planes unfolded to the whole circle.
struct PhotometricWeb {
  PhotometricFormat format = PhotometricFormat::Lm63;
  // Strictly ascending, in [0, 180].
  Vector<f64> gamma_deg;
  // The unfolded planes: strictly ascending in [0, 360), the first at 0. One plane alone is an
  // axially symmetric web, the same at every C.
  Vector<f64> c_deg;
  // Candela, a plane at a time: `candela[c * gamma_deg.size() + g]`.
  Vector<f64> candela;
  // The file said its values are absolute (LM-63's lumens −1, EULUMDAT's negative lamp count).
  bool absolute = false;
  // EULUMDAT's symmetry indicator `Isym` (0 to 4), which decides whether the quarter turn onto
  // LM-63's angles has a sign to settle (`resample_web`). 0 and unread for an LM-63 file.
  u32 eulumdat_isym = 0;
  // The luminous opening the file names, metres (0 where it names none). Not used by the light:
  // a web is a far-field table (the experiment page, "The opening").
  f64 opening_length_m = 0.0;
  f64 opening_width_m = 0.0;
};

// The bounds a file is read under, so a hostile file cannot ask for an unbounded table.
inline constexpr u32 k_web_max_angles = 1024;

// LM-63 (1986's bare header, 1991, 1995, 2002 and 2019): keyword lines, `TILT=NONE`, the lamp
// line, the ballast line, the angles and the candela. `TILT=INCLUDE` or a tilt file, a photometric
// type other than C (1), and horizontal angles that do not start at 0 are refused by name.
bool parse_lm63(std::string_view text, PhotometricWeb& out, std::string* error = nullptr);
// EULUMDAT: one field a line, every symmetry indicator (`Isym` 0 to 4). The planes each indicator
// stores (`Mc1` to `Mc2`, wrapping past `Mc` for `Isym` 3) are the format's. The lamp sets' six
// fields (26a to 26f) are laid out field by field, every set's count and then every set's type
// and so on; the first set's flux scales cd/klm to candela.
bool parse_eulumdat(std::string_view text, PhotometricWeb& out, std::string* error = nullptr);
// Either, by the file's extension (`.ies` or `.ldt`, any case): false naming the path and why.
bool read_photometric_web(std::string_view path, PhotometricWeb& out,
                          std::string* error = nullptr);

// The web's candela at (γ, C) in degrees, piecewise linear on its own grid; C any angle (taken
// modulo 360), γ outside the file's range zero.
f64 web_candela(const PhotometricWeb& web, f64 gamma_deg, f64 c_deg) noexcept;
// Its luminous flux, lumens: the integral over the sphere of the piecewise-linear web, exact for
// it (linear in C, and in γ the closed form of (a + bγ) sin γ), the sines from `engine::det`.
f64 web_flux_lm(const PhotometricWeb& web) noexcept;

// **The web's image**: rows of γ, `k_web_rows` of them from 0° to 180° in steps of 180/128 (so 90°
// is a row and both ends are), and columns of C, `k_web_columns` from 0° in steps of 360/128,
// wrapping. Every step is exact in binary. Each texel is the web's candela there over the largest
// texel's, as an IEEE half (round to nearest even); the largest is `peak_cd`, which the lamp's
// intensity carries. 33,024 bytes. Mirrored by gfx's `k_web_rows`/`k_web_columns` and read by
// `light_web` in material.slang.
//
// Column j is LM-63's C_j, its C0 along the luminaire's length. An EULUMDAT web's column j reads
// the file at C_j + 90°, taking its C90 (one end of the length) onto C0. For `Isym` 1 and 4 that
// turn has no sign to choose; for `Isym` 2 the other sign is the image mirrored about its C0
// plane, the same open question as which way C turns; for `Isym` 0 and 3 the other sign is the
// luminaire's front turned to its back, and no definition read says which end of the length
// LM-63's C0 is, so those are refused by name rather than guessed.
inline constexpr u32 k_web_columns = 128;
inline constexpr u32 k_web_rows = 129;
struct WebImage {
  Vector<u16> halves;  // k_web_rows * k_web_columns, row-major: halves[row * k_web_columns + col]
  f32 peak_cd = 0.0f;
};
// False for a web that is zero at every texel (nothing to normalise by), and for an EULUMDAT web
// of `Isym` 0 or 3 (above).
bool resample_web(const PhotometricWeb& web, WebImage& out, std::string* error = nullptr);

}  // namespace engine::assets
