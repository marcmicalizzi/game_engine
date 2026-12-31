# Exact arithmetic in shaders

Roadmap R237, 2026-12-22, its modules compiled and read 2026-12-23 (no device: what a driver does with them is the card's cases' to say; the keep key's is green on an RTX 5090, the same day). The rule that follows from it is in [gfx](../subsystems/gfx.md), "Exact arithmetic".

Some computations have to come out the same in two places: in two shaders, or in a shader and its CPU mirror. This page says what a compiled shader can promise about that, how the tree asks for it, and which computations claim it.

## What NoContraction promises, and what it does not

Vulkan calls an add, a subtract and a multiply correctly rounded, and lets an implementation rearrange them unless told otherwise. Four things can then make two compilations of one expression differ:

| Freedom | Closed by |
|---|---|
| A product and a sum fused into one rounding | `NoContraction` on the operation |
| A chain reassociated, or a common factor taken out | `NoContraction` on the operation |
| Which way a rounding goes | the execution mode `RoundingModeRTE`, which no shader here declares |
| A denormal flushed to zero | the execution mode `DenormPreserve`, which no shader here declares |

SPIR-V's own text for the decoration covers both of the first two: the operation is not merged with another, and "such operations are not allowed to reassociate" ([specification](https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html)). Vulkan names it as the way to stop a rearrangement of an operation. The same appendix leaves the rounding's direction to the implementation where no mode is declared, and lets it flush a denormal ([Vulkan environment for SPIR-V](https://docs.vulkan.org/spec/latest/appendices/spirvenv.html)).

So a decorated module fixes **the operations and their order**. That the bits then equal the CPU's is a fact about a device, and it is held on each card by a test that compares them. A division and a square root are not correctly rounded in Vulkan, so no decoration makes two devices agree on one.

## The roads, and the one taken

| Road | What it does at the pinned Slang, 2026.17.1 | Where it is used |
|---|---|---|
| The keyword `precise` | Nothing: direct SPIR-V emission writes no decoration for it ([issue 12198](https://github.com/shader-slang/slang/issues/12198)). spirv-opt may then rearrange the expression before a driver sees it | still written in the places the table below names |
| `-fp-mode precise` | Decorates every add, subtract, multiply and divide of a module, about 12 bytes each; a `dot` stays bare. Documented as disabling optimizations that could change a result, and counted here ([W175](water-step-on-the-card.md)) | [water_live](../subsystems/water_live.md) and [particles](../subsystems/particles.md), which are exact throughout |
| `exact.slang` | One decorated operation a call, through Slang's inline SPIR-V | the computations below that say so |

The keyword is honoured from a later release on, for values inside one function ([pull request 12208](https://github.com/shader-slang/slang/pull/12208), merged 2026-09-23); calls, struct members and dots are [still open](https://github.com/shader-slang/slang/issues/13324). On such a release `exact.slang` may be unnecessary, and every `precise` left in the tree starts to forbid what it only asked for.

Not the mode for the whole tree, nor for a resolve module: it would refuse the driver every fused multiply-add of a shading model that nothing compares to the bit. That cost is not measured.

Inline SPIR-V is what Slang calls an internal compiler feature, open to change between releases. Its guide shows a block's own `%name`, and an issue shows an `OpDecorate` on a Slang value; no page shows the two together. The pinned release takes them together: the probe's six operations each come out decorated, through `-O2`, and its two operations under the bare keyword do not. The probe's case in `exact_arithmetic_tests.cpp` holds it.

## What claims to be exact

| What | What it must agree with | What holds its operations |
|---|---|---|
| `keep_key` (`clas_records.slang`) | `gfx::rt_keep_key` on the CPU | `exact.slang`, but for the place it starts from, the next line |
| `relative_axis`, `instance_from_eye` (`scene.slang`) | `engine::relative`, and itself in every pass | the keyword, so nothing but the driver. Fusing cannot move it (a cell's difference times 64 is exact, so one rounding is the same as two); reassociating could |
| `field_rests` (`field_rest.slang`) | itself, in the pool's allocator and the records passes | the keyword. The rest distance's margin keeps the picture through a disagreement, and not a shadow: a caster the pool put at rest and the records did not is left out of that frame |
| `gi_axis_mm` (`gi_cache.slang`) | `gfx::gi_axis_mm` | the keyword; a disagreement is the neighbouring cell for a point on a millimetre's edge |
| `display_stored`, `display_dithered` (`display.slang`) | `display.h` | the keyword; a disagreement is the neighbouring code for a value within a rounding of an edge |
| `edge_between`'s depth differences and the break's (`systems/renderer/shaders/edge_filter.slang`) | `edge_between` (`edge_filter.h`), within a rounding its drawn case allows for and not to the bit | `exact.slang` on those five subtractions; the divisions and the crease are the driver's. Taking the common divisor out would round at the depths' size. No case reads the module for the decoration yet, only the drawn ones would show it missing |
| `light_cap_weight` (`visibility_resolve.slang`) | itself, in the walk that ranks and the walk that fills | the keyword, and its dots would stay bare under a release that honours it; a light on the cut may change sides and is still added once |
| `terrain_uv_offset` (`scene.slang`) | `gfx::terrain_uv_offset` | the keyword; its terms are whole millimetres, so its sum is exact within 16.7 km |
| `water_step.slang`, `water_fall.slang`, `water_fall_toe.slang` | the same bytes on every device, which is not shown yet | `-fp-mode precise` |
| `water_tiles.slang` | `water_live::read_tile` on the CPU (`systems/water_live/src/tile_table.cpp`) | `-fp-mode precise`; `water_live_tests.cpp` reads the module, `device_tiles_tests.cpp` compares the bits, not yet run on a card (2026-12-27) |
| `particle_step.slang` | `particles::step_particle` on the CPU (`systems/particles/src/kernel.cpp`) | `-fp-mode precise`; `kernel_tests.cpp` reads the module, `device_particles_tests.cpp` compares the bytes, not yet on any card |

## What the test reads

`exact_arithmetic_tests.cpp` opens no device. For an entry that claims exactness it asks four things of the compiled module: that at least the source's number of operations carries the decoration, that no undecorated operation feeds a decorated one, that none takes a decorated one's result, and that the entry is one function, since a value is not followed through a call. It takes its modules from the build's own `shaders/manifest.json` by their entries' names, so a new variant of the records is read without being listed. It walks `domain/gfx`'s modules only.

It also holds that `precise` alone still marks nothing, so the Slang release that changes that fails a case; and that such a module does not declare `SPV_KHR_float_controls2`, because a user reports NVIDIA drivers fusing decorated operations in a module that does ([the report](https://forums.developer.nvidia.com/t/vulkan-nocontraction-results-change-when-a-module-declares-floatcontrols2-minimal-repro/389032), one user's, with no answer from the vendor seen).

What it cannot show is that a driver obeys. The cases that compare bits on the card do: "clas records: past the capacity the cut keeps what rt_keep keeps" for the key, `world_eye_tests.cpp` for the place.
