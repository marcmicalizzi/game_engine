# A device whose extensions could not be listed: a design (T531, 2026-12-29)

**A design, from reading the code. Nothing is built or run, and nothing is chosen.** File and line are as the files stood on this date. The rule for lists is on [the gfx page](../subsystems/gfx.md) ("Every list of Vulkan's is read by one rule", T529).

**In short.** A device's creation asks for the same list twice. When the first answer fails and the second succeeds, the device is made as if the card had no extensions, and one warning says so. A failure that lasts is refused already, by the second. So the question is only about a failure that passes. This page recommends reading the list once, so that its failure is always the refusal that exists today.

## What happens today

`Device::create` lists the device's extensions in two places:

- `read_device_caps` (`device.cpp` 1222, the call at `device_caps.cpp` 41) fills `DeviceCaps`, which the requirements table, the verdict and the features to enable are all read from. A failure is one warning, and every extension counts as absent.
- Creation's own list (`device.cpp` 1248) holds the names it enables. A failure is an error in the log and a refusal that names the call and its result (1252).

The adapters' report has made the same two readings of each adapter before that (`adapter.cpp` 120 and 160).

**No Required row hangs on an extension.** They are the API version, a queue family, core features and core limits (`requirements.cpp` 39 to 183), so the table accepts the device whatever the first list said.

### What the device then lacks

| Lost | What follows |
|---|---|
| `VK_KHR_swapchain` | `DeviceFeatures::presentation` is false, and present ids, waits, display timing and HDR metadata go with it (`device.cpp` 1279, 1315). **Nothing can present**: `Swapchain::create` refuses (`swapchain.cpp` 52), engine-view and engine-editor end as unavailable |
| `VK_EXT_mesh_shader` | `--raster hw`, `direct` and `auto` become the vertex path (`settings.cpp` 1334); `create_mesh_pipeline` refuses (`device.cpp` 2263) |
| Acceleration structures, deferred host operations, ray queries, ray-tracing pipelines, cluster structures, opacity micromaps, and the budget for structures in the bindless set | The tier is `raster` (`requirements.cpp` 474) and the bindless set has no binding 3 (`bindless.cpp` 54). `--shadows auto` becomes the cascaded maps (`settings.cpp` 1395). `--raster rt`, `--shadows rt` and `--reference` are refused with exit code 3 |
| `VK_EXT_memory_budget` | `Device::memory_budget()` cannot say whether the card was busy |
| Descriptor buffers, memory decompression, fragment shading rate, 8-bit index type | Nothing: no pass reads them |

**What stays**: every core feature, so the 64-bit atomics of the visibility buffer and the vertex path's indexed draw; and the fault report and the calibrated clock, which creation takes from its own list (`device.cpp` 1309, 1323).

### Who says so

- **The warning** names the call, the adapter and the result (`device_caps.cpp` 46). It is the only line that gives the cause.
- **The verdict gives a false one.** `Device::verdict().degraded` says "no VK_EXT_mesh_shader", "no VK_KHR_acceleration_structure" and so on, as if the card had none. No host prints it. A refused `--raster rt` prints the same sentence about rays.
- **engine-view's report contradicts itself.** Its `tier` is the adapter's, read earlier (`main.cpp` 716), so it can say `rt-cluster` beside a `raster` of `vertex` and `shadows` that are maps.
- **A test skips and passes**, with "has no VK_EXT_mesh_shader" as its reason. Two of gfx's cases compare a device with its adapter's report and would fail, on a card that traces (`device_tests.cpp` 59 to 63, `requirements_tests.cpp` 559).
- **engine-host keeps its device** (`render_methods.cpp` 1918), so it stays on the lower tier until the process ends.

## (a) Refuse the device, naming the call

The smallest form asks once. Creation lists the extensions before the table and hands the list to `read_device_caps`. The refusal stays where it stands, after the table, so a card that cannot run at all is still told which rows it fails. The list that could fail alone is gone.

| Who | Sees |
|---|---|
| A headless run | engine-view ends with exit code 3, the call and its result, in place of a finished run on another path |
| A presenting host | The same, in place of "cannot present" with no cause |
| A test on a card | `skipped: device unavailable:` and the call. It still passes having checked nothing, but the reason is true. Under a device profile it fails (`raster_path.h` 79, `test_gpu_device.h` 27) |
| A run with no driver | No change: it ends at the adapters' list |
| The adapters' report | No change: a report has no way to refuse, and keeps its warning |
| A lower-end machine | No change while the call succeeds |

**A failure that passes** costs that run, and the next start has everything. **What it breaks is engine-host**: it remembers a failed creation and never tries again (`render_methods.cpp` 1919 and 1932), so one bad moment costs the process all its rendering, where today it would draw on the lower tier.

**Cost**: `device.cpp`, `device_caps.cpp`, the declaration in the backend's `vulkan.h`, the test file, and the gfx page. No schema and no protocol.

**The case**: "a device extension list that fails refuses the device" (`device_enumeration_tests.cpp` 824) already holds the refusal over the made-up driver, at the fourth list. The third becomes the last, so its two fours become threes. It ends before the GPU lock. Without the change the same case goes on to the lock and the made-up `vkCreateDevice`, so it is seen red with `-NoDriver` only.

## (b) Go on, and name every loss

**A list that failed does not say what the card has.** Naming every capability that hangs on it would tell the owner of a card without mesh shaders that they had lost them. The honest form compares: a row that passed in the adapter's report (`AdapterInfo::requirements`) and fails now is a loss. Where the report's own list failed too, all that can be said is that nothing is known.

| Who | Sees |
|---|---|
| A headless run | It finishes on the vertex path with maps. **A timing or a picture from it belongs to another path**, and only someone who reads the log or the verdict knows |
| A presenting host | It still cannot present, so it still ends, with a better sentence |
| A test on a card | Cases that need rays or mesh shaders skip and pass; the others run on the lower tier |
| A run with no driver | No change |
| The adapters' report | The cause, as the first sentence of `degraded`, before the ones that follow from it |
| A lower-end machine | No change while the call succeeds. When it fails, a full card looks like this one but for that sentence |

**A failure that passes** costs no run, but leaves it on the lower tier to its end, and engine-host for the life of its process.

**Cost**: `read_device_caps` returns its result; creation compares and logs; creation and the adapters' report add the sentence. `DeviceVerdict::degraded` is a list of strings (`gfx.schema` 76), so a sentence needs no new field; a program that must tell "absent" from "not known" needs one, and a version step. engine-view has to read the device's verdict in place of the adapter's (`main.cpp` 716 and 986) and print it. No protocol method returns a device's verdict today.

**The case**: the adapters' half fits the case that is there (`device_enumeration_tests.cpp` 714). A creation's half passes the table and asks for the GPU lock before the made-up `vkCreateDevice` refuses it. The verdict can be read after that, and the features cannot. The made-up driver offers one extension and no feature bit, so it can show only the swapchain as lost until it is taught more.

## A third: refuse only what was asked for

Creation knows of one ask: a caller that brings surface extensions means to present (`device.cpp` 1082). Mesh shaders and rays are asked for in `RenderSettings`, which are resolved once the device exists (`settings.cpp` 1326), and mostly as `auto`. So this refuses the presenting host, which ends either way, and leaves the headless run as it is today. It is not better than the first two.

## What this page recommends

**(a), in the form that reads the list once.** Creation already refuses when this very call fails a moment later, so the second answer to the same failure is an accident of order. The refusal is true, cheap, held by a case that exists, and leaves no timing or picture from a path nobody asked for. From (b) it would take one thing: the cause as a sentence in the adapters' report, which cannot refuse.

Left open whichever is chosen:

- Whether engine-host should try again after a failed creation. (a) makes that matter more.
- A list cut short by `VK_INCOMPLETE` is an answer under T529's rule, so what it left out is absent with no warning. Neither answer changes that.
- How often a driver fails this call, if one ever does. Nothing here has seen it.
