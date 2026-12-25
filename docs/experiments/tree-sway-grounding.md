# How a tree's stiffness, frequency and damping follow from its size and shape

Roadmap T148, its first step (2026-12-25). **Read and derived, nothing built, run or measured.** The
row gives an imported mesh a motion table: a pivot, an axis, a stiffness, a natural frequency and a
damping for each part. Where a file brings none, the build has to derive them from what a mesh does
have: a part's length, its base and tip radius, its level in the node tree, and whether it carries
leaves. This page says what published work supports for that, what it does not, and what the
engine's present sway is beside it. No number in the engine changes here.

Nothing below keys on a generator, a species list or an asset. "Read" means the text of the work
itself was read; a figure this page worked out is marked **derived**, with its steps.

## What the row needs answered

1. How often does a whole tree sway, from its height and its trunk's thickness?
2. How often does a branch, and how does that step from one level to the next?
3. How fast does the motion die away, with leaves and without?
4. What does the wood itself supply, and does beam theory then agree with the measured trees?
5. Where does a "part" stop being the honest model, and a weight per vertex start?
6. What of the wind's gusting reaches each size of part?
7. What rule follows for one part, inside what range, and what does it default to?

## The sources

| Source | Read at, and how | Terms as read | Used for |
|---|---|---|---|
| Dargahi, Newson and Moore (2020), "A Numerical Approach to Estimate Natural Frequency of Trees with Variable Properties", *Forests* 11, 915 | the publisher's page and PDF, [mdpi.com/1999-4907/11/9/915](https://www.mdpi.com/1999-4907/11/9/915) | CC BY 4.0 | the trunk regression (it restates Moore and Maguire's 2004 fit, and J. R. Moore is an author of both), the tapered beam, green moduli and densities of 13 species |
| Jackson et al. (2019), "An architectural understanding of natural sway frequencies in trees", *J. R. Soc. Interface* | the accepted manuscript at the university's repository, [discovery.ucl.ac.uk/10078184](https://discovery.ucl.ac.uk/10078184/1/) | none stated in the file | how well dbh/H² predicts, by group; leaves' effect on frequency and damping |
| Jackson et al. (2021), "The motion of trees in the wind: a data synthesis", *Biogeosciences* 18, 4059–4072 | the publisher's page and PDF, [bg.copernicus.org](https://bg.copernicus.org/articles/18/4059/2021/) | CC BY 4.0 | cantilever against pendulum, by group; no resonance seen. [The wind page](wind.md) already cites it |
| Rodriguez, de Langre and Moulia (2008), "A scaling law for the effects of architecture and allometry on tree vibration modes suggests a biological tuning to modal compartmentalization", *Am. J. Bot.* 95, 1523–1537 | the authors' laboratory's copy, [yakari.polytechnique.fr](https://yakari.polytechnique.fr/Django-pub/documents/rodriguez2008rp-1pp.pdf) | none stated in the text | branches: the scaling between levels, a walnut and a young pine |
| de Langre (2008), "Effects of Wind on Plants", *Annu. Rev. Fluid Mech.* 40, 141–168 | the author's laboratory's copy, [yakari.polytechnique.fr](https://yakari.polytechnique.fr/Django-pub/documents/delangre2008rp-1pp.pdf) | © Annual Reviews, all rights reserved | a typical damping ratio for trees; how a crown's loads enter a mode |
| Theckes, de Langre and Boutillon (2011), "Damping by branching: a bioinspiration from trees" | the authors' preprint, [arXiv 1106.1283](https://arxiv.org/abs/1106.1283) | none stated in the text | branches damping the trunk: a model, not a measured tree |
| USDA Forest Products Laboratory (2021), *Wood Handbook*, FPL-GTR-282, chapter 5 | the publisher's PDF, [research.fs.usda.gov](https://research.fs.usda.gov/download/treesearch/62244.pdf) | none stated in the chapter | green bending moduli and their spread |
| Gosselin (2019), "Mechanics of a Plant in Fluid Flow" | the author's preprint, [arXiv 1905.08055](https://arxiv.org/abs/1905.08055) | none stated in the text | read for leaf flutter; it gives no frequency, so no figure is taken |
| James et al. (2014), "Tree Biomechanics Literature Review: Dynamics", *Arboric. Urban For.* 40(1) | the society's journal page, its first 100,000 characters | © ISA, all rights reserved | no frequency or damping figure in what was read; none taken |

**Not opened, and pinning nothing**: Moore and Maguire (2004), the review behind the regression (the
publisher's server failed three times, the institution's copy refused), so its constants stand here
through its own author's later paper; Spatz and Theckes (2013) on damping in trees (refused); Milne
(1991) on Sitka spruce's swaying; Baker (1997) on limes (its abstract alone is open); Tadrist et al.
(2018) on foliage in wind (seen in search results only); Rich (1986) on palm stems and a university's
study of green coconut stem (neither answered); Miesbauer et al. on red maple (not at its address).

## What was found

### The whole tree

For a beam fixed at its foot and as wide as it is, frequency goes as thickness over length squared.
So the predictor everyone uses is dbh/H²: the trunk's diameter at 1.3 m over the height squared.

| Finding | Figures | Conditions |
|---|---|---|
| Conifers, a fitted line | f = 0.0948 + 3.4317 · D/H² Hz; for pines the slope is 0.7765 less, **2.6552**. D in **cm**, H in **m** | 602 trees of eight conifer species (Moore and Maguire 2004, not read: as given in Dargahi et al. 2020, equation 6) |
| How much of the scatter dbh/H² explains (adjusted R²) | conifers **0.77** (603 trees); temperate broadleaves in forest **0.32** (63); open-grown broadleaves 0.45 (59); tropical 0.09 (41); all 0.55 (765) | Jackson et al. 2019 |
| The same with 1/H beside it (R², log-log) | forest conifers 0.67 against 0.29 for 1/H; forest broadleaves 0.13 against **0.61**; open-grown broadleaves 0.55 against 0.67 | Jackson et al. 2021; 631, 111 and 89 trees |
| Open-grown broadleaves | about 0.5 Hz above other trees of their height | Jackson et al. 2021 |
| Leaf fall | a broadleaf sways **1.18 ± 0.12** times as fast out of leaf, from the leaves' mass; their damping by itself slows a mode by 0.4 % (derived, 1 − √(1 − ζ²) at 0.086) | four trees pulled and released, summer and winter; Jackson et al. 2019 |
| Wood stiffness and density added to dbh/H² | no better: R² 0.33 to 0.31 | 40 broadleaves; Jackson et al. 2019 |
| Architecture added | about 40 % more predictable | simulated broadleaves from laser scans; Jackson et al. 2019 |

**No readable source printed constants for broadleaves.** Two papers fit them and print only how good
the fits are. A broadleaf's line below is therefore beam theory with broadleaf wood, not a regression.
The scatter about the conifer line in hertz was not printed either, only its R².

### Branches and levels

Rodriguez et al. treat any piece of a tree, a branch with everything it bears, as a smaller tree. Its
first frequency goes as d/l² times √(E/ρ): d its base diameter, l the length of its axis from base to
farthest tip. The wood cancels between a branch and its own tree, which leaves geometry:

**f_branch = f_tree · (d_b/l_b²) / (d_t/l_t²)**

Written by level, with D ∝ L^β and a the ratio of a child's cross-section to its parent's, one step
multiplies the frequency by a^((β − 2)/(2β)).

| Tree | β | a | Step a level (derived from β and a) | What their model or test gave |
|---|---|---|---|---|
| The idealised tree | 1.5 | 0.5 | 1.12 | |
| Walnut, 7.9 m, dbh 18 cm, 20 years | 1.37 | 0.25 | **1.38** | modelled: trunk 1.40 Hz, main branches 1.80–2.12, the next 2.27–2.56 |
| Maritime pine, 2.6 m, 5.6 cm through at 13 cm, 4 years, its laterals | 1.38 | 0.038 | **2.08** | first mode modelled 1.08 Hz, measured 1.13 (an earlier study's test, as they give it); modelled branches 1.42–2.72 |
| The same pine along its leader | 1.38 | 0.74 | 1.07 | |

**These are models, not tests**: finite elements over two digitised trees without leaves or needles,
the walnut's wood estimated from a formula. The pine's 0.038 is a fit its authors call very poor, so
2.08 is the weakest figure here. The walnut checks the rule against its model: 1.40 × 1.375 = 1.93
and × 1.375 again = 2.65 (derived), for bands of 1.80–2.12 and 2.27–2.56. The first 25 modes lay
between 1.4 and 2.6 Hz in the walnut and between 1 and 2.8 Hz in the pine. The step is small, so a tree's big branches sway *near*
its trunk's frequency and not far above it.

What a mesh lets one read: d and l straight from the geometry, so the level is needed only where a
mesh gives no radius. **l is the whole axis to its farthest tip, not the length of one node.** A limb
a modeller split into four nodes is still one limb, and four short lengths would each give a
frequency many times too high.

No readable source gave a measured frequency for a single branch still on its tree.

### Damping

| What | Damping ratio | Source and conditions |
|---|---|---|
| Broadleaves in leaf | **0.086 ± 0.022** | pull and release, two sycamores, an ash, a birch; Jackson et al. 2019 |
| The same trees bare | **0.039 ± 0.013** | the same |
| The leaves' share | 0.047 ± 0.025, about half | the same |
| Trees, typical | 0.10 | de Langre 2008, citing Watt et al. 2005 |
| Branches taking the trunk's motion | up to about 0.03, larger the larger the swing | a two-level model; best when a branch's frequency is about twice the trunk's; Theckes et al. 2011 |

Two cautions. Jackson et al.'s 2019 abstract says leaves lower the damping ratio, where its own test
says they double it; the test, with its figures, is what is taken. And de Langre calls damping the
least known of these parameters, which this table bears out: the only split between bare wood and
leaves read here rests on four trees, all broadleaves, each swaying whole. For a conifer, for a
branch or a twig, and in any wind, 0.086 and 0.039 are defaults this page chooses, not findings.

**The change with wind speed was not found as a figure.** It can be derived for drag that goes as U²:
a mode's drag damping is ρ C_d A φ² U / (2 m ω), with φ the mode's height at the load. For the 20 m
conifer below in 5 m/s (C_d 0.47 from [the wind page](wind.md); a 28 m² crown, this page's assumption;
φ 0.24, modal mass 42 kg, 0.278 Hz), that is 1.2 · 0.47 · 28 · 5 · 0.24² / (2 · 42.1 · 1.75) = 0.031
(derived), of the order of the leaves' measured share. It would grow with U while drag goes as U² and
stop growing once the crown streamlines and drag goes as U. A shape, not a measurement.

### Green wood

| Group | Green bending modulus, GPa | Density with it, kg/m³ | Source |
|---|---|---|---|
| Conifers, eight species | mean **7.77** (6.23 Norway spruce to 9.83 Douglas-fir) | 551 (410–700) | Dargahi et al. 2020, table 1 |
| Broadleaves, five species | mean **10.54** (9.6 red maple to 11.7 lime) | 586 (524–665) | the same |
| Softwoods, all 47 green rows | mean **8.1** (4.4 northern white cedar to 11.0 longleaf pine) (mean derived) | | Wood Handbook, table 5-3a |
| Hardwoods, all 66 green rows | mean **8.7** (5.2 balsam poplar to 12.8 black locust) (mean derived) | | the same |
| Spread within a species | coefficient of variation 22 % | 10 % (specific gravity) | the same, table 5-6 |
| Palms, bamboo | **not found readable** | | |

"Hardwood" and "softwood" are not stiff and soft here: over the handbook's rows the two means differ
by 7 %, and either range spans more than a factor of two. The densities in the first two rows are
lighter than a living stem with its sap ([the profile audit](tree-profile-audit.md) has 433–1,009
kg/m³ for green wood). They belong to their paper's λ below, and are not to be swapped alone.

This tree already holds two neighbours, unchanged: green white oak at 8.6 GPa and a climber's stem at
0.8 to 3.1 GPa ([ivy](ivy-stem-mechanics.md)).

### Leaves and twigs

No readable source gave a leaf's or a petiole's flutter in hertz with the wind speed it starts at.
[The leaf page](leaf-faces-and-reconfiguration-grounding.md) holds a few figures read in search
summaries, aspen at 3–5 Hz in 2–4 m/s among them, and says that they pin nothing; they pin nothing
here either.

The beam rule still says where parts stop paying. A 0.5 m twig 8 mm thick comes out at 12 Hz
(derived), past the 0–10 Hz in which Rodriguez et al. take the wind to act on trees. Beyond there the
gusts have almost nothing left to give a part's own sway. So a **bend weight per vertex on its
branch**, with a flutter that is the engine's own choice, is the honest model for leaves, petioles
and twigs under about half a metre. A leaf's flutter comes from the air going round it and not from
the gusts (the leaf page has the works that say so, known by title and summary), so the beam rule
must not be read as its frequency.

### What the wind supplies

[The wind page](wind.md)'s spectrum (Kaimal, at 10 m, length scale 56.7 m) leaves this share of the
gusts' variance above a frequency, (1 + 6 f L/U)^(−2/3) (derived):

| Wind | above 0.1 Hz | above 0.3 Hz | above 0.5 Hz | above 1.5 Hz | above 3 Hz |
|---|---|---|---|---|---|
| 5 m/s | 0.25 | 0.13 | 0.09 | 0.05 | 0.03 |
| 10 m/s | 0.37 | 0.20 | 0.15 | 0.07 | 0.05 |
| 20 m/s | 0.52 | 0.30 | 0.22 | 0.11 | 0.07 |

- **A tall trunk (0.2–0.5 Hz)** stands inside the gusts' band: it follows most of a gust as if
  slowly pushed, with a sway of its own on top.
- **Limbs and small trees (1–3 Hz)** have 3 to 15 % of the variance above them. They lean with the
  gust as it is at that moment, and shiver a little at their own frequency.
- **Twigs (over 5 Hz)** follow the wind, and their motion is their branch's.

By the standard estimate for a lightly damped mode (no source was read for it), its own sway over the gusts' slow push is at most
√(π/(4ζ) · f S/σ²): 0.8 for a 0.31 Hz trunk with ζ 0.10 at 5 m/s, 0.5 for a 1.6 Hz tree with ζ 0.086
(derived, for a gust that covers the whole crown at once, so an upper bound). Measured trees show
less: Jackson et al. 2021 find no added amplification from medium to high wind, and cite Scots pines
whose swaying share falls as the wind rises.

## The two routes compared, on two trees

**The regression** needs dbh and H. **Beam theory** needs those with E, ρ and the crown's mass, and
comes in two forms:

- *closed*: f = λ²/(8π) · √(E/ρ) · D/H², D in metres, with λ = 1.5, which Dargahi et al. assume for
  a tree with its crown (a bare uniform post is 1.875; they assume 2.5 for debranched conifers). Over
  their field trees it agreed well for conifers with full crowns (concordance 0.79) and **poorly for
  broadleaves with full crowns (under 0.3)**, which they lay mostly to the limes in their data;
- *integrated*: the tapered stem with its crown's mass hung on it, solved for its first mode (this
  page's own arithmetic; it returns 1.875 for a uniform post and 2.95 for a bare cone, as it must).

**A 20 m conifer**, dbh 25 cm, D/H² = 25/400 = 0.0625.

| Route | Steps | f, Hz |
|---|---|---|
| Regression | 0.0948 + 3.4317 × 0.0625 | **0.309** |
| Regression, a pine | 0.0948 + 2.6552 × 0.0625 | 0.261 |
| Beam, closed | λ²/(8π) = 0.0895; √(7.77e9/551) = 3,755; product **336** m/s; × 0.25/400 | 0.210 |
| Beam, integrated | base 26.5 cm, taper 0.85, 800 kg/m³ with sap, crown 0.31 of the stem's mass over the upper half | 0.278 (0.248 at 6.2 GPa, 0.312 at 9.8) |

The closed beam's slope, 3.36 with D in cm, is about 2 % under the regression's 3.43. The gap between
them is the regression's intercept, which matters most for a tall thin tree: the closed beam gives
0.68 of the regression here, the integrated one 0.90.

Three things that 2 % does not say:

- **λ = 1.5 was assumed, not measured**, and their field trees come in part from the review the
  regression is in, so the agreement is no independent test. The same paper gives a value estimated from Sitka spruces, 2.08 ±
  0.06 (Milne 1991, not read: as given there), and 2.08 for 1.5 would raise the constant 1.9 times
  (derived). What density and diameter went with it is not said.
- **Their formula's section is the stem's base**, and the text read does not say which diameter its
  field comparison used. This page puts in D at 1.3 m, as the fitted line does. The base's diameter
  gives 6 % more on this tree (0.222 Hz) and 20 % more on the next (1.90 Hz) (derived).
- **The density is lighter than living wood's** (551 kg/m³): with 800 the constant would lose 17 %
  (derived).

**A 6 m broadleaf of open form**, dbh 15 cm, D/H² = 15/36 = 0.417.

| Route | Steps | f, Hz |
|---|---|---|
| Regression | none read for broadleaves; the conifers' line, outside its group | (1.52) |
| Beam, closed | √(10.54e9/585.6) = 4,242; × 0.0895 = **380** m/s; × 0.15/36 | **1.58** |
| Beam, integrated | base 18 cm, taper 0.76, 8.6 GPa, 900 kg/m³; crown 0.26, 1 or 2 times the stem's mass over the upper 0.6 | 2.35, 1.44, 1.06 |

The crown's mass alone moves this tree by a factor of 2.2. That is likely a part of the broadleaves'
scatter, and it is a thing no mesh states.

**Two outside checks of the closed beam.** Rodriguez et al.'s walnut (7.9 m, 18 cm) gives 380 ×
0.18/62.4 = 1.10 Hz against their 1.40, low by a fifth; theirs is a model without leaves, and with
the 1.18 for a bare tree it is 1.29, low by 8 %. Their young pine (2.6 m, 5.6 cm) gives 2.78 Hz with
the group's wood, and the pines' regression 2.29, against 1.13 measured: **both are more than twice
too fast on a sapling**, whose wood was 1.12 GPa and not 7.8. Below the data's smallest tree (about
6 m, 7 cm) it does better to take that tree's frequency and let it rise as 1/√H, the idealised
allometry's rate: 0.762 × √(6/2.6) = 1.16 Hz by the general slope, which is what a rule that is not
told it has a pine would give, and 0.611 × √(6/2.6) = 0.93 by the pines' own (derived; one tree, a
check and not a fit).

| Model | Asks for | Right | Wrong | Cost |
|---|---|---|---|---|
| Regression on dbh/H² | H, dbh | conifers in forest, 0.77 of the scatter | broadleaves; saplings | a line |
| 1/H alone | H | forest broadleaves, 0.61 | conifers; blind to thickness; no constant printed | a line |
| Closed beam | H, dbh, group | the conifers' slope to about 2 %, its λ assumed; the walnut to about a fifth | tall thin conifers (low by a third); single broadleaves in leaf (concordance under 0.3); saplings | a line |
| Integrated beam | also the crown's mass and place | any shape, were the mass known | the mass is a guess | a small solve a part, at build |
| Scaling from the tree to a branch | d and l of both | a walnut's two levels to about 10 % | a young pine's: 60–75 % of its modelled modes fell inside the law's bands | a ratio |

**For a trunk**, the regression is the better supported where it applies, a conifer of measured size:
it is the measurement. For a broadleaf's trunk the closed beam stands in, with the weaker warrant.
**For a branch** no regression exists here, and the scaling ratio is the only route with a check, if
only against a model.

## What the engine has today

Facts, at `ddf1fedf4`.

| What | Where | Today |
|---|---|---|
| A part's own frequency | `systems/renderer/include/systems/renderer/flora_motion.h:82`, `systems/renderer/src/flora_motion.cpp:680` | 0.9/√length Hz, length at least 0.25 m; the same for every species, class and radius |
| Its stiffness | `domain/geometry/include/domain/geometry/flora_species.h:102` | four compliances a species, in radians of lean at a 5 m/s mean: trunk, limb, twig, leaf; [flora](../subsystems/flora.md) says they were chosen by eye |
| Its damping | | none: the pose is a function of the clock, not a state |
| The gust | `systems/renderer/src/flora_motion.cpp:633` | two sines, 0.13 and 0.31 Hz |
| A step of the mean wind | `systems/renderer/include/systems/renderer/scene_wind.h:242` | critically damped at 0.3 Hz, "the engine's choice" |
| A mesh's parts | `domain/geometry/include/domain/geometry/cluster_file.h:444`, `:628` | pivot, direction, length, parent; base and tip radius and flags in a second section |

### How the present numbers compare

**Frequency: the form is right and the constant is a very thin tree's.** With D ∝ L^1.5, the
idealised allometry, D/L² is 1/√L, which is the engine's form. But 0.9 is what 380 · D/L² gives for
D = 0.0024 · L^1.5 (derived): a trunk 21 cm through at 20 m, 3.5 cm at 6 m. The engine's own trees are
stouter, so by the rules below their trunks sway too slowly. Heights and radii are
[the profile audit](tree-profile-audit.md)'s; the diameter at 1.3 m is taken with the group's taper
(derived). The engine's frequency is of the trunk's **part**, which in a conifer runs to the tip and
in a broadleaf stops at its last limb: its length here is worked out from the solver's own fractions
(`domain/flora/src/species.cpp:426`, `domain/flora/src/broadleaf.cpp:96`,
`domain/flora/src/axis_taper.cpp:92`) for an upright trunk, and no tree was built to read it off:

| Profile | H, m | D at 1.3 m, m | Rule, Hz | Trunk's part, m | Engine, Hz | Rule / engine |
|---|---|---|---|---|---|---|
| maple | 18 | 0.64 | 0.75 | 10.8 | 0.27 | 2.8 |
| oak | 16 | 0.86 | 1.28 | 9.8 | 0.29 | 4.5 |
| elm | 20 | 0.86 | 0.81 | 10.4 | 0.28 | 2.9 |
| walnut | 18 | 0.72 | 0.84 | 12.7 | 0.25 | 3.3 |
| beech | 18 | 0.76 | 0.89 | 15.6 | 0.23 | 3.9 |
| ash | 20 | 0.68 | 0.65 | 17.0 | 0.22 | 3.0 |
| pine | 24 | 0.76 | 0.45 | 24 | 0.18 | 2.4 |
| spruce | 20 | 0.64 | 0.65 | 20 | 0.20 | 3.2 |
| cedar | 24 | 1.05 | 0.72 | 24 | 0.18 | 3.9 |
| juniper | 10 | 0.39 | 1.44 | 10 | 0.28 | 5.1 |

The six broadleaves' rule is the closed beam, the weaker of the two. The four conifers' is the
regression, taken a long way along its line: their D/H² is 2.1 to 6.3 times that of the 20 m tree
above (derived), and the fit's own range of D/H² was not read. The two worked trees, which are thinner, taken as one part their whole height, differ by 1.5 (the conifer: 0.309
against 0.201) and 4.3 (the broadleaf: 1.58 against 0.37).

**Lean: the right order for a thin conifer; for a stout tree too soft by about an order of magnitude,
on assumed loads.** A crown pushed at 0.6 of the height leans by the load over the stiffness in the
rules below. The load is ½ · 1.2 · 25 · C_d · A at 5 m/s, and **neither C_d nor A is known here**:

- A, the crown's area, is this page's assumption: 28 m² for both conifers, 12.6 m² for the broadleaf.
- C_d is the top of the wind page's ranges, 0.47 conifer and 0.22 hardwood. That page read them in
  search excerpts, and they are for 20 m/s on the still-air area. By its own laws of drag against
  speed (U^1.32 and U^1.1) the figure at 5 m/s would be 2.6 and 3.5 times as large (derived).

| Tree | Stiffness, N·m/rad | Load, N | Lean, rad | Engine's trunk, rad | Engine / derived | Over a fair range of loads |
|---|---|---|---|---|---|---|
| 20 m conifer, base 26 cm | 2.3e5 | 197 | 0.010 | 0.008 | 0.8 | 0.2 to 1.5 |
| 20 m spruce profile, base 68 cm | 1.0e7 | 197 | 0.00024 | 0.008 | 34 | 4 to 70 |
| 6 m broadleaf, base 18 cm | 2.0e5 | 42 | 0.00075 | 0.006 | 8 | 2 to 16 |

The range's high end is half the area. Its low end is the 5 m/s coefficient; for the spruce the
62 m² its profile's crown would cover as a solid cone (3.8 m out at the foot of the crown's 16.4 m);
and the tip's lean in place of the lean where the load is, 1.4 times as much, since the engine turns
the whole trunk by its angle (all derived). So 34 is one pick inside a range whose ends are nearly
twenty times apart, and "an order of magnitude" is as much as it says.

What does not rest on a load: stiffness goes as the fourth power of the radius, so under the same
wind the stout conifer leans 44 times less than the thin one of its height, and one compliance a
species cannot hold for both. Whether a stout tree *should* be seen to stand as still as this says is
a question of look, and stays open.

**The 0.3 Hz lag** is the 20 m conifer's frequency to within 3 %, so the choice is sound for a forest
conifer, though a step meets it critically damped where a real tree's ζ is nearer 0.1.

## What the engine should take

For one part: axis length l to its farthest tip (m), base diameter d (m), tip-to-base ratio of
diameters t, the tree's height H and its trunk's diameter D at 1.3 m, and whether it carries leaves.

| Quantity | Rule | Source | Valid for | Outside it |
|---|---|---|---|---|
| Trunk frequency, needle-leaved | 0.0948 + 343.17 · D/H² (D in m) | the regression | H 6–35 m, D 0.07–0.83 m, the range of the later paper's 703 trees; the fit's own range was not read | D held to its range; past either end of H, the value at that end × √(H_end/H) |
| Trunk frequency, any other | 380 · D/H² | closed beam, broadleaf wood | the same, on weaker warrant | the same; bare of leaves × 1.18 |
| Branch frequency | trunk's · (d/l²)/(D/H²) | Rodriguez et al. 2008 | levels 1–3, checked on two modelled trees | not under the trunk's own; not over 10 Hz; both the engine's choice |
| Branch with no radius | trunk's · 1.38 a level; 2.08 for a whorled conifer's laterals | the same, one modelled tree each | levels 1–3 | the same clamps |
| Damping ratio | 0.086 with leaves or needles, 0.039 without | Jackson et al. 2019 | whole broadleaves, four of them, pulled and let go; for a conifer, a branch or a twig a chosen default | 0.03 to 0.15, the engine's choice |
| Stiffness, torque (N·m) over lean (rad) | 3 E I₀ r / h, for a load at h = 0.6 l; I₀ = π d⁴/64; r = 1 − 0.6 (1 − t), a pure number, the diameter at the load over the base's | beam theory, exact for a linear taper (derived); 0.6 is this page's choice | a slender part of solid wood | d held at 4 mm or more, the engine's choice |
| Green modulus E | 7.8 GPa needle-leaved, 8.6 GPa other | the tables above | temperate trees | no palm or bamboo figure: keep the present compliance |
| Parts under 0.5 m, and leaves | no part: a bend weight on the branch | the 10 Hz line above | | |

In four lines: **the trunk from the regression or 380 · D/H²; a branch from the trunk by the ratio of
d/l²; damping 0.086 in leaf and 0.039 bare; stiffness from the radius to the fourth power.**

**The stiffness and the frequency are two answers, and one does not give the other back.** The
stiffness says how far a part leans under a load, the frequency how often it swings. A rigid part
hinged at its foot on that spring, with its own mass and crown, would swing at √(K/J)/2π: 0.365 Hz for
the 20 m conifer (J 43,500 kg·m²) where the bending beam gives 0.278 and the rule 0.309, and 1.4 to
2.8 Hz for the 6 m broadleaf where the beam gives 1.06 to 2.35 (derived). So a table carries both
numbers, and a solver that wants them to agree takes its inertia as K/(2πf)², not from the mass.

8.6 GPa for a broadleaf is the handbook's white oak, beside its 8.7 mean and under the five-species
10.5. The 380 keeps its own wood and density, since λ = 1.5 was used with them.

**What no mesh can say, and the default.** Species: needle-leaved or not, from a declared hint,
otherwise "any other". Moisture: green. The crown's mass: inside λ, never asked for. Rot, hollow
stems and give at the roots: none. Whether a mesh's units and radii are honest: the clamps.

### Values a test could pin

All derived, from the rules above and nothing else.

| Part | Steps | Expected |
|---|---|---|
| Conifer, 20 m, 25 cm | 0.0948 + 3.4317 × 0.0625 | 0.309 Hz |
| Conifer, 30 m, 40 cm | 0.0948 + 3.4317 × 40/900 | 0.247 Hz |
| Conifer, 10 m, 12 cm | 0.0948 + 3.4317 × 0.12 | 0.507 Hz |
| Broadleaf, 6 m, 15 cm | 380 × 0.15/36 | 1.58 Hz in leaf, 1.87 bare |
| Broadleaf, 15 m, 30 cm | 380 × 0.30/225 | 0.507 Hz |
| Its limb, 4 m, 10 cm | 0.507 × (0.10/16)/(0.30/225) | 2.38 Hz |
| Its branch, 1.5 m, 3 cm | 0.507 × (0.03/2.25)/(0.30/225) | 5.07 Hz |
| Its twig, 0.5 m, 8 mm | 0.507 × (0.008/0.25)/(0.30/225) = 12.2 | held at 10 Hz |
| The limb's stiffness, tip 0.24 of base | 3 × 8.6e9 × 4.91e−6 × 0.544 / 2.4 | 2.87e4 N·m/rad |

## What is not known

- **A broadleaf's own constants**: fitted twice and printed in neither text read. Their data or
  supplements are the first thing a second reading should seek; then 380 is confirmed or replaced.
- **A single branch's measured frequency and damping**, with leaves and without.
- **How damping changes with wind speed**, as a measurement, and any figure for conifers on their
  own: the rule gives them the broadleaves' until one is read. Spatz and Theckes (2013) and Moore and
  Maguire (2004) are where to look.
- **The shares** of damping between wood, drag and crowns touching, past the leaves' half.
- **Leaf and petiole flutter**: its frequency, and the wind it starts in.
- **Palms and bamboo**: no green modulus read; a palm's fronds are not branches of this scaling. The
  "any other" line would give their stems a frequency with no warrant at all.
- **Trees under about 6 m or over 35 m**: both routes failed by more than two on the only sapling
  checked, and the 1/√H carried past the ends rests on that one tree below and on none above.
- **A crown's area and its drag coefficient in a light wind**, without which no lean here is better
  than its order of magnitude.

**A question for the project's owner: should the engine's stout trees sway faster and lean less?** The
rules above would have the ten profiles' trunks sway 2.4 to 5.1 times as fast as now. For the four
conifers that rests on a measured line, taken to stouter trees than the one worked here; for the six
broadleaves on beam theory that did poorly against broadleaves in leaf. They would also have a
stout one lean less by about an order of magnitude, on loads this page assumed. Today's motion was chosen by eye. A
picture of both, side by side, decides, and no number moves before it.
