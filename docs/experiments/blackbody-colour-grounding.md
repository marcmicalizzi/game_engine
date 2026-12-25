# The colour of a temperature: where the blackbody fit comes from and how far it holds

Roadmap R526 (2026-12-25). **Read and derived by arithmetic, nothing built or run on a device**: this
page says what `renderer::blackbody_rgb` computes, which paper its coefficients are from, over what
range they hold, how far they lie from printed tables of the Planckian locus, and what a scene may
therefore name. A fire's light and a flame's emission are coloured by it
([fires](../subsystems/renderer.md#fires)), and R464 asks for a lamp that names a temperature.

## What was asked

1. What the function computes: which steps, which primaries and white, which normalisation, and what
   it does outside its range.
2. Whose fit it is, and whether the coefficients are the published ones.
3. How far its chromaticity is from a Planckian radiator's, and how a 6,500 K radiator differs from
   the engine's white.
4. What range a scene may name, and what a test may pin.

## What the function computes

`blackbody_rgb` (`systems/renderer/src/scene_fire.cpp`), in double until the return:

1. The temperature T is clamped to [1,667, 25,000] K.
2. x is a cubic in 1/T, one for T up to 4,000 K and one above; y is a cubic in x, one up to 2,222 K,
   one up to 4,000 K and one above. (x, y) is a chromaticity of the CIE 1931 2° observer.
3. (x, y) at luminance Y = 1 becomes XYZ, and a 3×3 matrix takes that to linear Rec. 709, the
   resolve's working space, whose white is D65.
4. A channel below zero becomes zero.
5. The three are divided by their luminance (0.2126, 0.7152, 0.0722), so the colour returned has a
   luminance of **1**: its largest channel is above 1 (2.96 at 1,667 K), and an intensity in candela
   multiplied by it stays that many candela.

Its callers are `burn_fire`, once for the light with the flicker's swing on the temperature and once
for the flame without it. The sky has another function for the same idea, `blackbody_color` in
`domain/sky`, which takes Planck's law at three wavelengths against 6,500 K. It returns white at
6,500 K by construction and is not this fit: at 1,800 K it gives (2.11, 0.76, 0.11) where this one
gives (2.77, 0.57, 0). A lamp and a declared glow of one temperature are therefore not one colour.

## What was read

"Read as text" means the saved PDF's text layer, read directly; the two bureau papers are scans whose
text layer is a machine's reading of the print. It fails in a few digits, and three of the figures used
below rest on a repair: Judd's x at 260 reciprocal megakelvin, taken as 0.3865 from its neighbours, and
the start of Nimeroff's y at 9,000 and 10,000 K, which that table's own v column bears out.
Nimeroff's columns come apart in the text, so x and y were paired by their order.

| Source | Where and how it was read | Terms as read |
|---|---|---|
| B. Kang, O. Moon, C. Hong, H. Lee, B. Cho and Y. Kim 2002, "Design of Advanced Color-Temperature Control System for HDTV Applications", *Journal of the Korean Physical Society* 41(6), 865–871 | The journal's own site, www.jkps.or.kr: the record page, then the PDF, all seven pages as text | Copyright The Korean Physical Society on the record page; no licence for reuse stated |
| I. Nimeroff 1968, *Colorimetry*, NBS Monograph 104 | nvlpubs.nist.gov, the PDF as text: Table 12 and the paragraphs round it, not the whole | A United States bureau's publication; no notice found in the text searched |
| D. B. Judd 1936, "Estimation of Chromaticity Differences and Nearest Color Temperature on the Standard 1931 ICI Colorimetric Coordinate System", *Journal of Research of the National Bureau of Standards* 17, 771–779 (RP944) | nvlpubs.nist.gov, the PDF as text, whole | The file's own rights statement: a United States Government publication, public domain in the United States |
| ITU-R Recommendation BT.709-6 (2015) | www.itu.int, the PDF as text: items 1.3, 1.4 and 3.3 | All rights reserved, no reproduction without the ITU's written permission |
| D. Baxter, M. Royer and K. Smet 2023, "Modifications of the Robertson Method for Calculating Correlated Color Temperature to Improve Accuracy and Speed", *Leukos* | www.energy.gov, the authors' archival copy, as text: the introduction to the comparison of tables | No licence line found in the part read |

**Not opened, and nothing rests on it:** a page at www.brucelindbloom.com on RGB-to-XYZ matrices (the
connection's handshake failed). It was wanted for the printed origin of the function's matrix, below.

## Whose fit it is

**Kang, Moon, Hong, Lee, Cho and Kim (2002).** Their equations 8 and 9 give x as a cubic in the
reciprocal temperature and y as a cubic in x, in the same five pieces with the same joins. **All 20
coefficients of the function are the paper's**, to every digit the paper prints. The authors' names in
the comment beside the code, and "Kim et al." in the header's, are not this paper's.

How the paper came by them: least squares on 31 points of the Planckian locus, those of Robertson's
isotemperature lines as Wyszecki and Stiles print them. That table steps 25 reciprocal megakelvin at
its warm end and stops at 600 (Baxter et al. 2023), which is 1,667 K; the paper gives the lines' range
as 1,667 K to infinity. So:

- **1,667 K is where the fitted data end**, and not a property of light.
- **25,000 K is the paper's stated upper end** for the fit.
- **2,222 K and 4,000 K are joins between pieces.** The function steps there by 0.000005 in y at
  2,222 K, and by 0.00007 in x and 0.00005 in y at 4,000 K, under the last place of the tables below.

**The paper publishes no error for the fit in chromaticity.** It says the curve nearly coincides with
the table's, and compares temperatures recovered from images. The figures of the next section are this
page's own.

**The matrix** is Rec. 709's inverse for a white of XYZ (0.95047, 1, 1.08883), which is what its nine
figures take to (1, 1, 1). BT.709's white, x 0.3127 and y 0.3290, gives Z = 1.08906, and the inverse
derived from it (`display_rec709_to_xyz` in `domain/gfx/display.h`, inverted) differs from the
function's in no entry by more than 0.0006. Through the function's matrix D65 comes out at
(0.9998, 1.0000, 1.0002). The two are one white for any picture. The tree does not say where the nine
figures were printed.

## How far it is from the physics

**The reference** is the two bureau tables, four decimals each, both for the 1931 2° observer. A
Planckian radiator's chromaticity depends on c₂/T alone (c₂ is the second radiation constant), and the
tables used older values of c₂: 14,320 µm·K in Judd's and 14,380 in Nimeroff's, against 14,388 (Baxter
et al. 2023). A row printed for T therefore stands for T × 14,388 / 14,320, or T × 14,388 / 14,380,
today: 0.47 % and 0.06 % more. The fit was evaluated at that temperature. Distances are in (x, y) and,
in brackets, in the CIE 1960 (u, v) that correlated colour temperature is defined on.

| Kelvin | The fit's x, y | The table's x, y | Distance in x, y (u, v) | Against |
|---:|---|---|---|---|
| 1,667 | 0.5646, 0.4029 | 0.5647, 0.4029 | 0.0001 (0.0000) | Judd, interpolated |
| 1,800 | 0.5496, 0.4081 | 0.5491, 0.4084 | 0.0006 (0.0005) | Judd, interpolated |
| 2,001 | 0.5268, 0.4133 | 0.5266, 0.4133 | 0.0002 (0.0001) | Nimeroff's 2,000 |
| 2,700 | 0.4593, 0.4107 | 0.4599, 0.4107 | 0.0006 (0.0004) | Judd, interpolated |
| 3,200 | 0.4232, 0.3991 | 0.4234, 0.3990 | 0.0002 (0.0002) | Judd, interpolated |
| 4,002 | 0.3804, 0.3766 | 0.3804, 0.3767 | 0.0001 (0.0000) | Nimeroff's 4,000 |
| 5,003 | 0.3449, 0.3515 | 0.3450, 0.3516 | 0.0001 (0.0000) | Nimeroff's 5,000 |
| 6,500 | 0.3135, 0.3237 | 0.3135, 0.3236 | under 0.0001 (0.0000) | Nimeroff, interpolated |
| 10,006 | 0.2807, 0.2883 | 0.2806, 0.2883 | 0.0001 (0.0001) | Nimeroff's 10,000 |
| 25,119 | 0.2524, 0.2522 | 0.2525, 0.2524 | 0.0003 (0.0001) | Judd's 40 reciprocal megakelvin |

"Interpolated" is a cubic in reciprocal temperature through four rows, two either side. The last row is
the cubic carried 119 K past its stated end; the function stops at 25,000 K, 0.0001 from the same row.

- **From 1,667 to 4,000 K the fit is within 0.0007 of Judd's table in (x, y)** at every one of its 15
  rows there, worst at 2,644 K, where the table's own slope makes that about 8 K. Nimeroff's rows of
  2,000 and 3,000 K are 0.0002 and 0.0003 away.
- **From 4,000 to 10,000 K it is within about 0.0001 of Nimeroff's table** at each of its seven rows.
- **The two tables disagree with each other from about 7,000 to 10,000 K**, by up to about 0.0015.
  The fit follows the later one, so Judd's rows of 80 to 140 reciprocal megakelvin are left out above.
- **Past 10,000 K the only check is Judd's**: 0.0011 away at 12,600 K, in the run of rows the later
  table does not bear out, then 0.0002 to 0.0003 at 16,700 and 25,100 K. **Between 10,000 and 16,700 K
  the fit is the least well checked**: the only rows inside that span are two of those this page does
  not trust, so no error is claimed for it there.

So from 1,667 to 10,000 K, where a table can be trusted, the fit is within 0.0007 of it, far below what
the gamut's edge does to the colour at the warm end.

### The warm end leaves Rec. 709

Blue goes negative below **1,903 K**, and only blue: red is never under 0.72 nor green under 0.52 from
1,667 to 25,000 K. The function clips it and puts the luminance back, a change of 0.3 % at most. What
that does to the chromaticity is larger than the fit's error:

| Kelvin | Blue before the clip | The fit's x, y | Drawn x, y | Moved |
|---:|---:|---|---|---:|
| 1,667 | −0.0408 | 0.5646, 0.4029 | 0.5566, 0.3962 | 0.010 |
| 1,700 | −0.0359 | 0.5609, 0.4043 | 0.5539, 0.3984 | 0.009 |
| 1,800 | −0.0194 | 0.5496, 0.4081 | 0.5458, 0.4048 | 0.005 |
| 1,850 | −0.0103 | 0.5438, 0.4097 | 0.5418, 0.4079 | 0.003 |

The drawn colour then lies on the gamut's edge between red and green and is a little less saturated
than the radiator. That is the display space's limit and no other fit would remove it.

### Below 1,667 K the colour stops

A fire may name 1,000 K (`read_fire` takes `color_k` in [1,000, 25,000]), and the header says the
function's range is 1,000 to 25,000. The function clamps at 1,667, so every temperature below draws
1,667 K's colour. The radiator goes on reddening: Nimeroff's table has 1,000 K at (0.6526, 0.3447),
0.11 away. The flicker reaches the clamp too: at `flicker` 1 it swings the temperature 4 %, so a fire
named below 1,737 K has the reddest part of its swing held.

### 6,500 K is not white

BT.709's white is D65, x 0.3127 and y 0.3290: a phase of daylight, which lies off the Planckian locus
on its green side. The fit's 6,500 K is (0.3135, 0.3237), 0.0054 away in (x, y) and **0.0032 in
(u, v)**, far more than the fit's own error there, which is under the tables' last place. The nearest
point of the locus to D65 is at 6,502 K, still 0.0032 off. So **a lamp at 6,500 K is drawn (1.043,
0.984, 1.035)**, a faint pink beside the engine's white, and no temperature gives (1, 1, 1). A lamp that
should be white says so with a colour. That is right for a radiator and would be wrong for a "6,500 K"
fluorescent or LED lamp, whose number is a correlated temperature and which need not lie on the locus.

## What a scene may name

| End | Value | Why |
|---|---:|---|
| Least | 1,667 K | The fitted data end there and the function clamps: a lower number would draw a colour other than the one named |
| Greatest | 25,000 K | The paper's stated end, and the function's clamp. Little of the locus is left past it: it ends at (0.2399, 0.2342) for an infinite temperature (both tables), against (0.2525, 0.2522) here |

A reader that takes [1,667, 25,000] and refuses the rest tells an author the truth. A redder light than
1,667 K is a colour's to say, and for a fire that wants 1,000 to 1,667 K the locus needs a piece this
paper does not have.

**What a test may pin.** Derived here, by the function's steps in double: the fit's x and y, then
X = x / y and Z = (1 − x − y) / y, the matrix, the clip, the division by the luminance. At 2,856 K, for
one: x 0.44707, y 0.40751, so X 1.09708 and Z 0.35685, and the matrix gives (1.8400, 0.8275, 0.2343).

| Kelvin | Red | Green | Blue |
|---:|---:|---:|---:|
| 1,667 | 2.9560 | 0.5195 | 0 |
| 1,800 | 2.7712 | 0.5744 | 0 |
| 2,000 | 2.5226 | 0.6463 | 0.0200 |
| 2,700 | 1.9296 | 0.8051 | 0.1930 |
| 2,856 | 1.8402 | 0.8275 | 0.2343 |
| 4,000 | 1.4148 | 0.9238 | 0.5334 |
| 6,500 | 1.0426 | 0.9838 | 1.0351 |
| 10,000 | 0.8725 | 0.9944 | 1.4306 |
| 25,000 | 0.7273 | 0.9875 | 1.9273 |

These hold the function to itself, at 0.001 a channel. A case that holds it to the physics takes the
colour back to (x, y) through `display_rec709_to_xyz` at 2,000 K and above, where nothing is clipped,
and compares it with Nimeroff's rows at 2,000 to 10,000 K within 0.001. Today's case
(`systems/renderer/tests/fire_tests.cpp`) checks the luminance, the order of the channels at 1,800 K
and that red and blue are within 0.1 at 6,500 K, which a wrong coefficient could pass.

## What is not known

- The fit's error to more than the tables' four decimals, and past 10,000 K against a second table. An
  integral of Planck's law over the 1931 observer in double would settle both.
- Where the function's nine matrix figures were printed.
- What real lamps sold under a temperature measure: their distance from the locus is a property of the
  lamp, and nothing on it was read here.
