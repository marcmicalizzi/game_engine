# A clear coat over a surface, and what a sheen and an anisotropic highlight need

Roadmap R469, first stage (2026-12-25). **Built, its cases without a device run; nothing drawn yet.**
Of the three lobes the light model lacks, the coat is taken first, because its data already reaches
the importer and because a scene that states none is shown to draw what it drew. This page has what
was read, the form chosen, the bound it holds and how that is checked, and what the other two lobes
need. What a material and a reader do with the coat is [gfx](../subsystems/gfx.md), "A clear coat";
the switch is [renderer](../subsystems/renderer.md), "A clear coat".

## What a coat is, and what was read

A coat is a thin, colourless, smooth dielectric over another surface: lacquer on wood, varnish, the
finish on a painted body, a film of water on stone. It adds a second highlight, usually sharper than
the one under it, and it takes from the surface what it reflects. How far each source was read, and
its terms as found:

- **The glTF extension `KHR_materials_clearcoat`** (ratified), read whole as its README in the
  Khronos glTF repository. Copyright 2018–2020 The Khronos Group Inc.; its notice permits use and
  reproduction of the unmodified specification. A strength (`clearcoatFactor`, default 0, and 0 turns
  the coat off) and a roughness (default 0), each with a texture that multiplies it, and a normal
  texture of the coat's own; without one the coat takes no normal map even where the surface under it
  has one. The coat's reflectance is fixed at 4 % (an index of 1.5), its lobe is the core model's GGX.
  The specification layers it as a mix by the coat's Fresnel at n·v, and dims the emission by the
  same share. The coat is infinitely thin: no refraction, and no light scattered between the two
  layers. It gives the coat no colour and no absorption to state.
- **A. Conty Estevez and C. Kulla, "Production Friendly Microfacet Sheen BRDF"**, 2017, course notes,
  read as text; ACM's notice, personal and classroom use, © 2017 ACM. Its section on layering scales
  what is under a lobe by one less the lobe's *directional albedo*, after Kelemen and Szirmay-Kalos
  (2001, not read here), and takes the smaller of the two factors the eye's and the light's directions
  give. Some light is lost and none is gained.
- **"OpenPBR: Novel Features and Implementation Details"**, arXiv 2512.23696v2, CC BY 4.0, read
  except its Appendix F. The same albedo scaling by the eye's direction alone, which its authors say
  is not reciprocal; an absorbing coat's transmittance squared; the darkening of a base under a coat
  by light bounced between them; the roughening of the base's highlight seen through a rough coat; and
  the total internal reflection that appears where a coat's index exceeds its base's.
- **A. Weidlich and A. Wilkie, "Arbitrarily Layered Micro-Facet Surfaces"**, GRAPHITE 2007, read as
  text; no terms found on it. The fuller construction: the base is lit and seen along refracted
  directions through the coat's Fresnel transmittance, with Bouguer–Lambert–Beer absorption along the
  path and a term for what is reflected back inside.
- **A. Ngan, F. Durand and W. Matusik, "Experimental Validation of Analytical BRDF Models"**, the
  short version, read as text; no terms found on it. On measured isotropic materials, 26 with layered
  finishes were fitted again with two lobes, and for 14 of the 26 a second Cook–Torrance lobe lowered
  the error by more than a fifth. That is the measurement that says a second lobe is worth having.
- **B. Burley, "Physically Based Shading at Disney"**, 2012, course notes version 3, read as text; no
  terms found in what was read. An early two-lobe use of the same idea, whose coat takes nothing from
  the base and whose author says it is not a physically plausible microfacet lobe.

Not read, though they bear on it: Günther and others (2005) and Rump and others (2008) on measured car
paint, neither of which could be fetched. No listing of any source was followed; the formulas are
written from the engine's own lobe.

## The form chosen

The coat's lobe is the engine's: GGX, Smith height-correlated visibility and Schlick's Fresnel at v·h,
with F0 0.04 and F90 1, about its own normal, at its own roughness, times its strength c. What is
under it is scaled for each light by

1 − c · max(E(v), E(l)),

where E is the coat's directional albedo, 0.04 E1 + 0.96 B, from the fit of the engine's own lobe
([brdf energy fit](brdf-energy-fit.md)). The ambient is divided by the eye's side alone: the coat
returns c E(v) of the ambient the surface is given, and the surface and its emission keep the rest.

**Two departures from the extension's sample layering**, and why. It weighs by Fresnel at n·v, which
is what a perfectly smooth coat returns; at a roughness of 0.5 and a grazing view the lobe returns
less, and scaling by the lobe's own albedo takes from the base what the coat gives and no more. And it
uses the eye's direction alone; the larger of the two keeps the pair reciprocal and bounds it from the
light's side too, at the cost of a second evaluation of the fit for each light.

**The coat's normal** is the surface's interpolated normal without the normal map, as the extension
says where no coat normal texture is given. **The coat takes only the lights the surface takes**: a
light behind the mapped normal and in front of the coat's adds nothing, so no reader asks a light or a
shadow ray it did not ask before. That can only darken.

## The bound

Let A(v) be what the surface alone returns of a white sky towards v. Under the coat the whole returns

c E*(v) + ∫ (1 − c max(E(v), E(l))) f cos ≤ c E*(v) + (1 − c E(v)) A(v),

with E* the lobe's true integral. The fit is under that integral by at most 5·10⁻⁴, so the whole is at
most **max(1, A(v)) + 5·10⁻⁴**: a coat adds no light to a surface that does not already return more
than reaches it. It is not "at most one", because the engine's surface alone passes one at grazing
views, with or without a coat ([gfx](../subsystems/gfx.md), "A dielectric's own reflectance"; R386
mends that). Where the two normals are one the pair is reciprocal, so the light's side holds the same.
Where a normal map leans them apart only the eye's side is claimed: a mapped normal alone already
breaks the other.

`clear_coat_tests.cpp` holds it without a device: the shader's fit against `energy_fit.h`'s and
against the integral; a white furnace over dielectrics and metals, views to n·v 0.05, two strengths,
two coat roughnesses, the coat's normal in line and leaned 20 degrees; reciprocity over 64 pairs. Its
tolerance beside the bound is the furnace's sampling error, 0.01. Read on 2026-12-25 (`msvc-debug`):
the fit is under the integral by at most 2.1·10⁻⁴ and over it by at most 9.5·10⁻³, and no arrangement
of the furnace returned more than max(1, A(v)); the nearest was 1.5·10⁻⁴ under it.

**The path tracer's draw, where the two normals lean apart.** The coat's lobe is drawn about the
coat's normal, so at a grazing view it can send a direction under the coat's own plane that is still
over the leaned surface's. The path keeps it, so the mixture's density counts the coat's share there
too (`ggx_vndf_pdf_below`, as foliage's draw does). Left out, those draws weigh too much: by
quadrature, 0.0022, 0.0027 and 0.0035 of a white sky for the three surfaces the case holds, too
little for the furnace's 0.01 to show. The case compares the draw's mean with a quadrature of the
response, to 0.0007.

**How well the shader and the reference should agree.** The two write the same operations, one in
single and one in double precision, so what is expected is the shading cases' 2 of 255, and that is
what the device case asks on a coated sphere, for coat roughnesses of 0.2 and up. Below that a
highlight's edge crosses many codes a pixel, and the case does not claim it. The reference path tracer
has a case of its own (`reference lamps: a coated floor by the resolve, the path tracer and the
model`, `reference_lamps_tests.cpp`; written 2026-12-25, not yet run on a card): a dark dry floor under
a whole coat, a lamp's light on it by all three to 2 %, and what it returns of a white sky after one
bounce within 0.002 of the model's integral.

## What it leaves out

Each of these is a stage of its own, none is hidden in a constant:

- the three textures (strength, roughness, the coat's normal), and so an orange peel or a worn edge;
- a mirror ray in the coat: it reflects the ambient and the lights, not the scene;
- the darkening and saturation of a base by light bounced under the coat;
- a tint or an absorption in the coat, and an index other than 1.5;
- the change of the base's own reflectance under a coat rather than under air, and the widening of its
  highlight by a rough coat;
- a coat's glints: metallic flakes are another model;
- a coat, stochastic sampling and a detail map (roadmap R468) on one material. The material's record
  has two words the three need: the coat's, and the one the stochastic means use, which a coated
  material's detail map takes when it is free. So a coated material draws its detail, a stochastic one
  too, and one that is both draws no detail, which the load logs (`set_detail_map`). The coat is set
  first, since it says which word the detail takes. `detail_map_tests.cpp` holds each; R534 would end
  the refusal.

## What the other two need

**A cloth's sheen.** The importer records that a material states `KHR_materials_sheen` and reads
neither its colour nor its roughness, so it needs the two factors through the importer and the
container first, then a place in the material's record for four numbers. The published lobe is Conty
Estevez and Kulla's: a distribution in powers of the half vector's sine, (2 + 1/r) sin^(1/r) θ / 2π,
with a fitted shadowing term and a softened terminator. It layers by the same albedo scaling as this
page's coat, but by its own albedo, which `energy_fit.h`'s fit is not: a second integral and a second
fit.

**An anisotropic highlight.** The importer does not read `KHR_materials_anisotropy` at all. The lobe
needs a tangent at every reader, on a material with no normal map too; today a tangent frame is solved
for a normal map's sake, and the sampler's local frame is an arbitrary turn about the normal. So it
needs the frame carried to the lobe, GGX and Smith with two widths, a sampler that knows them, and a
strength and a turn in the record. Its albedo depends on the view's azimuth too, so any scaling by an
albedo needs another dimension or an argued mean. It is the largest of the three.
