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
measured before the change: the Linux containers' script has no way to put a launcher in front of
one target, and a base-tree container build for the one number was more than the night's machine
could give. After the change both containers compile every module's translation unit through the
meter (its peak there is the resident set, `wait4`'s `ru_maxrss`, the compiler driver's children
included), and `build.shader_pool` passed in `linux-clang-debug` and `linux-gcc-release` on
2026-12-03, so each was under the 1,024 MiB ceiling; the figures themselves stay in the containers'
volumes.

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
two seconds and 50 MiB, which is under the noise of the build beside it, and a writer of two object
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
