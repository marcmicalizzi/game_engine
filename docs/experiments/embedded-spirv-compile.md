# Embedded SPIR-V: what a module's bytes cost a compiler (F39)

Roadmap F39, measured on the night of 2026-12-02 into 12-03 on the development machine (64 GB, the
`cl` 19.51 of Visual Studio 18), with other rows' builds on the machine: free physical memory read
15 GB as the measured compiles' chain started and 10.1 GB while they ran (it was not read at each
compile), so every seconds figure is an upper bound. Every peak is the compiler process's
own, `tools/shader_meter`'s peak private commit (`PeakPagefileUsage`), which load does not move. How
the bytes reach a binary now, and what holds it, is on
[what to run](../ci/what-to-run.md#embedded-spir-v-a-module-a-translation-unit); this page has the
numbers the form was chosen by.

## The question

`engine_shaders()` embedded a module's SPIR-V in its header as a list of values,
`inline constexpr unsigned char k_<stem>_spirv[] = {0x03,0x02,...}`, so every source that included a
header compiled the module. `systems/renderer/src/early_pipelines.cpp` includes the sixteen resolve
variants to hand the renderer's library their bytes (`add_resolve_modules`): 38,790,104 bytes of
SPIR-V at this base (64ed993a4), 193,956,658 bytes of header text, five characters a byte, each
module on one line (the largest's 35 MB). On 2026-12-02 one `cl` compiling it read 13.8 GB a minute
after it started, every tree whose resolve shaders changed paid it at its next build, and with
fourteen agents building, free physical memory read 4.4 GB and once 0.0.

## The measurements

One compile each, through the meter, with the command line `compile_commands.json` gives the file
in that preset (`/Fo` to a scratch object). The "before" headers were written by base's
`cmake/EmbedFile.cmake` from the same build's SPIR-V, so before and after embed the same bytes. The
largest module is `visibility_resolve_rt_water_terrain_stochastic`, 7,074,944 bytes.

| Compile | Preset | Peak MiB | Seconds | Object bytes |
|---|---|---|---|---|
| `early_pipelines.cpp`, the sixteen headers holding their bytes (before) | `msvc-debug` | **18,527** | 186.5 | 42,136,680 |
| the same | `msvc-release` | **18,527** | 227.5 | 42,371,874 |
| `early_pipelines.cpp`, the headers declaring (after) | `msvc-debug` | **210** | 6.2 | 3,343,024 |
| the largest module alone, a list of values (candidate A) | `msvc-debug` | 8,330 | 30.2 | 7,083,837 |
| the largest module alone, one string literal (candidate B, chosen) | `msvc-debug` | **46** | 0.9 | 7,079,568 |
| the same | `msvc-release` | 50 | 1.8 | 7,083,655 |
| all 70 modules' translation units of the tree, B (the build's own meter) | `msvc-debug` | at most 46 | 33.8 in all, at most 1.4 | |

So the list of values costs MSVC about 1,200 bytes of commit a byte of SPIR-V for the largest module
alone (8,330 MiB for 7.07 MB) and about 500 a byte over all sixteen in one source, and the 13.8 GB seen
on 2026-12-02 was the compile a minute before its peak. Putting each module in a translation unit
of its own (A) would have bounded a compile by the largest module, still 8.3 GB; the literal (B)
is one token a piece and costs the compiler its file's size, about 46 MiB. GCC and Clang were not
measured then: the Linux containers' script has no way to put a launcher in front of one target.
Both containers compile every module's translation unit through the meter and `build.shader_pool`
passed in both on 2026-12-03, so each was under the 1,024 MiB ceiling there. What the two compilers
cost is in the next section, measured on 2026-12-24 on another Linux machine; **the containers' own
figures and the GPU server's are still not read out**.

## Clang and GCC (F40, 2026-12-24)

Whose figures: a Linux cloud machine with four cores, 16 GB and no graphics card, never the
project's containers or the GPU server. Clang is 18.1.3 (`1ubuntu1`), the containers' release; GCC
is 13.3.0 (`6ubuntu2~24.04.2`); slangc is 2026.17.1. The peak is the meter's on Linux, `wait4`'s
`ru_maxrss`: the peak resident set of the largest single process of the compile, the driver's
children included. It is the process's own, so the other build on the machine (a load average of 6.6
to 7.4 over the four cores for the new form) does not move it unless memory runs short; it does move
the seconds, which are upper bounds and are not to be set beside the first table's. Nor is a
resident set the same measure as MSVC's private commit.

**The new form**, every module of the tree's 92 at main 55eb8adda, from the builds' own `.cost` files:

| Compiler | Preset | Largest peak MiB | Its seconds | Sum of the 92 peaks MiB | Sum of the seconds |
|---|---|---|---|---|---|
| Clang 18.1.3 | `linux-clang-debug` | **711** | 1.3 | 12,684 | 16.0 |
| GCC 13.3.0 | `linux-gcc-release` | **108** | 2.4 | 2,309 | 22.1 |

The largest is `visibility_resolve_rt_water_terrain_stochastic` for both. The sum is of peaks that
need not coincide, so it bounds what a build could hold at once and measures nothing; a module of a
few kilobytes already costs Clang 82 MiB and GCC 17.

**The old form**, at the base the first table names (64ed993a4), whose sixteen modules slangc wrote
here at the same 38,790,104 bytes, the largest at the same 7,074,944. One compile each, the load
average between 7.7 and 11.8 over the six; of the machine's 16,087 MiB, 14,406 were available as Clang's
largest started and 14,164 as GCC's, over twice what either took:

| Compile | Clang 18.1.3, `linux-clang-debug`: peak MiB, seconds | GCC 13.3.0, `linux-gcc-release`: peak MiB, seconds |
|---|---|---|
| `early_pipelines.cpp`, the sixteen headers holding their bytes (64ed993a4) | **6,329**, 84.1 | **5,117**, 83.7 |
| the largest module's header alone, a list of values (64ed993a4) | 1,220, 11.0 | 1,159, 15.2 |
| `early_pipelines.cpp`, the headers declaring (55eb8adda) | **280**, 3.7 | **438**, 6.2 |

So the old form cost these two about a third and a little over a quarter of MSVC's 18.5 GB, each as
its own system counts it (a resident set here, a private commit there), at about 160 bytes and 130 a
byte of SPIR-V above what the file takes without them, and the change took Clang's largest compile
of embedded bytes from 6.2 GiB to under 0.7. The compile was the base's own `compile_commands.json`
entry for the file, its compiler cache taken off the front and `-o` sent to a scratch object, after a
build of the headers it includes and nothing else: the shaders' by the targets
`engine_shaders_gfx_build` and `engine_shaders_renderer_build`, and the schemas', which those two do
not make, by naming the sixteen files `schemas/generated/schemas/include/schemas/*.h` to `ninja`. It
ran as `shader-meter <cost file> <that command>`.

**What a byte costs.** Clang's peak is a straight line in the module's bytes: over main's nine
modules of 3 to 8.4 MB at 55eb8adda, 79.0 MiB and **75.2 MiB a million bytes** of SPIR-V, each
within 0.6 MiB of the line; and the largest module of d9568e43e padded with its own bytes and
compiled alone read 794 MiB at 9.5 million bytes, 869 at 10.5 and 975 at 11.9, within 1.2 MiB of the
same line, with no step. **It crosses the 1,024 MiB ceiling at about 12.5 million bytes**, half as
much again as the largest module today. GCC's line, in `linux-gcc-release`, is 16 MiB and about 11 a
million bytes, which no module size in sight brings near the ceiling. So of these two builds the
ceiling is Clang's in practice. **Clang's line is `linux-clang-debug`'s alone**: `build.shader_pool`
holds the same ceiling in every preset that builds the tests, the address sanitizer's
(`linux-clang-asan`) among them, and what Clang takes with those presets' flags was not measured.

**What `build.shader_pool` reads** is two measurements against two ceilings, and a figure from it means
little until it says which: slangc's peak over the shader (`<stem>.cost`, ceiling 4,096 MiB,
`ENGINE_SHADER_PEAK_CEILING_MB`) and the C++ compiler's over the module's embedded bytes
(`<stem>.spv.cpp.cost`, ceiling 1,024 MiB, `ENGINE_SHADER_EMBED_CEILING_MB`).

**The two heavy modules' size, and what it costs**, as measured on two days. The table is a record and
not a ledger: a change that adds SPIR-V owes it nothing, since `build.shader_pool` is the check that
fails a build whose module has grown past a ceiling. A new measurement is for whoever changes that
ceiling, the compiler or its version, or how the bytes are embedded:

| Module | Main | SPIR-V bytes | slangc peak MiB | Clang, embedded, peak MiB | driver cold compile, minutes, card and driver named |
|---|---|---|---|---|---|
| `visibility_resolve_rt_water_terrain` | d9568e43e, 2026-12-23 | 7,612,888 | 1,784 | 652 | |
| `visibility_resolve_rt_water_terrain_stochastic` | d9568e43e, 2026-12-23 | 8,003,972 | 1,917 | 682 | |
| `visibility_resolve_rt_water_terrain` | 55eb8adda, 2026-12-24 | 8,000,192 | 1,921 | 681 | |
| `visibility_resolve_rt_water_terrain_stochastic` | 55eb8adda, 2026-12-24 | 8,406,556 | 2,087 | 711 | |

**The last column is empty because it needs a graphics card, and none was here.** No change has to
fill it; a cold compile that is timed for its own reasons can be entered with its card and driver.
The size has a second cost: **a row adding 2 MB of SPIR-V to each heavy module adds about 150 MiB to
Clang's peak for each, and also adds to what a driver compiles at a first launch** ([the resolve's
cold compile](resolve-cold-compile.md) has cold compiles measured on a named card and driver, for
the smaller modules of its day, and what drives that time, which is not the size alone).

**Reading any build tree.** `tools/embed-costs.ps1` prints the largest and the sum as JSON, with the
tree's compiler and version, and compiles nothing (`-Modules` lists every module). It prints two
groups, never added together: `embedded`, the C++ compiler over the modules' bytes, and `shaders`,
slangc over the shaders, so 711 and 2,087 for one module are two compilers' peaks. Exit 0 says every
module the configure listed is measured, in both groups; a tree that is not whole prints what it has
and exits 1. A tree with no measurement, or a file that is not one, is refused by name with exit 1;
`tools.embed_costs` (`tools/embed-costs.Tests.ps1`) holds that over trees written in the test:

```powershell
pwsh tools/embed-costs.ps1 -BuildDir build/linux-clang-debug
```

In a container that is the same line inside `tools/linux-build.ps1 -Preset <preset> -Shell`, after a
build. The GPU server has no PowerShell, so its measurements are copied and the copy is read:

```sh
cd build/linux-server && find . -name '*.cost' -o -path './shaders/*.txt' -o -name CMakeCXXCompiler.cmake | tar -cf costs.tar -T -
```

unpacked into a directory of its own, which is then the `-BuildDir` (the modules' bytes read null
there, since the SPIR-V stays behind).

## The form, its limits and its check

**The compilers' limits.** MSVC documents a limit of 16,380 characters on one literal piece (C2026),
so a piece is 4,000 bytes written `\xNN`, 16,002 characters with its quotes; the `cl` of Visual
Studio 18 joined the 1,769 pieces of the largest module into one 7 MB literal (older releases were
documented to stop at 65,535 bytes after joining; that page was not read tonight, so no release is
named here). Clang reports a literal over the 65,536
characters C++ asks a compiler to take (`-Woverlength-strings`, in `-Wpedantic`), which the data
library switches off for Clang alone; GCC does not diagnose it in C++ and keeps its flags. A `char[size]` initialized from a literal
needs room for the literal's zero, so the literal holds the first `size - 1` bytes and the zero is
the module's last byte: every SPIR-V module ends with OpFunctionEnd (`0x00010038`, its last byte
zero), and a file whose last byte is not zero is written as a list of values instead.

**What holds it.** `build.shader_pool` reads `build/<preset>/shaders/embed.txt` beside `pool.txt`
and fails when a `.spv.h` is over 1,024 bytes (`ENGINE_SHADER_EMBED_HEADER_BYTES`: it holds bytes),
when a module's translation unit is in a built library with no measurement beside it, and when one
measured over `ENGINE_SHADER_EMBED_CEILING_MB` (1,024 MiB). The measurement is the meter's: the data
library's compiler launcher is `shader-meter --beside-source .cost`, which writes
`<stem>.spv.cpp.cost` beside the source, and the library has no ccache in front (the meter would
measure ccache's process, and a module's compile is under two seconds). `tools.shader_costs` drives the check
over fixtures and the launcher over `cmake -E echo`; `tools.embed_file`
(`tools/embed-file.Tests.ps1`) reads `EmbedFile.cmake`'s output back to bytes over every byte value
0 to 255, the piece boundaries (1, 2, 3,999, 4,000, 4,001, 4,002 and 8,001 bytes), the list for a
last byte that is not zero and the refusal of an empty file, since a short literal compiles without
a word and leaves the array's tail zero; and the gfx case "embedded SPIR-V: each module
is its build's file, byte for byte" compares the sixteen resolve modules and two small ones with
the SPIR-V files the manifest names. `gfx::ShaderLibrary`'s reload from the manifest reads the
`.spv` files and is unchanged.

## The third form, not built

A host tool (`engine_host_tool()`) writing the object directly, COFF for MSVC and ELF for GCC and
Clang, would cost no compile at all. It was not chosen: B already costs a module's compile less than
two seconds and 50 MiB (MSVC's figures; Clang's memory is the section above's, and this form is the one
with no such line), which is under the noise of the build beside it, and a writer of two object
formats (sections, symbol tables, the GNU stack note an ELF linker warns without, what LTO and the
sanitizers expect of an object) is code to keep right for no measurable gain.

## What the change costs a tree once

Every `.spv.h` and `.spv.cpp` is written by the embed step again (its command changed; the largest
module's step is about 23 s of CMake, the same as before: it was 23.9 s for the old form and 22.9 s
for the new, measured by hand); the SPIR-V is not compiled again; the 70 data translation units
compile (33.8 s of compiler in all, no ccache in front of them); every source that includes a
`.spv.h` compiles once more, now without the bytes; and every binary that links a shader library
links again. On this base the first `msvc-debug` build of the branch in a warm slot was 1,075
steps.
