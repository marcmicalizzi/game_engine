# Third-party components

Every dependency of the engine is listed here with its license. Policy: permissive licenses only (MIT, BSD, zlib, Apache-2.0, BSL-1.0, public domain); LGPL only as a dynamically linked, user-replaceable library; no GPL/AGPL/SSPL; proprietary SDKs only as optional developer-supplied plugins outside this repository. See docs/plan/08-toolchain.md section 8.8 and ADR-0014.

| Component | Version | License | Used by | How obtained | Declared as |
|---|---|---|---|---|---|
| doctest | v2.4.11 | MIT | tests only | CMake FetchContent at configure time | `doctest` |
| Tracy | v0.14.1 | BSD-3-Clause | core/profiling (only when ENGINE_TRACY is on) | CMake FetchContent at configure time | `tracy` |
| Vulkan-Headers | vulkan-sdk-1.4.357.0 | Apache-2.0 OR MIT | domain/gfx | CMake FetchContent at configure time | `vulkan_headers` |
| volk | vulkan-sdk-1.4.357.0 | MIT | domain/gfx (Vulkan meta-loader) | CMake FetchContent at configure time | `volk` |
| Vulkan Memory Allocator | v3.4.0 | MIT | domain/gfx | CMake FetchContent at configure time | `vma` |
| Slang | v2026.17.1 | Apache-2.0 WITH LLVM-exception | shader compiler (build time only; prebuilt binaries) | CMake FetchContent of the release archive at configure time | `slang` |
| meshoptimizer | v1.2 | MIT | domain/geometry (meshlets, bounds, cluster LOD); domain/atlas (the proxy the content build's `--atlas repack` charts on) | CMake FetchContent at configure time | `meshoptimizer` |
| cgltf | v1.15 | MIT | domain/assets (glTF 2.0 and GLB parsing) | CMake FetchContent at configure time; header-only, compiled in one translation unit | `cgltf` |
| xatlas | repository commit f700c7790aaa030e794b52ba7791a05c085faf0c (2022-07-26; the project cuts no releases) | MIT (xatlas, Jonathan Young; and the two works it carries under the same licence, thekla_atlas — Thekla, Inc. and NVIDIA's Ignacio Castaño — and Fast-BVH, Brandon Pelfrey) plus BSD-3-Clause (the OpenNL sparse solver inside it, Bruno Levy, INRIA) | domain/atlas (the content build's `--atlas repack`: charting the proxy, or a small mesh directly, and packing; build machines only, nothing the renderer links) | CMake FetchContent of the repository at configure time (`cmake/EngineAtlas.cmake`); `source/xatlas/xatlas.cpp` compiled into a static library with `XA_MULTITHREADED=0` | `xatlas` |
| SDL3 | release-3.4.16 | zlib | foundation/window (windowing, input, Vulkan surfaces) | CMake FetchContent at configure time; static, video and events only | `sdl3` |
| Dear ImGui | v1.92.9b-docking | MIT | apps/engine_editor (the tools UI, ADR-0054) | CMake FetchContent at configure time; static, the core only, none of its backends | `imgui` |
| webview | 0.12.0 | MIT (the `LICENSE` file at that tag: Serge Zaitsev, 2017; Steffen André Langnes, 2022) | foundation/webview (capability `ENGINE_WITH_WEBVIEW`, Windows only: engine-editor's web shell in the platform's web view beside its viewport, roadmap A37) | CMake FetchContent of the repository at configure time (`cmake/EngineWebview.cmake`), only when the capability is on; `core/src/webview.cc` compiled into the static library `engine_webview_core` with its built-in WebView2 loader and warnings off, its C API the only thing called; the library's own CMake, examples and tests are not used | `webview` |
| Microsoft WebView2 SDK headers (the `Microsoft.Web.WebView2` NuGet package) | 1.0.1150.38 | BSD-3-Clause (the package's `LICENSE.txt`, Copyright Microsoft Corporation, read before adoption on 2026-10-11) | foundation/webview, through webview/webview: the COM interface declarations of the Edge WebView2 runtime (`WebView2.h`, `WebView2EnvironmentOptions.h`) | CMake FetchContent of the package by URL and SHA-256 at configure time (`cmake/EngineWebview.cmake`), only when the capability is on; **headers only** — the package's `WebView2Loader.dll` and import libraries are neither linked nor copied, because webview/webview's built-in loader finds and calls the installed runtime itself. The runtime is Windows' own and is not shipped | `webview2_sdk` |
| stb_image | v2.30 (repository commit 2c980bb59875b0d32144a71867fbdebb2f77cd20) | MIT OR Unlicense (public domain) | foundation/image (PNG/JPEG/TGA/BMP decoding) | CMake FetchContent of the stb repository at configure time; header compiled into foundation/image/src/decode.cpp | `stb` |
| stb_image_write | v1.16 (same commit) | MIT OR Unlicense (public domain) | tests only (foundation/image's baseline JPEG fixture) | Comes with the stb checkout above; included only by foundation/image/tests/decode_tests.cpp | none of its own: the stb row's checkout |
| tinyexr | v1.0.13 (tag; commit 4946b5d92e13bcc8102ac2c8efd129596a90bf75, 2026-03-31) | BSD-3-Clause (the `LICENSE` file at that commit, Syoyo Fujita and contributors) | foundation/image (`exr.h`: half-float OpenEXR captures of HDR pictures and the resolve's radiance, E39, roadmap R79) | CMake FetchContent of the repository at configure time (`cmake/EngineImage.cmake`); `tinyexr.cc` compiled into the static library `engine_tinyexr` with threads, OpenMP and ZFP off and warnings off, linked privately by `engine_image`, its header included by one file, `foundation/image/src/exr.cpp`. The checkout's other sources (the v2/v3 and SIMD headers, the examples, `deps/ZFP`, `deps/nanozlib`) are not compiled | `tinyexr` |
| miniz | 3.0.0 (as carried in the tinyexr checkout above, `deps/miniz`) | MIT (the `deps/miniz/LICENSE` file at that commit: Rich Geldreich, Tenacious Software, RAD Game Tools and Valve Software) | foundation/image (tinyexr's zlib: the ZIP compression of an EXR capture) | Comes with the tinyexr checkout above; `deps/miniz/miniz.c` compiled into `engine_tinyexr` | none of its own: the tinyexr row's checkout |
| bc7enc_rdo (bc7enc, rgbcx, bc7decomp) | repository commit b9438627eef73a1157e84201b6fa6eb2ffd6d9f0 (2026-07-30; the project cuts no releases) | MIT OR Unlicense (public domain), Richard Geldreich, Jr. — the repository's LICENSE, read at that commit; the files it holds under other terms (bc7e.ispc, Apache-2.0; lodepng, zlib) are not compiled | domain/texture (block compression to BC1/BC3/BC4/BC5/BC7 and the decoders its error figure and tests use; the content build's texture step; linked into whatever links domain/texture, the renderer included, which reads `.tex` files through the module and never encodes one) | CMake FetchContent of the repository at configure time (`cmake/EngineTexture.cmake`); `bc7enc.cpp`, `rgbcx.cpp` and `bc7decomp.cpp` compiled into a static library, warnings off | `bc7enc_rdo` |
| flecs | v4.1.6 | MIT | domain/ecs (the runtime entity store; capability `ENGINE_WITH_ECS`) | CMake FetchContent at configure time, static, only when the capability is on | `flecs` |
| SQLite | 3.53.4 (amalgamation) | public domain | foundation/store (event log, projections, snapshots; capability `ENGINE_WITH_STORE`) | CMake FetchContent of the published amalgamation archive at configure time, pinned by URL and SHA-256, compiled into `engine_sqlite3`; only when the capability is on | `sqlite3` |
| Recast/Detour | v1.6.0 | zlib | domain/nav (tile building, path queries, crowd; capability `ENGINE_WITH_NAV`) | CMake FetchContent at configure time, static, only when the capability is on; the `Recast`, `Detour` and `DetourCrowd` targets only — the demo, the tests, `DebugUtils` and `DetourTileCache` are excluded | `recastnavigation` |
| Luau | 0.739 (tag; commit a62362a53ddc9c629b0e29378a84abb4534d8b64, 2026-09-18) | MIT — `LICENSE.txt` at that commit (Roblox Corporation, 2019–2025, with Lua.org, PUC-Rio, 1994–2019) and `lua_LICENSE.txt` beside it for the Lua 5.x code Luau derives from (Lua.org, PUC-Rio, 1994–2019), both read before adoption | foundation/scripting (the VM and the bytecode compiler; capability `ENGINE_WITH_SCRIPTING`); the analysis library (the type checker) in the scripting tests only | CMake FetchContent at configure time (`cmake/EngineScripting.cmake`), only when the capability is on, `EXCLUDE_FROM_ALL` and `SYSTEM`; `Luau.VM` and `Luau.Compiler` (with `Luau.Ast`, `Luau.Bytecode`, `Luau.Common`) linked privately by `engine_scripting` with `LUA_USE_LONGJMP=1`, `Luau.Analysis` (with `Luau.Config`) by `engine_scripting_tests`; the CLI tools, Luau's own tests, the native code generator, the require library and `extern/` (isocline, doctest) are not built | `luau` |
| miniaudio | 0.11.25 (tag; commit 9634bedb5b5a2ca38c1ee7108a9358a4e233f14d, 2026-03-04) | Unlicense (public domain) OR MIT-0, the licensee's choice (the `LICENSE` file at that commit); the WAV, FLAC and MP3 decoders inside `miniaudio.h` are the same author's dr_libs under the same terms | domain/audio (playback devices through WASAPI, PulseAudio and ALSA; WAV, FLAC and MP3 decoding; decode-time sample-rate conversion; capability `ENGINE_WITH_AUDIO`) | CMake FetchContent at configure time (`cmake/EngineAudio.cmake`), only when the capability is on; `miniaudio.c` compiled as C into `engine_miniaudio` with DirectSound, WinMM, JACK, miniaudio's own null device, the encoders, the generators, the high-level engine, the node graph and the resource manager compiled out, linked privately, and its header included by one file, `domain/audio/src/backend.cpp`. The checkout's `extras/` (stb_vorbis, the libvorbis and libopus wrappers) is not compiled | `miniaudio` |
| Jolt Physics | v5.6.0 | MIT (the `LICENSE` file at that tag, Jorrit Rouwe) | domain/physics (rigid bodies, the character, collision queries; capability `ENGINE_WITH_PHYSICS`), in double precision | CMake FetchContent of the repository at configure time (`cmake/EnginePhysics.cmake`), only when the capability is on; the `Jolt` library target from its `Build/` project, static, with its unit tests, samples, viewer and performance test not built. Unrecorded here from its adoption until 2026-10-07, when the licence check's first run found it (T20) | `jolt` |

## Ported, not vendored

Nothing below is fetched or compiled as it was published: each is a work whose code was rewritten
into an engine source, function by function, and whose licence asks that its notice travel with
the code. The notice is quoted, as its licence asks, at the head of the port, in the file the last
column names; `tools/license-check.ps1` holds this table to its list of ported sources both ways (a
port in the list with no row here, a row here naming no port in the list) and finds the notice in
each file (roadmap T86, 2026-11-11).

| Work | Version | License | What was ported | Ported into |
|---|---|---|---|---|
| fdlibm (Sun Microsystems; netlib.org/fdlibm) | e_exp.c 1.6 and s_expm1.c 1.5 (04/04/22); e_log.c, s_log1p.c, s_tanh.c, s_asinh.c, k_sin.c, k_cos.c, s_sin.c, s_cos.c 1.3 and e_rem_pio2.c 1.4 (95/01/18) | Sun Microsystems' permission notice: use, copy, modify and distribute freely granted, provided that the notice is preserved (the 1993 notice, "Developed at SunSoft", and the 2004 notice; attribution only, so permissive in ADR-0014's sense) | `exp`, `expm1`, `log`, `log1p`, `tanh`, `asinh`, `sin`, `cos` and the medium pi/2 reduction: the algorithms, their reductions and kernels, the coefficients as bit patterns | `core/math/include/core/math/deterministic.h` |
| fdlibm (Sun Microsystems; netlib.org/fdlibm) | s_atan.c 1.3 (95/01/18) | Sun Microsystems' permission notice, as above (the 1993 notice) | `atan`: the reduction against atan(0.5), atan(1), atan(1.5) and atan(inf) and the odd polynomial, the coefficients as bit patterns | `domain/flora/src/sward.cpp` (`sward_atan`) |

## Routines that follow a source

Nothing below is fetched or compiled as it was published: each is a routine or two of an engine
source that follows published code under a licence that allows adaptation, except the one row marked
**to be rewritten**, whose source's own header reserves all rights. A comment beside each
routine names its source, whether or not the licence asks for credit, except in two files:
`domain/gfx/tests/ground_detail_reference_v1.h` and `domain/gfx/tests/ground_detail_reference_v2.h`
are credited here alone, because they are frozen copies that later changes must not touch. The notice a
licence asks to be kept is quoted here, under the table (roadmap R490). A port whose notice stands at
its own head belongs in the table above.

`tools/license-check.ps1` holds this section to the code, both ways (roadmap T456;
docs/ci/licences.md). A credited routine's comment carries a line of its own,
`// engine-credit: <work>`, the work spelled as its row's first cell has it before the first comma or
bracket. In the last cell a backticked path is a file, and a backticked word after it is a routine in
that file. A work's notice stands in a block below whose lead-in names it in bold, or under its name
and a colon in the block the MIT works share. A row whose licence cell is marked in bold as
to be rewritten keeps its tags; the check judges no licence for it and names it on every run. The mark
names the roadmap row that rewrites it, and so do the routines, each by `// engine-rewrite:`, and
their lines in `tools/rewrite-exemptions.txt`.

| Work | Version | License | What follows it | Where |
|---|---|---|---|---|
| precomputed_atmospheric_scattering, `atmosphere/functions.glsl` (Eric Bruneton; github.com/ebruneton/precomputed_atmospheric_scattering) | default branch; licence read at raw.githubusercontent.com on 2026-12-24 | BSD-3-Clause: Copyright (c) 2017 Eric Bruneton; Copyright (c) 2008 INRIA | the transmittance table's mapping and its inverse, with the unit range to texel centre pair | `domain/gfx/shaders/sky.slang` (`sky_transmittance_uv`, `sky_transmittance_ray`, `sky_tex_from_unit`, `sky_unit_from_tex`) and its CPU mirror `domain/gfx/tests/sky_reference.h` |
| pcg-c, `include/pcg_variants.h` (Melissa O'Neill and the PCG Project contributors; github.com/imneme/pcg-c) | default branch; licence read at raw.githubusercontent.com on 2026-12-24 | Apache-2.0 OR MIT, taken here under MIT: Copyright 2014-2019 Melissa O'Neill and the PCG Project contributors (the file's own line; `LICENSE-MIT.txt` says 2014-2017) | the 32-bit RXS-M-XS output permutation and its constants, as a hash and as a generator | `domain/gfx/shaders/sampling.slang` (`pcg_hash`, `rng_next`), `domain/gfx/shaders/ground_detail.slang` (`ground_pcg`), `domain/gfx/shaders/gi_cache.slang` (`gi_shell_hash`); the CPU mirrors `domain/gfx/tests/brdf_reference.h` and `domain/gfx/tests/ground_detail_reference.h`; `domain/gfx/tests/gi_cache_key_tests.cpp`; and `domain/gfx/tests/ground_detail_reference_v1.h` and `domain/gfx/tests/ground_detail_reference_v2.h` (`pcg`), which are frozen by their own rule and so are credited here alone |
| pcg-c-basic, `pcg_basic.c` (Melissa O'Neill; github.com/imneme/pcg-c-basic) | default branch; licence read at raw.githubusercontent.com on 2026-12-24 | Apache-2.0, the one licence the file's header and the repository's `LICENSE.txt` state: Copyright 2014 Melissa O'Neill | pcg32 (`pcg32_random_r`): the 64-bit state's step, the output permutation and their constants; changed here: the increment is one constant, pcg-c's 64-bit default, and the rotation is written with 32 - rot | `domain/sky/src/earth.cpp` (`Pcg`) |
| UnrealEngineSkyAtmosphere, `Resources/RenderSkyCommon.hlsl` (Sebastien Hillaire; github.com/sebh/UnrealEngineSkyAtmosphere) | default branch; licence read at raw.githubusercontent.com on 2026-12-24 | **All rights reserved, to be rewritten (R511)**: the file's own line, "Copyright Epic Games, Inc. All Rights Reserved.", governs the file; the repository's `LICENSE` is MIT, Copyright (c) 2020 Epic Games, Inc. | the sky-view table's zenith mapping, its horizon and its inverse | `domain/gfx/shaders/sky.slang` (`sky_horizon`, `sky_view_uv`, `sky_view_direction`) and its CPU mirror `domain/gfx/tests/sky_reference.h` |
| "Gradient noise derivatives" (Inigo Quilez; iquilezles.org/articles/gradientnoise) | the article and the site's index page, read at iquilezles.org on 2026-12-24 | MIT, stated on the site's index page (iquilezles.org/articles) for all its technical code snippets; the article itself states no terms, and neither page gives a copyright line | 2D gradient noise with its analytic derivative: the quintic fade, the fade's derivative, the value and the gradient | `domain/gfx/shaders/water.slang` (`water_channel_noise`, and the value half in `water_channel_noise_wrapped`), `domain/gfx/shaders/ground_detail.slang` (`ground_gradient_noise3`); the CPU mirrors `domain/gfx/tests/water_live_detail_reference.h` (`channel_noise`) and `domain/gfx/tests/ground_detail_reference.h` (`gradient_noise3`), and `domain/gfx/tests/ground_detail_reference_v2.h`, which is frozen by its own rule and so is credited here alone |
| pvlib python, `pvlib/clearsky.py` (github.com/pvlib/pvlib-python) | default branch; licence read at raw.githubusercontent.com on 2026-12-24 | BSD-3-Clause: Copyright (c) 2023 pvlib python Contributors; Copyright (c) 2014 PVLIB python Development Team; Copyright (c) 2013 Sandia National Laboratories | two clear-sky models at sea level: `bird` (Bird and Hulstrom 1981) and, in part, `ineichen` (Ineichen and Perez 2002) | `domain/gfx/tests/sky_balance_tests.cpp` (`bird`, `ineichen`), a test only |
| meshoptimizer, `demo/clusterlod.h` (Arseny Kapoulkine; github.com/zeux/meshoptimizer), which the first table also records as a dependency | v1.2; licence read at raw.githubusercontent.com on 2026-12-24 | MIT: Copyright (c) 2016-2026 Arseny Kapoulkine | the cluster LOD builder's loop (`clodBuild`), its cap on an error by the longest edge, and the shell of its `simplify` | `domain/geometry/src/cluster_lod.cpp` (`build_lod_groups`, `limit_error_by_edges`, `simplify_regular`, `simplify_heightfield`, `simplify_loose`) |
| hash-prospector, `README.md` (Chris Wellons; github.com/skeeto/hash-prospector) | default branch; `UNLICENSE` read at raw.githubusercontent.com on 2026-12-24 | The Unlicense (public domain); it asks for no credit and no notice | the 32-bit integer mixer lowbias32, its shifts and multipliers | `domain/gfx/shaders/hex_lattice.slang` (`hex_hash`, where the credit stands), `domain/gfx/shaders/alpha_mask.slang`, `domain/gfx/shaders/field_rest.slang`, `domain/gfx/shaders/formation.slang`, `domain/gfx/shaders/hit_shade.slang`, `domain/gfx/shaders/scene.slang`, `domain/gfx/shaders/water_waves.slang`; `domain/gfx/include/domain/gfx/formation.h`, `domain/gfx/include/domain/gfx/water_spectrum.h`, `domain/gfx/src/rt_keep.cpp`, `systems/renderer/src/flora_motion.cpp`, `apps/engine_content/static_kit_commands.cpp`; and in tests and benches `domain/gfx/tests/stochastic_material_tests.cpp`, `domain/gfx/tests/terrain_hex_reference.h`, `domain/gfx/tests/water_reference.h`, `systems/renderer/tests/reflect_city_tests.cpp`, `domain/gfx/bench/shaders/occupancy_common.slang`, `domain/nav/bench/nav_bench.cpp`, `domain/placement_check/bench/placement_check_bench.cpp` |
| smhasher, `src/MurmurHash3.cpp` (Austin Appleby; github.com/aappleby/smhasher) | default branch; the file's header read at raw.githubusercontent.com on 2026-12-24 | public domain, by the file's own header; it asks for no credit and no notice | MurmurHash3's 64-bit finalizer, and the body step and 32-bit finalizer of its x86_32 function | the 64-bit finalizer: `core/hash/include/core/hash/hash.h` (`mix64`), `domain/gfx/include/domain/gfx/gi_cache.h` and `domain/gfx/shaders/gi_cache.slang` (`gi_mix`); the 32-bit pair: `domain/gfx/shaders/opacity_micromap_bake.slang` (`mix32`, `finish32`); the 32-bit finalizer alone: `systems/particles/include/systems/particles/kernel.h` (`hash32`), `systems/particles/shaders/particle_step.slang` (`hash32`), `systems/precipitation/shaders/rain.slang` (`rain_mix`) |

### The notices

**precomputed_atmospheric_scattering**, whose file carries this text twice, once under each of its
copyright lines:

```
Copyright (c) 2017 Eric Bruneton
All rights reserved.

Precomputed Atmospheric Scattering
Copyright (c) 2008 INRIA
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. Neither the name of the copyright holders nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
THE POSSIBILITY OF SUCH DAMAGE.
```
**pvlib python**, whose text numbers no condition:

```
Copyright (c) 2023 pvlib python Contributors
Copyright (c) 2014 PVLIB python Development Team
Copyright (c) 2013 Sandia National Laboratories
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    Redistributions of source code must retain the above copyright notice, this
    list of conditions and the following disclaimer.

    Redistributions in binary form must reproduce the above copyright notice,
    this list of conditions and the following disclaimer in the documentation
    and/or other materials provided with the distribution.

    Neither the name of the copyright holder nor the names of its contributors
    may be used to endorse or promote products derived from this software
    without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```
**pcg-c-basic**, the notice at the head of its file. The Apache License's text is the engine's own
[LICENSE](../LICENSE), the same licence; the repository lists no NOTICE file:

```
PCG Random Number Generation for C.

Copyright 2014 Melissa O'Neill <oneill@pcg-random.org>

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

For additional information about the PCG random number generation scheme,
including its license and other licensing options, visit

      http://www.pcg-random.org
```

**The works taken under the MIT License**: one permission notice, under each work's own copyright
line. UnrealEngineSkyAtmosphere is not among them: its repository's MIT notice is not relied on for a
file whose own header reserves all rights:

```
pcg-c:
Copyright 2014-2019 Melissa O'Neill <oneill@pcg-random.org>,
                    and the PCG Project contributors.
Copyright (c) 2014-2017 Melissa O'Neill and PCG Project contributors

Gradient noise derivatives:
Inigo Quilez, iquilezles.org (MIT by the index page, iquilezles.org/articles; no copyright line there)

meshoptimizer:
Copyright (c) 2016-2026 Arseny Kapoulkine

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
## Consulted, not vendored

Nothing below is fetched, linked, or compiled into anything; each is recorded because a published
work was read closely enough while writing our own implementation that the debt should be visible.

| Work | License | What was taken | Where it is used |
|---|---|---|---|
| NVIDIA FLIP (github.com/NVlabs/flip) | BSD-3-Clause | The numeric constants of the LDR-FLIP evaluator, checked against the reference: the contrast-sensitivity Gaussians per opponent channel, the color-difference exponent and its redistribution, the feature-detection width and exponent, and the D65 primaries. No source code. | `foundation/image/src/metrics.cpp`, written from the paper (Andersson et al., *FLIP: A Difference Evaluator for Alternating Images*, HPG 2020) — see `docs/subsystems/image.md` |
