# The published mends of a steep bed, sought and compared with the film's push (2026-12-08, roadmap W269)

**Neither paper the row names was read whole.** Chen and Noelle (2017) and Xia, Liang, Ming and Hou (2017) are each a PDF wherever a full text is offered, and each publisher refused the request for its full-text page (403); no web rendering of either was found. So nothing below is either paper's text. What stands in for them, each marked: Chen and Noelle's first-order scheme **as an open-source implementation writes it** (secondary), compared with the push on paper and in a transcription of the reference's step (*derived*); a published scheme of the same group read through its web rendering (Bollermann, Chen, Kurganov and Noelle, 2014, the paper the reference's face flux already cites); and for Xia and others, nothing past the abstract's claims as search summaries give them. **Nothing in the tree changed**: no pin, no bound, no source, and not ADR-0086, which is proposed and the owner's.

Notation as [steep-slope-form](steep-slope-form.md): a face whose bed falls by Δz from the higher cell (bed b_H, depth h_H, surface H_H = b_H + h_H) to the lower (b_L, h_L, H_L); Δx the cell; the push of [the mend](steep-slope-form.md#the-push), g ∫₀^F max(0, h_H − max(0, h_L − t)) dt with F = min(Δz, Δx) since ADR-0086.

## What was asked for, and what came back

Through the fetch and search tools, 2026-12-08; nothing saved to disk. The fetch tool hands back a model's account of a page, not the page: where a formula is quoted below, it was asked for statement by statement.

| asked for | what came back | read |
|---|---|---|
| Chen and Noelle (2017), *SIAM J. Numer. Anal.* 55(2) 758–784, doi 10.1137/15M1053074, the publisher's full text | 403 | **not read** |
| the same, any web rendering (arXiv, ar5iv, an author's page) | none found: the authors' preprint is RWTH IGPM report 440 (2015, an earlier title), a PDF; Tsinghua's archive holds the paper as a PDF | **not read** |
| the same paper's abstract, Tsinghua's archive record | the abstract: a subcell reconstruction with infinitesimal singular layers at the cell boundaries; three reconstructions studied (Audusse and others', Morales de Luna, Castro Díaz and Parés's energy test at a step, and theirs, whose structure is the wet-dry front's); for water running down a hill Audusse's converges slowly or fails, Morales de Luna's is visibly better, and both are clearly outperformed by theirs; "Copyright Reserved" | the abstract (a search's summary had the ranking reversed: summaries are not trusted here) |
| Chen and Noelle (2022), "A unified surface-gradient and hydrostatic reconstruction scheme for the shallow water equations", *J. Comput. Phys.* 467, 111463 (IGPM preprint 517) | a PDF only; by search summaries of the abstract, a second-order scheme whose bottom stays continuous across faces, the subcell reconstruction used only at a jump of the bed or a wet-dry front, written against the "artificial steps" a bottom reconstruction makes | **not read** (search summaries) |
| Xia, Liang, Ming and Hou (2017), *Water Resources Research* 53(5) 3730–3759, doi 10.1002/2016WR020055, the publisher's full text | 403; the universities' copies (Loughborough, CORE, Birmingham) are PDFs; the Birmingham record carries no abstract and reserves all rights; the ADS abstract page rendered empty | **not read** |
| an open paper restating Xia and others' surface reconstruction | one CC BY paper (*Water* 15(7) 1300, 2023) cites it and uses Audusse's reconstruction instead; a 2020 paper on a surface reconstruction with a Manning friction (*Adv. Comput. Math.*) asked for a sign-in | nothing |
| Xia and others' code | HiPIMS and SynxFlow carry the scheme; both are GPL-3.0 (licences read), which ADR-0014 keeps out of the tree, so their code was **not read** | **not read** |
| Lu, Mao and Dong (2017), the comment on Xia and others; Xia and others' reply (2018) | search summaries: the comment says the surface reconstruction's Riemann states can misrepresent gravity and give spurious wiggles; the reply says the wiggles leave the overall accuracy, calls the method antidiffusive, and concedes the hydrostatic reconstruction comes close on a fine enough grid (1 m in its table) | **search summaries** |
| TrixiShallowWater.jl, `src/equations/shallow_water_1d.jl` (`hydrostatic_reconstruction_chen_noelle`, `flux_nonconservative_chen_noelle`, `min_max_speed_chen_noelle`), whose docstrings cite the 2017 paper by its DOI | the code, statement by statement (below); `LICENSE.md` MIT | **secondary**: an implementation's account of the scheme, not the paper |
| Bollermann, Chen, Kurganov and Noelle (2014), "A well-balanced reconstruction of wet/dry fronts for the shallow water equations", arXiv 1412.3580, ar5iv's rendering | the whole page | **read**, through the fetch tool's account; arXiv's licence link only (formulas and facts) |
| Ersing, Goldberg and Winters (2024), "Entropy stable hydrostatic reconstruction schemes for shallow water systems", arXiv 2406.14119, its HTML rendering | read to 100,000 of its 163,212 characters: it builds on a subcell interpretation it cites and does not restate Chen and Noelle's formulas | nothing taken |

## Chen and Noelle's first-order scheme, as an implementation writes it (secondary)

TrixiShallowWater.jl (MIT), in this page's notation, for a face between a left and a right cell:

- the face's bed **b\* = min(max(b_L, b_R), min(H_L, H_R))**: the hydrostatic reconstruction's higher bed, lowered to the lower of the two surfaces where that surface stands under it (the wet-dry front's structure the abstract names);
- each side's face depth **h\* = min(H − b\*, h)**;
- each side's bed term **(g/2)(h + h\*)(b\* − b)**, added where the hydrostatic reconstruction adds (g/2)(h² − h\*²): the code returns g (h + h\*)(b\* − b), and the half is this page's reading of how the package weights such a term, not read in its code; it is the weight under which the form is the hydrostatic reconstruction on a wet face and a lake stays at rest, which twice it would not;
- HLL speeds min(u_L − c_L, u_R − c_R, 0) and max(u_L + c_L, u_R + c_R, 0), a face state under its wet threshold given no velocity.

Whether that is the paper's scheme was not checked against the paper.

**What it is, in this tree's terms** (*derived* on paper from the form above). The higher side keeps its depth (b\* ≤ b_H, so h_H\* = h_H) and the lower side gets max(0, H_L − b_H): **the face states are the hydrostatic reconstruction's, on every face**, so the mass flux and its numerical diffusion do not change. The lower cell's term is the riser's wedge, g ∫₀^Δz max(0, h_L − t) dt, as today. The one change is a push on the higher cell, down the fall:

**P_CN = g h_H max(0, Δz − h_L)**.

Against the push uncapped, P = P_CN + g ∫₀^min(h_L, Δz) max(0, h_H − h_L + t) dt: Chen and Noelle's form is the push less a triangle under the lower cell's water. So on a uniform sheet (h_H = h_L = h) it drives a cell by g h Δz − g min(h, Δz)²/2: the plane's drive less g h²/2 under a thin sheet and less g Δz²/2 over it, where it is the hydrostatic reconstruction exactly. Its error is largest where the sheet's depth is the bed's fall across a cell (half the drive at h = Δz), and on a thick sheet it mends nothing: [the page's](steep-slope-form.md#the-push) alternative (b) predicted that from a summary, and the form confirms it.

## Bollermann, Chen, Kurganov and Noelle (2014), read

A second-order central-upwind scheme (the flux the reference's `face_flux` takes from its (2.8)) with the bed **a continuous piecewise-linear interpolant**, B at the faces and the cell's value their mean, and the cell's bed term **−g h̄_j (B_{j+1/2} − B_{j−1/2}) / Δx** (its (2.7)), balanced by the flux's pressure at rest. A partially flooded cell is reconstructed with a waterline inside it ((3.3) to (3.9)), and positivity is kept by a draining-time limit on outgoing fluxes ((4.7) to (4.9)); a lake at rest and a dry lake, alone or together, are kept exactly (Theorem 4.2), and its tests include a dam break down an inclined plane against the exact front x_f = 2t√(g cos α) − ½ g t² tan α (§5.4, α = ±π/60, 200 cells).

What it says here (*derived*): on a uniform sheet the centred term drives a cell by g h Δz, the plane's own, as the push does, at any depth against Δz. At a riser it reads the bed between two centres as a ramp just as the push does (the interpolant spreads a riser over the two cells beside it), so it gives the brink's water a fall it does not have. Taking it would mean a continuous bed at the faces, its waterline reconstruction for every partly wet cell, and the draining-time limit: a different scheme from the reference's, not a mend of one face term.

## The comparisons

From a transcription of the reference's one-dimensional step in a scratch script outside the repository (*derived*): `face()`, `face_flux()`, `film_push()` and the update's order (transport, clamp, source, implicit Manning) written again, with four bed terms at a face: the hydrostatic reconstruction alone, the push capped at a cell (today's code), the push uncapped, and Chen and Noelle's as above, written once as the implementation writes it and once as today's face plus P_CN. **The transcription reproduces the tree's own figures**: the sheet's table on [steep-slope-form](steep-slope-form.md#the-cases-before-and-after) before and after the push (42.60 and 41.99 mm at 0.03 against 42.64 and 42.01, every other row to the digits printed), the riser's first tick (0.1669 m/s capped, 6.61 and 1.65 m/s uncapped) and [the drop's](vertical-drop-cap.md) rows at 0.25 m to the digits printed. Its bits are not the reference's (another order of operations), so where a row below speaks of bits it speaks of the transcription. The two ways of writing Chen and Noelle's form give the same sheet depths to the digits printed.

| case | the push (capped, today's) | Chen and Noelle, as implemented | where they differ |
|---|---|---|---|
| uniform sheet, 0.03 (normal 41.40 mm) | 0.10 / 0.07 % deep at 0.25 / 0.125 m | 2.90 / 1.44 %, the hydrostatic reconstruction's to the digits | a thick sheet (h > Δz): Chen and Noelle's term is zero |
| 0.10 (39.19 mm) | 0.67 / 0.34 % | 11.25 / 5.36 %, the same; 2.62 % at 6.25 cm, 1.29 % at 3.1 cm | as above; fails the 5 % bound at 0.25 m |
| 0.37 (21.99 mm) | 1.89 / 0.95 % | 5.92 / 10.40 %; **19.4 %** at 6.25 cm, 8.86 % at 3.1 cm | under a thin sheet it rises as the cell shrinks toward h = Δz, then falls |
| 20° (19.58 mm) | 1.22 / 0.61 % | 4.82 / 8.89 % | the same, failing at 0.125 m |
| 30° (15.28 mm) | 1.51 / 0.76 % | 3.17 / 4.29 % | |
| 45° (11.34 mm) | 1.94 / 0.97 % | 2.63 / 2.39 %; 3.47 % at 6.25 cm, 6.90 % at 3.1 cm | |
| a lake at rest on a 45° bank, dry above the shore (risers of 0.25 m under a level of 2.0 m, and of 0.2371 m under 1.9137 m, 20 s) | zero, and the reference's case holds it to the bit where heights are binary fractions ([the cases](steep-slope-form.md#the-cases-before-and-after)) | zero in exact arithmetic; written as today's face plus P_CN no bit moved in either lake, written as the implementation writes it (the side's term beside the cell's own pressure) round-off moved 10 and 8 cells' momenta, the fastest 5.9 × 10⁻¹⁶ m/s, no dry cell wetted | the form in this tree's arrangement (today's face plus P_CN) keeps the reference's zero-bit bound; the implementation's arrangement would not |
| a wet-dry shoreline (a dry higher cell) | zero | zero: h_H = 0 | none |
| a true riser: a 1 cm film on a plateau over a 10 m and a 2.5 m riser at 0.25 m, the first 60 Hz tick | 0.1669 m/s (ADR-0086's bound 0.180) | **6.61 and 1.65 m/s**, the uncapped push's to the digits: with a dry foot P_CN = g h_H Δz | Chen and Noelle's form carries no cap; the riser's fault is the published form's as well |
| a straight drop of 2 m, d_c/h 0.1, 0.2, 0.4 ([vertical-drop-cap](vertical-drop-cap.md)): the depth where it lands against Rand's y₁ | 1.71, 1.65, 1.49 at 0.25 m, worse as the cell shrinks; uncapped 0.874, 0.932, 0.965 at every cell | **0.878, 0.943, 0.992**, the same at 0.25, 0.125 and 0.0625 m; the sequent depth 1.049, 1.027, 1.009 of Rand's y₂ | at the foot nearer Rand than either form of the push |
| the same drop, the brink's cell against d_c (0.715 measured, which no hydrostatic step holds) | 0.53, 0.65, 0.77 at 0.25 m; uncapped 0.25, 0.33, 0.42 | 0.25, 0.33, 0.43, at every cell | the lip's water leaves 1.65 to 2.8 times too fast, as with the uncapped push |
| W199's moving steady states: the subcritical bump, the transcritical bump and the bump with a shock (Goutal and Maurel's bed, 75 cells, q 4.42, 1.53 and 0.18 m²/s) | moves the depths, most on the lee where the water falls supercritical (2.2 × 10⁻⁶, 1.1 × 10⁻² and 2.2 × 10⁻² m off the hydrostatic reconstruction's); [the page's](steep-slope-form.md#what-else-moved) e_q and e_B figures are the reference's | **the hydrostatic reconstruction's to round-off** (1.4 × 10⁻¹⁵ m): in the three settled states every falling face's lower cell is deeper than the fall, so P_CN is zero | neither keeps a moving steady state: that is the face states' term, W199's, which neither changes |

The drop's figures run each case to steady by the drop page's criterion (no cell's depth changing by more than 10⁻⁶ d_c over a tick for 120 ticks, counted in ticks), every run carrying q to 10⁻⁴ below the riser; the bumps' differences are the transcription's after 300 s.

## The row's question: does a published mend replace the push?

**No published mend was read, so none can replace it.** On what could be read or derived:

1. **Chen and Noelle's first-order scheme, as implemented, does not do better than the push on W258's cases.** It is the push less a triangle (above): it leaves a thick sheet exactly where the hydrostatic reconstruction leaves it (11 % deep at 0.10 at 0.25 m), fails the 5 % bound at 0.37 at 0.25 m, and under a thin sheet its error grows as the cell shrinks, to 19 % at 6.25 cm, which no refinement order bounds. ADR-0086's first decision asks of a replacement that it do better on W258's cases; this does worse on all six sheets and the same on a lake and a shoreline.
2. **What it lends the push is support, not a replacement**: its one change to the hydrostatic reconstruction is a push on the higher cell, down the fall, of g h_H max(0, Δz − h_L), which is the push's film term exactly wherever the lower cell is shallower than the fall. A published scheme (as an implementation writes it) acts on the same water with the same force there.
3. **The riser is the published form's fault as well.** Uncapped, Chen and Noelle's form gives a film over a riser the uncapped push's 6.6 m/s a tick, so ADR-0086's cap answers a fault this form shares, and nothing read says the cap is wrong for it. At the drop's foot it lands nearer Rand than either form of the push (within 1 to 12 %), with the uncapped push's brink: the drop page's trade, with the cap or without, holds for it too.
4. **Bollermann and others' centred bed term** holds the sheet as the push does and reads a riser as a ramp as the push does; it is a scheme with a continuous bed and its own wet-dry reconstruction, not a face term the reference could take alone.
5. **Two texts could still change the answer, and neither was read**: Chen and Noelle's 2022 scheme, whose continuous bottom is written against the bottom reconstruction's artificial steps (the thin sheet's very cause, [steep-slope-form §3](steep-slope-form.md#the-reconstruction-under-a-thin-sheet)), and Xia and others' surface reconstruction, whose abstract claims the slope's source right as the depth vanishes.

**Recommendation**: the push stays, as ADR-0086 (proposed) has it; no pin moves; the published texts' reading stays open, now for three texts: Chen and Noelle (2017), their 2022 scheme, and Xia and others (2017).

## What would get the texts

All three exist as PDFs (the RWTH reports 440 and 517, the Loughborough and CORE copies of Xia and others), and the fetch tool returns a PDF as bytes that no tool a row may use turns into text. A row could read them if the owner put a text rendering of each where a row may read it, or allowed a tool that turns a PDF into text, or gave access to the publishers' full-text pages. That is the owner's to do or to decline.
