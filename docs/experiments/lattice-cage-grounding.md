# A lattice cage from a closed mesh: what the method rests on (2026-12-23, roadmap C47)

The uniform cage [physics](../subsystems/physics.md#a-lattice-cage-from-a-closed-mesh) cuts from a mesh stands for a published way of giving a surface a body to simulate. This page is the source it follows, how far it and the others were read, the choices made where the source is silent, and what the first cages measured. No constant of the code is taken from a source: the cell comes from [ADR-0029](../adr/0029-deformable-volume-budgets.md)'s budget.

## The sources

| Source | Read | Licence of the text | What it gave |
|---|---|---|---|
| Müller, Teschner and Gross 2004, "Physically-Based Simulation of Objects Represented by Surface Meshes", Computer Graphics International (the first author's own copy, `publications/cgi2004.pdf` of the GitHub repository `matthias-research/pages`) | sections 1 to 5 whole, the stiffness matrix's appendix not | the publisher's; no text or number taken into the code | the method: below |
| Jacobson, Kavan and Sorkine-Hornung 2013, "Robust Inside-Outside Segmentation using Generalized Winding Numbers", ACM TOG 32(4) (citation details unchecked) | **owed**: a search's summary only, the publisher's and the authors' hosts could not be opened | – | nothing rests on it; that a closed surface's winding number is a whole number is argued below without it |
| Akenine-Möller 2001, "Fast 3D Triangle-Box Overlap Testing", Journal of Graphics Tools 6(1) (citation details unchecked) | **owed**: a search's summary only, for the same reason | – | the thirteen axes are the ones its summary lists; that they are enough is argued below without it |
| Edelsbrunner and Mücke 1990, "Simulation of Simplicity", ACM Transactions on Graphics 9(1) (citation details unchecked) | **owed**: not opened | – | the paper to hold the tie rule against; nothing is taken from it, and the rule is argued below |

**What Müller, Teschner and Gross do** (their section 2.1). The surface's axis-aligned bounding box is divided into cubes of one size h, and an element is made "for all cubes that either contain part of the surface mesh or lie completely inside the surface", with vertices shared between neighbours and an integer index an axis for each cube. Their section 3 gives the reason for keeping the cubes the surface runs through: every surface vertex then lies in some cube, so the drawn mesh is moved by interpolating that cube's eight corners. They name the method's limits themselves (section 5): one cube can hold small features that ought to move apart, and cubes of more than one size, in "a structure similar to an octtree", would answer both that and the element count. That is the adaptive stage (roadmap C78).

**Where the engine differs.** They give h and take the count that comes; here the count is the budget and h is found. They do not say how inside is decided. They solve hexahedra by finite elements; here a cube is six tetrahedra and its edges, the structure the solver already takes ([why six](../subsystems/physics.md#how-wide-one-cages-solve-can-go-and-why-it-is-not-the-worker-count)).

## The choices, and why each holds

**Which cells are kept.** A cell is kept when its open interior meets the solid: its centre is inside, or the surface passes through its open interior. The two together are exactly that, because an open cell is convex: if a point of it is in the solid and its centre is not, the line between them crosses the surface inside the cell. So the closed cells cover the solid and its surface, except surface with no solid behind it that lies exactly in a grid plane, which is in no open cell; the report counts the vertices that leaves out (`unheld_vertices`). A mesh in one piece gives cells in one piece, joined through faces, unless the mesh itself is joined only at an edge, at a corner or through a part of no thickness; `cell_groups` then says so. "Open" is what makes a box on the grid come out as itself rather than with a coat of cells round it.

**Inside is a crossing count with a sign, in integers.** Positions are put on a grid of at most 2^20 steps along the longest side, the same for every compiler, and each question after that is the sign of an integer that fits 64 bits. From a cell's centre along +x, crossings out through the surface count +1 and crossings in −1. For a closed surface that sum is the winding number, a whole number that does not depend on the ray, because moving a ray across an edge trades triangles that are run the two ways round it equally often, which is what the closed test checks. Any winding but 0 is inside.

**A ray through an edge or a corner is not a special case.** Where a sign is exactly 0 the centre is taken to stand a vanishing step off, e in y, e² in z and e³ in x, and the sign is the first of those terms that is not 0. The step is the same for every triangle, so the answer is that of one ray that meets no edge at all, and no crossing is counted twice or dropped. An octahedron, whose corners and edges lie on the centres' own rays, is held cell by cell to its closed form at every resolution the test reaches.

**Whether the surface enters a cell** is the separating-axis test for a triangle and a box: apart when some direction separates them, and for these two shapes the directions that need trying are the normals of the difference of the two, which are the box's three, the triangle's one, and the nine products of an edge of each. Touching counts as apart, for the reason above.

**The generalized winding number was not used**, although the tree has one ([tissue](../subsystems/tissue.md), private to that module, a sum of arctangents): it answers for meshes that are not closed, which are refused here, and it does so by a threshold on a float that the C library helps to compute.

**The search is not a bisection.** The particle count does not always grow with the resolution. A thin wheel on an axle, 1 m long, has 93 particles at four cells and 88 at five, 183 at six and 152 at seven, because an even number of cells puts the wheel across a grid plane and in two layers. So every resolution that could be the nearest is cut. What is looked for is the count nearest the target, over or under, among those whose `cage_size_verdict` is no worse than the target's own ([physics](../subsystems/physics.md#a-lattice-cage-from-a-closed-mesh) has the rule), so the limit on a count is the most that verdict allows, or, once there is a best, the last count that would still be nearer; the generator has no number of its own. Two bounds that only rise say when no finer resolution can be within that limit, and neither depends on what the limit is. The first, that R cells along the longest side are R + 1 planes of at least four particles, holds for a mesh in one piece, whose cells are then in every layer; for pieces with a gap between them, or a part of no thickness that no cell holds, a layer may be empty and the bound is not proved, so a finer resolution that comes nearer could be passed over. Pieces whose cells separate are refused.

## What the first cages measured

Counts, volumes and gaps, the same from Clang 18 (`linux-clang-debug`) and GCC 13 (`linux-gcc-release`), 2026-12-23. The sphere is 0.3 m in radius and the capsule the same with 0.7 m between its ends' centres. "Cage / mesh" is the kept cells' volume over the mesh's own (`cage_to_mesh_volume` in the report); "missed" is the part of the mesh's area farther than `min_feature`, 2 cm, from the cage's own surface.

| Shape | Target | Particles | Cells along | Cell | Cells: centre inside + surface only | Cage / mesh | Geometry allows | Missed | Worst gap |
|---|---|---|---|---|---|---|---|---|---|
| sphere | 64 | 64 | 3 | 20 cm | 19 + 8 | 1.92 | 10.1 | 79% | 12.1 cm |
| sphere | 256 | 208 | 5 | 12 cm | 81 + 36 | 1.80 | 4.9 | 80% | 9.3 cm |
| sphere | 800 | 613 | 8 | 7.5 cm | 280 + 128 | 1.53 | 3.0 | 78% | 6.2 cm |
| capsule | 64 | 45 | 4 | 32.5 cm | 16 + 0 | 1.77 | 14.0 | 96% | 13.8 cm |
| capsule | 256 | 225 | 8 | 16.3 cm | 80 + 48 | 1.77 | 5.1 | 96% | 14.0 cm |
| capsule | 800 | 654 | 13 | 10 cm | 360 + 76 | 1.41 | 3.0 | 63% | 8.8 cm |
| plate, 1 m × 1 m × 2 cm | 256 | 242 | 10 | 10 cm | 100 + 0 | 5.00 | – | 90% | 4.0 cm |

Every cage / mesh is held by the committed cases to the measured figure to the last bit, with no tolerance (the mesh's volume is an exact sum of integers, and the few roundings after it are the same on both compilers), so the table is what the cut gives and not a limit it stays under. The plate's is 4.99989 before it is rounded here, its thickness being a whole number of the grid's steps. "Geometry allows" is not a measured figure: it is only the most that keeping cells that meet the solid could give, the solid dilated by a cell's diagonal, √3 h, over the mesh. At 800 a hero and an ambient volume get the same cage, the ambient one with `cage_size_verdict`'s warning.

**What to take from it.** At the default target a uniform cage that contains a round body has 1.80 times the sphere's volume and 1.77 times the capsule's, and at 800 it has 1.53 and 1.41 times, because most of its outer cells are mostly empty. **Nothing may take the cage's volume as the body's: mass stays the mesh's.** Whatever sets the masses takes the density times the mesh's volume and shares it over the particles; the ratio is how many times too heavy a body weighed from its cells would be. This stage sets no body's mass (every particle's is 1). The outer particles are also what touches the floor, so a body on such a cage rests on the cage's corners and not on its own surface, by the worst gap at most. The cells whose centres are inside, alone, come within a quarter of a sphere's volume at the default and 5% at 800, but do not contain it. The adaptive stage is judged by the last two columns.

**Not measured**: the picture of a mesh bound to such a cage, which needs the binding, and any cost on a quiet machine.
