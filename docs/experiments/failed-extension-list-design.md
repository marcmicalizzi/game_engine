# A device whose extensions could not be listed: a design (T531, 2026-12-29)

**2026-12-29: (a) is chosen and written as T533, with the adapters' report asking once as well.** What follows is the design as it was made, before that change.

**A design, from reading the code.** A place in the code is named by its file and function, and what it does is as it was before T533. The rule for lists is on [the gfx page](../subsystems/gfx.md) ("Every list of Vulkan's is read by one rule", T529).

**In short.** A device's creation asks for the same list twice. When the first answer fails and the second succeeds, the device is made as if the card had no extensions, and one warning says so. A failure that lasts is refused already, by the second. So the question is only about a failure that passes. This page recommends reading the list once, so that its failure is always the refusal that exists today.

## What happens today

`Device::create` lists the device's extensions in two places:

- `read_device_caps` (`device_caps.cpp`), which it calls first, fills `DeviceCaps`, which the requirements table, the verdict and the features to enable are all read from. A failure is one warning, and every extension counts as absent.
- Creation's own list (`Device::create`, `device.cpp`) holds the names it enables. A failure is an error in the log and a refusal that names the call and its result.

The adapters' report has made the same two readings of each adapter before that (`fill_adapter`, `adapter.cpp`).

**No Required row hangs on an extension.** They are the API version, a queue family, core features and core limits (`k_requirements`, `requirements.cpp`), so the table accepts the device whatever the first list said.

### What the device then lacks

| Lost | What follows |
|---|---|
| `VK_KHR_swapchain` | `DeviceFeatures::presentation` is false, and present ids, waits, display timing and HDR metadata go with it (`Device::create`). **Nothing can present**: `Swapchain::create` refuses, engine-view and engine-editor end as unavailable |
| `VK_EXT_mesh_shader` | `--raster hw`, `direct` and `auto` become the vertex path (`resolve_settings`, `settings.cpp`); `create_mesh_pipeline` refuses |
| Acceleration structures, deferred host operations, ray queries, ray-tracing pipelines, cluster structures, opacity micromaps, and the budget for structures in the bindless set | The tier is `raster` (`hardware_tier`) and the bindless set has no binding 3 (`BindlessSet::create`). `--shadows auto` becomes the cascaded maps (`resolve_settings`). **Indirect light needs the traced shadows**, so a run that asked for it with `renderer.gi.mode`, off by default, gets the sky's harmonics alone (`resolve_settings`); traced reflections and glass seen through go the same way (`SceneRenderer::record_frame`). `--raster rt`, `--shadows rt` and `--reference` are refused with exit code 3 |
| `VK_EXT_memory_budget` | `Device::memory_budget()` gives the heaps' size and cannot say whether the card was busy. **The renderer's checks for room stop holding**: the accumulation's answers "not known" and it is made all the same (`accumulation_room`, `SceneRenderer::accumulation_fits`), and a run that names `renderer.textures.device_budget_mib` gets no ceiling from it (`GpuScene::texture_bound_frame`) |
| Descriptor buffers, memory decompression, fragment shading rate, 8-bit index type | Nothing: no pass reads them |

**What stays**: every core feature, so the 64-bit atomics of the visibility buffer and the vertex path's indexed draw; and the fault report and the calibrated clock, which creation takes from its own list.

### Who says so

- **The warning** names the call, the adapter and the result (`read_device_caps`). It is the only line that gives the cause.
- **The verdict gives a false one.** `Device::verdict().degraded` says "no VK_EXT_mesh_shader", "no VK_KHR_acceleration_structure" and so on, as if the card had none. No host prints it. A refused `--raster rt` prints the same sentence about rays.
- **engine-view's report contradicts itself.** Its `tier` is the adapter's, read earlier (`report_device`, `apps/engine_view/main.cpp`), so it can say `rt-cluster` beside a `raster` of `vertex` and `shadows` that are maps. A game module is handed the same tier (`note_game_graphics`, the same file).
- **The adapters' report can call a refused card usable.** Where the failure lasts, `usable` is true and the tier `raster`, and `gpu.adapters`' readers say the renderer runs there (`describe_adapters`; `run_adapters`, `apps/mcp_bridge/tools.cpp`), while creation refuses the card. The field means "`Device::create()` would succeed here" (`DeviceVerdict::usable`, `gfx.schema`).
- **A test skips and passes**, with "has no VK_EXT_mesh_shader" as its reason. Two of gfx's cases compare a device with its adapter's report and would fail, on a card that traces ("gfx: device creation enables the feature chain the renderer needs", `device_tests.cpp`; "gfx: a device without 64-bit buffer atomics says exactly what stops", `requirements_tests.cpp`).
- **engine-host keeps its device** (`RenderHost::device`, `render_methods.cpp`), so it stays on the lower tier until the process ends.

## (a) Refuse the device, naming the call

The smallest form asks once. Creation lists the extensions before the table and hands the list to `read_device_caps`. The refusal stays where it stands, after the table, so a card that cannot run at all is still told which rows it fails. The list that could fail alone is gone.

| Who | Sees |
|---|---|
| A headless run | engine-view ends with exit code 3, the call and its result, in place of a finished run on another path |
| A presenting host | The same, in place of "cannot present" with no cause |
| A test on a card | `skipped: device unavailable:` and the call. It still passes having checked nothing, but the reason is true. Under a device profile it fails (`open_device`, in `domain/gfx/tests/raster_path.h` and in `tests/support/test_gpu_device.h`) |
| A run with no driver | No change: it ends at the adapters' list |
| The adapters' report | Unless it is changed too, the same warning and the same wrong `usable`. It should carry the failure, as a `blocking` reason: `usable` is then false and the tier `none`, which is what creation would answer |
| A lower-end machine | No change while the call succeeds |

**A failure that passes** costs that run, and the next start has everything. **What it breaks is engine-host**: it remembers a failed creation and never tries again (`RenderHost::device`), so one bad moment costs the process all its rendering, where today it would draw on the lower tier.

**Cost**: `device.cpp`, `device_caps.cpp`, the declaration in the backend's `vulkan.h`, the test file, and the gfx page. No schema and no protocol.

**The other caller of `read_device_caps` is `fill_adapter`** (`adapter.cpp`), for the adapters' report. On a failed list it warns and reports the card with no extensions. It must not refuse: a listing is not a creation, and since every creation starts from it (`enumerate_adapters`), one bad card would hide the others. Either the list is an optional argument and this caller stays as it is, or the report hands over the list it already has and asks once as well. The second adds `adapter.cpp` and its case ("gfx: an adapter whose extension list fails is reported without them", `device_enumeration_tests.cpp`, which counts two lists) to the cost, and is what lets the report carry the failure.

**The case**: "a device extension list that fails refuses the device" (`device_enumeration_tests.cpp`) already holds the refusal over the made-up driver, at the fourth list. Its two fours become threes, or twos where the report asks once as well. It ends before the GPU lock. Without the change the same case goes on to the lock and the made-up `vkCreateDevice`, so it is seen red with `-NoDriver` only.

## (b) Go on, and name every loss

**A list that failed does not say what the card has.** Naming every capability that hangs on it would tell the owner of a card without mesh shaders that they had lost them. The honest form compares: a row that passed in the adapter's report (`AdapterInfo::requirements`) and fails now is a loss, but for the rows `DeviceOptions::overrides` made absent, which the report never sees (`apply_overrides`, called by `Device::create` alone). Where the report's own list failed too, all that can be said is that nothing is known.

| Who | Sees |
|---|---|
| A headless run | It finishes on the vertex path with maps. **A timing or a picture from it belongs to another path**, and only someone who reads the log or the verdict knows |
| A presenting host | It still cannot present, so it still ends, with a better sentence |
| A test on a card | Cases that need rays or mesh shaders skip and pass; the others run on the lower tier |
| A run with no driver | No change |
| The adapters' report | The cause, as the first sentence of `degraded`, before the ones that follow from it. `usable` stays true, and stays wrong where the failure lasts, since creation's own list still refuses |
| A lower-end machine | No change while the call succeeds. When it fails, a full card looks like this one but for that sentence |

**A failure that passes** costs no run, but leaves it on the lower tier to its end, and engine-host for the life of its process.

**Cost**: `read_device_caps` returns its result; creation compares and logs; creation and the adapters' report add the sentence. `DeviceVerdict::degraded` is a list of strings (`gfx.schema`), so a sentence needs no new field; a program that must tell "absent" from "not known" needs one, and a version step. engine-view has to read the device's verdict in place of the adapter's (`report_device` and `note_game_graphics`) and print it. No protocol method returns a device's verdict today.

**The case**: the adapters' half fits the case that is there (the adapter's, named under (a)). A creation's half passes the table and asks for the GPU lock before the made-up `vkCreateDevice` refuses it. The verdict can be read after that, and the features cannot. The made-up driver offers one extension at a time and no feature bit, so it can show the swapchain or the memory budget as lost, and neither mesh shaders nor rays until it is taught more.

## A third: refuse only what was asked for

Creation knows of one ask: a caller that brings surface extensions means to present (`Device::create`). Mesh shaders and rays are asked for in `RenderSettings`, which are resolved once the device exists (`resolve_settings`), and mostly as `auto`. So this refuses the presenting host, which ends either way, and leaves the headless run as it is today. It is not better than the first two.

## What this page recommends

**(a), in the form that reads the list once.** Creation already refuses when this very call fails a moment later, so the second answer to the same failure is an accident of order. The refusal is true, cheap, held by a case that exists, and leaves no timing or picture from a path nobody asked for. With it the adapters' report should ask once too and carry the failure as a `blocking` reason, so that it and creation give one answer. The losses of indirect light and of the checks for room do not move the recommendation, they strengthen it: going on changes more of the picture than its shadows, and takes away a guard on a full card.

Left open whichever is chosen:

- Whether engine-host should try again after a failed creation. (a) makes that matter more.
- A list cut short by `VK_INCOMPLETE` is an answer under T529's rule, so what it left out is absent with no warning. Neither answer changes that. (2026-12-30: T543 gives it a warning; it is still an answer.)
- How often a driver fails this call, if one ever does. Nothing here has seen it.
