# clang-tidy, run by the build

The repository's rules are held by checks: a lint for the banned containers, a size table, a
documentation check. A `.clang-tidy` has stood at the root since the build system's first commit
with a considered list of checks, and until roadmap T16 nothing ran it, so nobody knew whether it
would say ten things about the tree or ten thousand. This page is what T16 found and built
(2026-12-23): a build switch that compiles the engine's modules through clang-tidy, the count of
what it says about the tree as it is, a list of the modules where a finding now stops the build,
and what the switch costs.

## The switch

`ENGINE_CLANG_TIDY` (`cmake/EngineOptions.cmake`, **off** in every preset and in CI) is a CMake
option. On, every target that `engine_module()` and `engine_app()` make compiles each of its
sources through clang-tidy first, with the root's `.clang-tidy`, and then through the compiler as
before (`cmake/EngineClangTidy.cmake`, CMake's `CXX_CLANG_TIDY`):

```
cmake --preset linux-clang-debug -B build/linux-clang-tidy -DENGINE_CLANG_TIDY=ON
cmake --build build/linux-clang-tidy 2>&1 | tee <a log outside the repository>
pwsh tools/tidy-survey.ps1 -Log <that log> -Modules build/linux-clang-tidy/modules.json
```

A build directory of its own keeps the everyday `build/linux-clang-debug` as it was; the switch
changes no object, only what runs before each compile.

- **What goes through tidy**: the library of every module that has sources and every app's
  executable. On 2026-12-23 that was 607 translation units of `linux-clang-debug`: 24 in `core/`,
  37 in `foundation/`, 308 in `domain/`, 155 in `systems/`, 83 in `apps/`.
- **What does not**: a module's tests and its bench, the fuzz targets, a game module
  (`engine_game_module()`), the embedded shaders' libraries, every third-party target and the host
  tools (`tools/schemac`): none of them is made by those two functions. A source under the build
  directory is marked `SKIP_LINTING`, so schemac's generated code, which is compiled as a module's
  source, is not read either. A header-only module has no unit of its own; its headers are read
  through the units that include them.
- **The compiler's own tidy**: the configure looks for `clang-tidy-<the compiler's major>` and then
  `clang-tidy`, and stops under any compiler that is not Clang. A tidy of another release has
  another list of checks, and its count is a count of something else. The CI's Linux job installs
  `clang` and not the `clang-tidy` package, so a job with the switch on has a package to add (T432).
- **Which headers**: the root file's `HeaderFilterRegex` is unanchored, and would take a generated
  header under `build/<preset>/core/...` for the engine's. The build passes its own
  `--header-filter` instead, anchored at the checkout: the six layer directories, for a module that
  is not on the adoption list. The root's `.clang-tidy` itself is unchanged by T16: its checks and
  options are what they were.
- **With the switch off nothing changes**: `compile_commands.json` of `linux-clang-debug` is the
  same bytes before and after T16's change (compared whole, 7.6 MB).

## The survey

Taken on 2026-12-23 with clang-tidy 18.1.3 (Ubuntu 24.04's, the release of the CI's Clang), over the
tree at `d9568e43`, `linux-clang-debug` with precompiled headers off, the adoption list empty, all
607 units, one build. `tools/tidy-survey.ps1` counts the build's log:

- A header's finding is printed once for every unit that includes the header (86,535 finding lines
  in this log), so a finding is counted **once per file, line, column and check**.
- A finding belongs to the module whose directory holds the file, wherever the unit that said it
  lives.
- Tests, benches and generated code were not read (above), so these are counts of engine code.

**6,111 distinct findings in the six layer directories, over 68 checks and 89 of the 92 module
directories.**

### By family and layer

| Family | core | foundation | domain | systems | apps | game | All |
|---|---:|---:|---:|---:|---:|---:|---:|
| readability | 140 | 190 | 2790 | 563 | 346 | 0 | 4029 |
| modernize | 69 | 60 | 300 | 147 | 74 | 0 | 650 |
| bugprone | 37 | 18 | 415 | 94 | 39 | 0 | 603 |
| misc | 42 | 55 | 231 | 180 | 70 | 0 | 578 |
| performance | 2 | 17 | 82 | 41 | 53 | 0 | 195 |
| cppcoreguidelines | 8 | 4 | 33 | 8 | 3 | 0 | 56 |
| **all** | 298 | 344 | 3851 | 1033 | 585 | 0 | 6111 |

### By check

"Modules" is how many module directories hold at least one finding of the check.

| Check | Findings | Modules |
|---|---:|---:|
| `readability-isolate-declaration` | 1719 | 52 |
| `readability-simplify-boolean-expr` | 636 | 56 |
| `misc-const-correctness` | 550 | 55 |
| `readability-identifier-naming` | 385 | 56 |
| `readability-redundant-member-init` | 354 | 28 |
| `readability-implicit-bool-conversion` | 298 | 31 |
| `bugprone-implicit-widening-of-multiplication-result` | 200 | 41 |
| `readability-named-parameter` | 176 | 46 |
| `bugprone-incorrect-roundings` | 152 | 24 |
| `modernize-loop-convert` | 146 | 35 |
| `modernize-use-std-numbers` | 144 | 35 |
| `modernize-return-braced-init-list` | 131 | 40 |
| `modernize-raw-string-literal` | 109 | 19 |
| `readability-inconsistent-declaration-parameter-name` | 104 | 29 |
| `modernize-use-auto` | 90 | 30 |
| `readability-use-anyofallof` | 88 | 30 |
| `performance-enum-size` | 76 | 18 |
| `performance-inefficient-string-concatenation` | 71 | 14 |
| `readability-qualified-auto` | 62 | 22 |
| `bugprone-unchecked-optional-access` | 58 | 10 |
| `cppcoreguidelines-pro-type-member-init` | 54 | 29 |
| `readability-convert-member-functions-to-static` | 52 | 21 |
| `bugprone-integer-division` | 49 | 15 |
| `readability-make-member-function-const` | 29 | 14 |
| `bugprone-narrowing-conversions` | 26 | 7 |
| `readability-redundant-casting` | 25 | 10 |
| `readability-container-size-empty` | 24 | 11 |
| `performance-no-int-to-ptr` | 22 | 4 |
| `bugprone-macro-parentheses` | 21 | 6 |
| `bugprone-misplaced-widening-cast` | 20 | 11 |
| `bugprone-multi-level-implicit-pointer-conversion` | 20 | 4 |
| `readability-redundant-inline-specifier` | 19 | 6 |
| `misc-misplaced-const` | 18 | 1 |
| `readability-container-data-pointer` | 18 | 9 |
| `bugprone-branch-clone` | 17 | 11 |
| `performance-move-const-arg` | 14 | 7 |
| `readability-suspicious-call-argument` | 13 | 8 |
| `bugprone-suspicious-memory-comparison` | 12 | 4 |
| `performance-unnecessary-value-param` | 12 | 7 |
| `bugprone-sizeof-expression` | 11 | 1 |
| `readability-function-size` | 9 | 6 |
| `modernize-deprecated-headers` | 7 | 2 |
| `readability-non-const-parameter` | 6 | 3 |
| `bugprone-too-small-loop-variable` | 5 | 2 |
| `modernize-macro-to-enum` | 5 | 1 |
| `modernize-use-default-member-init` | 5 | 2 |
| `readability-avoid-return-with-void-value` | 5 | 1 |
| `bugprone-inc-dec-in-conditions` | 4 | 4 |
| `bugprone-casting-through-void` | 3 | 2 |
| `misc-confusable-identifiers` | 3 | 3 |
| `misc-redundant-expression` | 3 | 3 |
| `misc-use-anonymous-namespace` | 3 | 3 |
| `modernize-concat-nested-namespaces` | 3 | 3 |
| `modernize-use-starts-ends-with` | 3 | 2 |
| `readability-duplicate-include` | 3 | 2 |
| `bugprone-signed-char-misuse` | 2 | 1 |
| `bugprone-use-after-move` | 2 | 2 |
| `cppcoreguidelines-virtual-class-destructor` | 2 | 1 |
| `modernize-pass-by-value` | 2 | 2 |
| `modernize-use-using` | 2 | 1 |
| `readability-static-accessed-through-instance` | 2 | 1 |
| `bugprone-assignment-in-if-condition` | 1 | 1 |
| `misc-unused-using-decls` | 1 | 1 |
| `modernize-make-unique` | 1 | 1 |
| `modernize-use-emplace` | 1 | 1 |
| `modernize-use-equals-default` | 1 | 1 |
| `readability-avoid-const-params-in-decls` | 1 | 1 |
| `readability-redundant-declaration` | 1 | 1 |

### By module

All 92 module directories under the six layers, with the three largest checks of each. Three have
no finding: `domain/water_state`, `systems/kinematics` and `apps/engine_image`. `core/containers`,
`core/hash` and `core/math` are header-only and are counted through the units that include them.

| Module | Findings | Checks | The largest |
|---|---:|---:|---|
| `core/base` | 7 | 3 | `modernize-macro-to-enum` 5, `bugprone-macro-parentheses` 1, `readability-identifier-naming` 1 |
| `core/containers` | 32 | 4 | `bugprone-multi-level-implicit-pointer-conversion` 11, `bugprone-sizeof-expression` 11, `readability-identifier-naming` 9 |
| `core/hash` | 11 | 4 | `readability-identifier-naming` 4, `readability-isolate-declaration` 3, `bugprone-implicit-widening-of-multiplication-result` 2 |
| `core/ids` | 1 | 1 | `cppcoreguidelines-pro-type-member-init` 1 |
| `core/jobs` | 13 | 8 | `readability-simplify-boolean-expr` 3, `readability-convert-member-functions-to-static` 2, `readability-named-parameter` 2 |
| `core/json` | 20 | 5 | `modernize-return-braced-init-list` 10, `readability-simplify-boolean-expr` 4, `readability-isolate-declaration` 3 |
| `core/log` | 22 | 4 | `misc-const-correctness` 18, `modernize-raw-string-literal` 2, `cppcoreguidelines-pro-type-member-init` 1 |
| `core/math` | 75 | 10 | `readability-identifier-naming` 37, `readability-isolate-declaration` 18, `modernize-use-auto` 6 |
| `core/memory` | 14 | 8 | `bugprone-multi-level-implicit-pointer-conversion` 4, `readability-simplify-boolean-expr` 3, `readability-named-parameter` 2 |
| `core/platform` | 44 | 14 | `modernize-raw-string-literal` 13, `modernize-deprecated-headers` 6, `readability-isolate-declaration` 5 |
| `core/profiling` | 40 | 8 | `misc-const-correctness` 17, `modernize-raw-string-literal` 15, `readability-isolate-declaration` 3 |
| `core/schema` | 18 | 10 | `readability-identifier-naming` 6, `readability-redundant-member-init` 2, `readability-simplify-boolean-expr` 2 |
| `core/time` | 1 | 1 | `cppcoreguidelines-pro-type-member-init` 1 |
| `foundation/bench` | 16 | 6 | `misc-const-correctness` 9, `bugprone-implicit-widening-of-multiplication-result` 3, `bugprone-macro-parentheses` 1 |
| `foundation/content_class` | 27 | 5 | `readability-implicit-bool-conversion` 11, `modernize-loop-convert` 10, `performance-inefficient-string-concatenation` 4 |
| `foundation/gpu_lock` | 22 | 10 | `readability-isolate-declaration` 5, `misc-const-correctness` 4, `bugprone-implicit-widening-of-multiplication-result` 3 |
| `foundation/hotload` | 30 | 7 | `performance-enum-size` 9, `readability-identifier-naming` 9, `misc-const-correctness` 5 |
| `foundation/image` | 30 | 8 | `readability-identifier-naming` 21, `modernize-use-default-member-init` 3, `bugprone-incorrect-roundings` 1 |
| `foundation/input` | 11 | 7 | `readability-identifier-naming` 3, `readability-use-anyofallof` 3, `cppcoreguidelines-pro-type-member-init` 1 |
| `foundation/io` | 14 | 7 | `readability-simplify-boolean-expr` 3, `readability-use-anyofallof` 3, `bugprone-implicit-widening-of-multiplication-result` 2 |
| `foundation/net` | 26 | 7 | `misc-const-correctness` 17, `readability-make-member-function-const` 4, `bugprone-implicit-widening-of-multiplication-result` 1 |
| `foundation/profiler` | 18 | 5 | `modernize-raw-string-literal` 12, `readability-isolate-declaration` 3, `bugprone-incorrect-roundings` 1 |
| `foundation/scripting` | 97 | 8 | `readability-identifier-naming` 65, `readability-implicit-bool-conversion` 13, `misc-const-correctness` 6 |
| `foundation/store` | 8 | 4 | `readability-identifier-naming` 5, `bugprone-branch-clone` 1, `modernize-concat-nested-namespaces` 1 |
| `foundation/tunables` | 29 | 5 | `misc-const-correctness` 11, `modernize-return-braced-init-list` 10, `readability-simplify-boolean-expr` 5 |
| `foundation/window` | 16 | 7 | `modernize-return-braced-init-list` 5, `readability-convert-member-functions-to-static` 3, `modernize-use-auto` 2 |
| `domain/anim` | 4 | 3 | `readability-isolate-declaration` 2, `performance-enum-size` 1, `readability-redundant-member-init` 1 |
| `domain/assets` | 31 | 16 | `readability-isolate-declaration` 7, `readability-simplify-boolean-expr` 4, `bugprone-implicit-widening-of-multiplication-result` 3 |
| `domain/atlas` | 19 | 5 | `bugprone-implicit-widening-of-multiplication-result` 12, `readability-isolate-declaration` 4, `modernize-loop-convert` 1 |
| `domain/audio` | 49 | 13 | `readability-named-parameter` 14, `bugprone-implicit-widening-of-multiplication-result` 10, `readability-inconsistent-declaration-parameter-name` 6 |
| `domain/authored` | 8 | 5 | `readability-named-parameter` 3, `readability-isolate-declaration` 2, `performance-unnecessary-value-param` 1 |
| `domain/bridges` | 41 | 6 | `readability-isolate-declaration` 33, `readability-inconsistent-declaration-parameter-name` 3, `readability-named-parameter` 2 |
| `domain/caves` | 134 | 13 | `readability-isolate-declaration` 104, `modernize-raw-string-literal` 7, `modernize-use-std-numbers` 4 |
| `domain/channels` | 274 | 17 | `readability-isolate-declaration` 155, `readability-implicit-bool-conversion` 41, `readability-identifier-naming` 17 |
| `domain/city` | 59 | 18 | `readability-isolate-declaration` 17, `readability-qualified-auto` 7, `readability-identifier-naming` 6 |
| `domain/content_build` | 15 | 6 | `misc-const-correctness` 4, `performance-inefficient-string-concatenation` 4, `readability-named-parameter` 4 |
| `domain/cover` | 15 | 9 | `modernize-loop-convert` 3, `readability-inconsistent-declaration-parameter-name` 3, `modernize-use-std-numbers` 2 |
| `domain/deadwood` | 51 | 11 | `readability-isolate-declaration` 20, `readability-implicit-bool-conversion` 15, `bugprone-narrowing-conversions` 3 |
| `domain/doc` | 49 | 13 | `readability-isolate-declaration` 9, `misc-const-correctness` 7, `modernize-return-braced-init-list` 7 |
| `domain/dwellings` | 17 | 5 | `readability-isolate-declaration` 8, `readability-suspicious-call-argument` 4, `bugprone-branch-clone` 2 |
| `domain/ecs` | 32 | 11 | `misc-const-correctness` 8, `bugprone-implicit-widening-of-multiplication-result` 7, `modernize-use-auto` 4 |
| `domain/events` | 12 | 7 | `bugprone-too-small-loop-variable` 4, `bugprone-implicit-widening-of-multiplication-result` 2, `readability-simplify-boolean-expr` 2 |
| `domain/flora` | 633 | 29 | `readability-simplify-boolean-expr` 315, `readability-isolate-declaration` 125, `readability-implicit-bool-conversion` 33 |
| `domain/geometry` | 150 | 23 | `readability-isolate-declaration` 31, `bugprone-implicit-widening-of-multiplication-result` 20, `readability-redundant-member-init` 15 |
| `domain/gfx` | 377 | 27 | `readability-redundant-member-init` 78, `readability-isolate-declaration` 60, `readability-identifier-naming` 34 |
| `domain/landform` | 87 | 11 | `readability-isolate-declaration` 35, `modernize-loop-convert` 14, `readability-container-size-empty` 13 |
| `domain/litter` | 49 | 10 | `readability-isolate-declaration` 17, `readability-implicit-bool-conversion` 9, `bugprone-narrowing-conversions` 6 |
| `domain/materials` | 8 | 4 | `readability-simplify-boolean-expr` 4, `modernize-return-braced-init-list` 2, `modernize-raw-string-literal` 1 |
| `domain/matgen` | 165 | 5 | `readability-isolate-declaration` 84, `bugprone-incorrect-roundings` 77, `modernize-use-std-numbers` 2 |
| `domain/nav` | 50 | 11 | `readability-redundant-member-init` 18, `misc-const-correctness` 16, `readability-identifier-naming` 5 |
| `domain/physics` | 47 | 10 | `readability-redundant-member-init` 17, `misc-const-correctness` 13, `modernize-return-braced-init-list` 7 |
| `domain/protocol` | 104 | 17 | `misc-const-correctness` 27, `readability-named-parameter` 17, `modernize-return-braced-init-list` 16 |
| `domain/rocks` | 286 | 21 | `readability-isolate-declaration` 138, `readability-implicit-bool-conversion` 35, `readability-simplify-boolean-expr` 31 |
| `domain/routes` | 59 | 9 | `readability-isolate-declaration` 31, `readability-implicit-bool-conversion` 9, `readability-inconsistent-declaration-parameter-name` 9 |
| `domain/ruins` | 35 | 11 | `readability-isolate-declaration` 9, `readability-redundant-member-init` 8, `modernize-raw-string-literal` 5 |
| `domain/scene_gen` | 70 | 14 | `readability-isolate-declaration` 37, `readability-qualified-auto` 7, `readability-named-parameter` 4 |
| `domain/sim` | 35 | 11 | `modernize-loop-convert` 19, `modernize-return-braced-init-list` 5, `readability-identifier-naming` 2 |
| `domain/sky` | 24 | 5 | `bugprone-unchecked-optional-access` 17, `modernize-use-std-numbers` 3, `readability-simplify-boolean-expr` 2 |
| `domain/soil` | 42 | 8 | `readability-isolate-declaration` 16, `misc-const-correctness` 11, `readability-implicit-bool-conversion` 7 |
| `domain/structures` | 101 | 5 | `readability-isolate-declaration` 87, `bugprone-incorrect-roundings` 6, `modernize-loop-convert` 3 |
| `domain/terrain` | 48 | 10 | `readability-isolate-declaration` 15, `bugprone-implicit-widening-of-multiplication-result` 9, `readability-identifier-naming` 9 |
| `domain/texture` | 25 | 9 | `modernize-use-std-numbers` 5, `readability-isolate-declaration` 4, `modernize-return-braced-init-list` 3 |
| `domain/tileset` | 86 | 17 | `readability-isolate-declaration` 37, `bugprone-implicit-widening-of-multiplication-result` 9, `readability-simplify-boolean-expr` 8 |
| `domain/tissue` | 119 | 23 | `bugprone-implicit-widening-of-multiplication-result` 21, `readability-simplify-boolean-expr` 12, `readability-implicit-bool-conversion` 9 |
| `domain/village` | 143 | 17 | `readability-isolate-declaration` 118, `bugprone-integer-division` 3, `readability-named-parameter` 3 |
| `domain/walls` | 139 | 11 | `readability-isolate-declaration` 108, `misc-const-correctness` 10, `modernize-use-std-numbers` 4 |
| `domain/water_state` | 0 | 0 |  |
| `domain/wetland` | 68 | 11 | `readability-implicit-bool-conversion` 29, `readability-isolate-declaration` 17, `readability-simplify-boolean-expr` 6 |
| `domain/wind_field` | 91 | 8 | `readability-isolate-declaration` 43, `readability-implicit-bool-conversion` 35, `readability-redundant-casting` 7 |
| `systems/animation` | 51 | 15 | `modernize-use-auto` 25, `readability-named-parameter` 6, `bugprone-implicit-widening-of-multiplication-result` 3 |
| `systems/audio_system` | 1 | 1 | `readability-redundant-member-init` 1 |
| `systems/doc_scene` | 1 | 1 | `modernize-return-braced-init-list` 1 |
| `systems/kinematics` | 0 | 0 |  |
| `systems/muscle` | 12 | 10 | `readability-implicit-bool-conversion` 2, `readability-simplify-boolean-expr` 2, `cppcoreguidelines-pro-type-member-init` 1 |
| `systems/muscle_sim` | 5 | 3 | `modernize-use-auto` 3, `bugprone-suspicious-memory-comparison` 1, `readability-redundant-member-init` 1 |
| `systems/npc` | 21 | 7 | `modernize-use-auto` 10, `readability-identifier-naming` 3, `misc-const-correctness` 2 |
| `systems/renderer` | 549 | 38 | `misc-const-correctness` 113, `readability-simplify-boolean-expr` 88, `readability-redundant-member-init` 62 |
| `systems/scatter` | 27 | 11 | `readability-isolate-declaration` 10, `modernize-raw-string-literal` 4, `bugprone-unchecked-optional-access` 2 |
| `systems/scene_collision` | 93 | 14 | `readability-redundant-member-init` 36, `misc-const-correctness` 33, `readability-implicit-bool-conversion` 6 |
| `systems/volumetrics` | 25 | 2 | `readability-isolate-declaration` 24, `modernize-use-auto` 1 |
| `systems/water` | 110 | 14 | `readability-isolate-declaration` 57, `readability-redundant-member-init` 12, `modernize-use-std-numbers` 10 |
| `systems/water_live` | 51 | 14 | `readability-isolate-declaration` 11, `bugprone-unchecked-optional-access` 7, `misc-const-correctness` 6 |
| `systems/world` | 37 | 12 | `misc-const-correctness` 20, `readability-identifier-naming` 3, `readability-use-anyofallof` 3 |
| `systems/world_sound` | 50 | 10 | `readability-isolate-declaration` 22, `readability-redundant-member-init` 13, `bugprone-incorrect-roundings` 4 |
| `apps/engine_cli` | 1 | 1 | `readability-isolate-declaration` 1 |
| `apps/engine_content` | 195 | 22 | `readability-isolate-declaration` 106, `modernize-raw-string-literal` 18, `performance-inefficient-string-concatenation` 17 |
| `apps/engine_editor` | 39 | 10 | `misc-const-correctness` 9, `readability-implicit-bool-conversion` 8, `performance-inefficient-string-concatenation` 7 |
| `apps/engine_host` | 33 | 15 | `readability-named-parameter` 7, `modernize-raw-string-literal` 5, `misc-const-correctness` 4 |
| `apps/engine_image` | 0 | 0 |  |
| `apps/engine_input` | 3 | 3 | `misc-const-correctness` 1, `modernize-use-auto` 1, `readability-simplify-boolean-expr` 1 |
| `apps/engine_view` | 268 | 32 | `readability-redundant-member-init` 49, `misc-const-correctness` 44, `readability-named-parameter` 35 |
| `apps/mcp_bridge` | 46 | 15 | `performance-unnecessary-value-param` 6, `readability-named-parameter` 6, `misc-const-correctness` 4 |

### What the count is made of

The list was never read against this code, and it shows. Each of the following is left as it is
(T16 changes no check and no option); they are the decisions the next row needs before the list
can grow much.

- **`readability-isolate-declaration`, 1,719 (28% of everything).** `f32 x, y, z;` and
  `i64 ia, ib;` (`core/json/src/json_value.cpp:182`). It is a style the tree uses throughout its
  geometry code (155 in `domain/channels`, 138 in `domain/rocks`, 118 in `domain/village`). Either
  the tree's style changes or the check goes; no finding of it is a fault.
- **`readability-identifier-naming`, 385, of which 162 are type aliases.** The file's
  `TypeAliasCase: lower_case` is right for the standard-library-style aliases `AGENTS.md` keeps on
  containers (`size_type`, `iterator`) and wrong for every other alias, which `AGENTS.md` writes in
  `PascalCase` as a type: `using AssertHook = ...` (`core/base/include/core/base/assert.h:15`),
  `Sha1Digest`, `JobFn`, `JsonValue::Array`. The option cannot say both. It is what keeps
  `core/base`, `core/hash`, `core/jobs` and `core/json` off the adoption list: each would need a
  suppression on a line whose name is right by the project's own rule. A further 91 are `constexpr`
  locals without the `k_` prefix and 78 are parameters.
- **`readability-simplify-boolean-expr`, 636, nearly all "can be simplified by De Morgan's
  theorem".** 589 are in plain code, and the commonest shape is a range guard,
  `if (!(x >= lo && x <= hi))`, the idiom of `domain/flora`'s parameter validation (315 findings
  in that module). It is written that way so that a NaN fails it; rewritten with the comparisons
  flipped it would let a NaN through. What the check's own fix writes for a float was not tried.
  47 more are on a line of `ENGINE_ASSERT` or `ENGINE_VERIFY`, whose `if (!(expr))` is the macro's
  and not the author's; the check has an `IgnoreMacros` option in this release.
- **`misc-const-correctness`, 550, of which 153 are a lock guard** (`std::lock_guard lock(m);`
  wanted `const`). Harmless to apply and mechanical; `core/log` took its 18 in T16.
- **`modernize-use-std-numbers`, 144**: a literal π where `std::numbers` has one
  (`core/math/include/core/math/math.h:19`). Where a module's bytes must match across toolchains
  the constant's spelling is part of what was pinned, so this is not one to apply blind.
- **`bugprone-incorrect-roundings`, 152** (77 in `domain/matgen`): `static_cast<i64>(x + 0.5)`,
  for which the check proposes `lround`. That is a C library call, and some of this code's bytes
  are pinned across toolchains: where the finding matters the mend is the tree's own rounding.
- **`performance-enum-size`, 76**: an enum whose base type is wider than its values need
  (`enum class Key : u16`, `foundation/window/include/foundation/window/window.h:41`). An enum's
  width can be part of a format or a size-table entry, which the check cannot know. Like every
  `performance-*` finding it is not touched without the module's bench before and after.
- **`readability-redundant-member-init`, 354** (`std::span<...> aliases{};`), and
  **`readability-implicit-bool-conversion`, 298** (`(i & 1) ? a : b`): style, and the tree writes
  both on purpose in many places.

And the part worth reading first, because a finding there can be a fault. None of these was read
for T16 beyond its line:

| Check | Findings | Where |
|---|---:|---|
| `bugprone-use-after-move` | 2 | `domain/flora/src/shrub_growth.cpp:280`, `foundation/net/src/server.cpp:271` |
| `bugprone-unchecked-optional-access` | 58 | 17 in `domain/sky`, the rest in nine other modules |
| `bugprone-suspicious-memory-comparison` | 12 | a `memcmp` over a `Vec3`, a `Vec4` or a struct with padding: `domain/tissue/src/validate.cpp` (4), `systems/renderer` (5), `domain/tissue/src/layered.cpp`, `systems/muscle_sim/src/muscle_sim.cpp`, `apps/engine_content/normal_cases.cpp` |
| `bugprone-too-small-loop-variable` | 5 | `domain/events/src/events.cpp` (4, a `u16` counter against a `size_type` bound), `domain/village/src/houses.cpp:1060` |
| `bugprone-signed-char-misuse` | 2 | `domain/audio/src/decoder.cpp:90` and `:91` |
| `misc-redundant-expression` | 3 | `domain/city/src/building.cpp:679`, `systems/renderer/src/scene_renderer.cpp:1609`, `systems/world/src/document_tiles.cpp:68` |
| `bugprone-assignment-in-if-condition` | 1 | `systems/renderer/src/gpu_scene_micromaps.cpp:546` |

## The adoption list

`cmake/clang-tidy-adopted.txt` names the modules in which a finding is an **error**. It sits beside
the other lists the configure reads (`cmake/test-costs.txt`, `cmake/shader-costs.txt`), because the
configure is what reads it. The idea is the lint's `Pending` list turned round: the tree starts
with everything owed and a module is taken off the debt by name.

With the switch on, an adopted module's units run with `--warnings-as-errors=*` and a header
filter of **the adopted modules' directories**, its own among them. So its build stops on a finding
in its own sources and in a header of any adopted module, and never on a header of a dependency
that has not been adopted: `core/log` includes `core/platform`'s headers, and `core/platform`'s 44
findings do not hold it. Every other module is as the survey ran it: findings are lines in the log.

The rules, held by the configure of every preset whatever the switch says
(`engine_clang_tidy_read_list`, `engine_clang_tidy_finalize`):

- One module a line, by the name its `engine_module()` or `engine_app()` declares, and nothing else
  on the line; a comment has `#` in its first column. A line with no module is refused.
- Sorted, each name once.
- A name that nothing declares is refused, so a module that is renamed or removed leaves the list
  in the same change. A capability this configuration has switched off is not refused
  (`ENGINE_MINIMAL` still configures); an app that only some platforms declare should not be listed
  until that case is handled.
- A module joins when a build with the switch on is clean for it, made so by **mending the code**.
  A suppression (`// NOLINT(<check>): <reason>`) is for a line where the check is wrong, with the
  reason on the line; T16 wrote none.

Two tests hold it (`cmake/CheckClangTidy.cmake`, both in `ctest -L build`):

- `build.clang_tidy.self_test`, in every configuration: the list's rules over lists written in the
  check (out of order, twice, a line with a reason and no module, a directory for a name), and
  that the checked-in list passes them.
- `build.clang_tidy.adopted`, registered where the compiler is Clang and its clang-tidy is
  installed, and nowhere else (it is never passed unrun): a small project of the check's own,
  configured with the switch on, in which an adopted module with a `NULL` stops its build by the
  check's name (`[modernize-use-nullptr,-warnings-as-errors]`), the same source in a module off the
  list builds and says the finding, an adopted module is not held to a header of the one off the
  list nor to a generated source, and a list naming a module nobody declared stops the configure.

### What is adopted

Four modules of `core/`, the smallest the survey found that need no decision from the section
above. Their 38 findings were mended in the code:

| Module | Findings | What was mended |
|---|---:|---|
| `ids` | 1 | the per-thread generator's state array is initialized where it is declared |
| `time` | 1 | `GameClock::us_per_tick_` has an initializer (the constructor set it through `set_rate`) |
| `memory` | 14 | the alignment asserts say `std::has_single_bit(align)`, and `register_tag`'s one check of two things is two checks, which takes De Morgan out of an assert line; `64 * 1024` is multiplied as `usize`; the unnamed parameters of the two `deallocate` are named in comments; `ArenaAlloc::allocate` is `const`; a cast through `void*` is one `reinterpret_cast`; the stack arrays are copied and compared by the array's address; the tracking table's entry has initializers; a lock guard is `const` |
| `log` | 22 | 17 lock guards and the assert hook's category are `const`; `Field`'s value and kind have initializers; a loop is `std::ranges::any_of`; two escaped JSON fragments are raw string literals |

No `performance-*` finding was among them, and none of the mends is in a loop a bench measures:
the asserts are debug-only, and `Field`'s initializers are overwritten by every `log::field()`.
What "clean" means here is the list's own meaning: the four modules' units build with the switch
on and every finding an error. A header of theirs is read through adopted units only, so a finding
that only another module's unit would reach in one of their headers is not held; the survey, which
read them from all 607 units, found none beyond the 38.

## The cost

Every figure is from one cloud machine (four cores, 15 GB, no GPU) shared with other builds, taken
while holding that machine's one tree-build lock, so no other whole-tree build ran beside it but
smaller ones did; the load average is given with each. They are comparisons between runs on that
machine and not costs.

| What | Wall | Load average |
|---|---:|---|
| The survey: the 607 units through tidy and the compiler, with what they need generated first (schemac, the shaders), `-j4`, the shared compiler cache on | 4,841 s | 3.8 at the start, 4.1 at the end, up to 13 between |
| The whole of `linux-clang-debug` with the switch off, 3,114 steps, `-j4`, after T16's mends to `core` headers (so the compiler cache had none of the engine's units, and had the third-party ones) | 2,601 s | 2.1 at the start, 4.9 at the end |
| `core/` and `foundation/`, 61 units, switch **off**, compiler cache disabled, two runs | 46.6 s, 33.1 s | 5.5, 6.2 |
| The same 61 units, switch **on**, compiler cache disabled, two runs | 283.1 s, 270.0 s | 6.2, 11.3 |
| `domain/gfx`, 30 units, switch **off**, compiler cache disabled, two runs | 16.9 s, 14.4 s | 10.9, 8.6 |
| The same 30 units, switch **on**, compiler cache disabled, two runs | 145.0 s, 107.7 s | 9.7, 4.5 |

**The ratio**, on the two subsets, compiler cache disabled on both sides so that neither side is a
cache hit: the switch on took **6.9 times** the switch off
for `core/` and `foundation/` (the two runs' means, 276.6 s against 39.8 s) and **8.1 times** for
`domain/gfx` (126.4 s against 15.6 s); by the faster run of each pair, 8.2 and 7.5. The runs
alternated off and on, each after removing the subset's objects, and the load beside them moved
between 4.5 and 11.3, which is most of the spread between a pair's two runs. So a unit through
tidy costs about seven to eight times its debug compile on this machine.

That is the ratio for the units tidy reads. A whole build also compiles the tests, the benches and
the third-party code and links, none of which tidy touches, so the whole tree's ratio is smaller:
adding the survey's 4,841 s to the whole build's 2,601 s gives about 2.9, an estimate from two runs
under different loads and not a measurement.

Two whole-tree builds more, cache off, did not fit the day beside the other rows' builds, which is
why the ratio is a subset's. Tidy's part is not cached: the compiler cache serves the object and
tidy runs again, so with a warm cache the switch costs nearly all of what it costs cold, and a
build that was minutes becomes one of more than an hour. That is the reason the switch is off in
every preset, and the reason a CI job should build the adopted modules' targets alone.

## What is owed

Roadmap T432:

- **The decisions** "What the count is made of" lists: the declaration style, the alias case, De
  Morgan on a range guard and in a macro, and the three checks whose proposed mend is not the
  tree's. They are the owner's, and T16 changed no check to make a count smaller.
- **The seven checks whose findings can be faults**, read line by line.
- **The next modules**: the rest of `core/` (`base`, `hash`, `jobs` and `json` wait on the alias
  decision; `containers`, `math`, `platform`, `profiling` and `schema` are larger), then
  `foundation/`. A `performance-*` finding in a hot path waits for the module's bench.
- **A CI job** with the switch on over the adopted modules' targets, and the `clang-tidy` package
  in the Linux job's install line.
- **Tests and benches** go through no tidy today. Whether they should is open: doctest's macros
  were not surveyed.
- **Windows**: no MSVC configure or build of this change was run. With the switch off the change
  to a Windows build is the list's reading at configure and one test (`build.clang_tidy.self_test`);
  `build.clang_tidy.adopted` is not registered under MSVC.
