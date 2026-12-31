# The test device profile

`ENGINE_GFX_TEST_DEVICE` makes a run test a weaker card than the one it has. The device each case
opens lacks what the profile removes, so the renderer resolves its settings, builds its pipelines
and refuses what it refuses as it would on that card. What the profiles are, and what gfx's own suite
does under each, is in [gfx](../subsystems/gfx.md); the table is `gfx::test_profile_overrides`
(`domain/gfx/test_profile.h`) and nowhere else.

It reaches a case only where the case asks for it. A case that made `gfx::DeviceOptions{}` of its own
ran on the card as it is, and the run called the result the lower tier's. That was the state of 85
places in 25 test files on 2026-12-23, `systems/water`'s pictures most of them (roadmap T317), and
nothing would have stopped the next one, so a lint rule now does.

## How a test opens its device

| Where the test is | It opens with |
|---|---|
| `domain/gfx/tests` | `gfx_test::open_device(device)`, or with options of the case's: `gfx_test::open_device(device, options)` (`raster_path.h`) |
| `systems/renderer/tests`, `systems/water/tests` | `device.create(renderer_test::device_options(), &error)` (`<test_device.h>`) |
| `systems/water_live/tests` | its own `water_live_test_device.h` |
| `systems/particles/tests` | `open_device` of `device_particles_tests.cpp` |
| anywhere else whose target links gfx | `test::open_device(device, error)` (`<test_gpu_device.h>`, in `tests/support`) |
| a case that compares this card with the lower tier in one run | `options.overrides = gfx::test_profile_overrides("titanxp")` for the second device, or those rows added to the profile's |

Each fails the case, rather than skipping it, when a profile was asked for and yielded no device.
`test::open_device` also holds the device it opened to lack every row the profile removes.

A program a test *starts* reads the same variable through `gfx::test_device_overrides()`, which
answers only under a live test run; a host that does not call it opens the card as it is, and no rule
sees that. `engine-editor` does not yet (roadmap T439).

## The rule

`tools/lint.ps1`'s `test-device-profile` reads every C++ file under a `tests/` directory; a bench
measures the card and is not read. It reports options made with braces that name no profile (a default
argument among them), options declared bare and never given one before the next declaration of the
same name, and `create({...})` on a device. It does not follow a value: options that arrive from a
helper in another file, a name given by `auto` or an alias, and an `overrides` assigned over after the
profile was put in are not seen.

A case that must have the card as it is says so on the line, the line above, or in the file's first
five lines, and the reason is required:

```cpp
// engine-lint: allow-test-device-profile the traced reflection is the case's subject
```

A reason names what the lower tier lacks, or that the case is about the device itself. "It fails under
`titanxp`" is not one: that is what the profile is for, and it is reported.

## The cases that keep the card's own tier

Moving these would have made them skip or test something else. Everything marked in the water's files
draws with `ShadowMode::RayTraced` and already skips on a card with no ray queries.

| File | Why |
|---|---|
| `domain/gfx/tests/device_tests.cpp` | compares the device with its adapter's own report |
| `domain/gfx/tests/device_enumeration_tests.cpp` | puts a made-up driver behind the loader's entry points and opens no device (T527) |
| `domain/gfx/tests/requirements_tests.cpp` | builds machine profiles of its own |
| `domain/gfx/tests/validation_tests.cpp` | asks for the validation layer and its synchronization checks, and reads what the layer says of a barrier, which no row of the profile bears on (R536) |
| `systems/water/tests/refract_scene_tests.cpp`, `water_eye_scene_tests.cpp`, `vertex_colour_bed_tests.cpp`, `decal_bed_tests.cpp`, `wet_slab_tests.cpp`, and the probe of their `refract_shot.h` | the refraction ray, the eye under the water and a coloured bed under it, by the traced module |
| `systems/water/tests/reflect_scene_tests.cpp`, `reflect_bank_tests.cpp`, and the probe of their `reflect_bank.h` | the traced reflection and the traced bounce; the foliage case takes the profile |
| `systems/water/tests/channel_light_scene_tests.cpp` | the traced cache's share of the ambient under a roof |

## The files the rule lists as pending

Reported on every run, exit 0; an entry whose file no longer has a hit is refused, so the list only
shrinks. An entry covers its whole file, so a new open in one of these is reported and not refused.
The opens in them draw pictures that the untraced tier had never drawn, so reading could not say that
moving them is safe. They were drawn under `titanxp` once, 2026-12-28, with the opens edited in by
hand, green; what is left is the move.

| File | What waits |
|---|---|
| `systems/water/tests/channel_relief_tests.cpp` | the picture case, "a bed's clasts break the riffle's surface and nothing else", and the probe that decides whether it runs; the file's two shader cases take the profile |
| `systems/water/tests/resolve_class_water_tests.cpp` | "a basin's ground by the module without water is the one draw's"; the file's other cases take the profile |
| `systems/water/tests/resolve_class_under_water_tests.cpp` | "under the water every class is seen through it", which stood in the file above until T454 |

## Which runs use it

The merge's weaker-card leg runs the renderer, the water, `water_live`, `scene_collision` and
`engine-cli` under `titanxp` (`tools/lib/Gate.psm1`). It does not run gfx, `doc_scene`, `scatter`,
`volumetrics`, `precipitation`, `particles` or the editor (roadmap T441), so a change to one of those is run under the profile by
its author:

```powershell
$env:ENGINE_GFX_TEST_DEVICE = 'titanxp'
tools/dev.ps1 test -Preset msvc-debug -Filter '^volumetrics'
```

The profile removes features. It does not make the card slower or its memory smaller, and it does not
change the driver, so it finds a missing fallback and not a missing budget.
