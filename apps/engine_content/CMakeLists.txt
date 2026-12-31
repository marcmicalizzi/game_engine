# engine-content: the content build on the command line (docs/plan/07-content-pipeline.md §7.3).
# Imports a glTF file, validates it, clusters it per material on the job system's performance
# pool, and writes the .clusters container the renderer loads; `build-all` does that for a
# manifest of meshes, `texture` builds one image into a block-compressed `.tex` (and `build` does it
# for every image a mesh samples), and `info` and `stats` read one back. `limit-dump` is the
# limit-surface conformance exchange with the authoring side, `normal-cases` its footpoint-normal
# edge cases one by one, `tissue` reads, validates and reports tissue definitions
# (docs/subsystems/tissue.md), `ruins` assembles ruined buildings (docs/subsystems/ruins.md), and
# `city` makes Island City's plan, buildings, proxy fragments and E18's yield
# (docs/subsystems/city.md).
#
# `tissue` needs the tissue capability, which needs physics, and both are optional (ADR-0027). An
# app is not a capability and cannot declare `engine_capability_requires`, so it does what
# engine-view does for `--animate`: link the module when this configuration has it, define
# ENGINE_CONTENT_TISSUE so the commands compile, and otherwise build an engine-content that refuses
# `tissue` with a sentence. `msvc-minimal` is the proof that the second half works.
set(_content_deps base containers math hash time log platform jobs io json geometry materials
    assets atlas texture content_build image tunables)
set(_content_tests tests/content_tests.cpp tests/determinism_tests.cpp tests/limit_dump_tests.cpp
    tests/normal_cases_tests.cpp tests/texture_tests.cpp tests/ground_tests.cpp tests/facts_tests.cpp
    tests/static_kit_tests.cpp tests/town_kit_tests.cpp tests/pdb_name_tests.cpp
    tests/held_borders_tests.cpp)
if(TARGET engine::tissue)
  list(APPEND _content_deps tissue schemas)
  list(APPEND _content_tests tests/tissue_tests.cpp)
endif()
# `ruins` and `ruins-kit` the same way, with the ruins capability (docs/subsystems/ruins.md). The
# golden hash of a fixed seed lives in tests/determinism_tests.cpp beside the content build's rows,
# and is compiled only where the command exists.
if(TARGET engine::ruins)
  list(APPEND _content_deps ruins schema schemas)
  list(APPEND _content_tests tests/ruins_tests.cpp)
endif()
# `terrain` the same way, with the terrain capability (docs/subsystems/terrain.md): one tile of a
# scene's dune field as a JSON line. It reads the scene's terrain through the scene schema.
if(TARGET engine::terrain)
  list(APPEND _content_deps terrain terrain_schemas schema schemas)
  list(APPEND _content_tests tests/terrain_tests.cpp)
endif()
# `city` the same way, with the city capability (docs/subsystems/city.md): the plan, one lot's
# building, the proxy fragment and E18's yield. Its golden hashes live in tests/determinism_tests.cpp
# beside the ruins', and are compiled only where the command exists.
if(TARGET engine::tileset)
  list(APPEND _content_deps tileset tileset_schemas schema schemas bench)
  list(APPEND _content_tests tests/tileset_tests.cpp tests/masks_check_tests.cpp)
endif()
if(TARGET engine::city)
  list(APPEND _content_deps city schema schemas)
  list(APPEND _content_tests tests/city_tests.cpp)
endif()
# The audio capability's derived step, the `.clip` (docs/subsystems/audio.md, "Built clips"), the
# same way: `build` of a WAV, FLAC or MP3, a manifest's "clips" and `info` of a `.clip` exist when
# this configuration has audio. The step registers itself with content_build from the audio module
# (domain/audio/src/clip_step.cpp), so linking the capability is all this app does for it; `info`
# reads the file here (clip_commands.cpp).
# The npc generator's command; its test runs either way, and without the capability checks the
# refusal.
list(APPEND _content_tests tests/npc_tests.cpp)
if(TARGET engine::npc)
  list(APPEND _content_deps npc)
endif()
if(TARGET engine::audio)
  list(APPEND _content_deps audio)
  list(APPEND _content_tests tests/clip_tests.cpp)
endif()
# `flora` the same way, with the flora capability (docs/subsystems/flora.md): a flora file solved
# and built into a container through the cache. Its test runs either way, and without the
# capability checks the refusal.
list(APPEND _content_tests tests/flora_tests.cpp tests/pack_place_tests.cpp)
if(TARGET engine::flora)
  list(APPEND _content_deps flora flora_schemas schema)
endif()
# `rocks` the same way, with the rocks capability (docs/subsystems/rocks.md): a rock file solved
# and built into a container through the cache, or written as a GLB for E10's harness. Its test
# runs either way, and without the capability checks the refusal. Linked, it is also what makes
# `build` and `build-all` take a `.rock.json` through the mesh-generator registry.
list(APPEND _content_tests tests/rocks_tests.cpp)
# `vine` and `cover` end to end over a small boulder; without the capability, the refusal.
list(APPEND _content_tests tests/cover_tests.cpp)
if(TARGET engine::rocks)
  list(APPEND _content_deps rocks rocks_schemas schema)
endif()
# `vine` and `cover` the same way, with the cover capability (docs/subsystems/cover.md): a recipe
# grown over the host it names into the host's companion through the cache. Linked, it is also
# what makes `build` and `build-all` take a `.vine.json` or a `.cover.json` through the registry.
# `channels` the same way, with the channels capability (docs/subsystems/channels.md): the water's
# channel description from a scene's channels placements over its terrain. Its test runs either
# way, and without the capability checks the refusal.
list(APPEND _content_tests tests/channels_tests.cpp tests/channel_cut_tests.cpp
     tests/channel_mouth_tests.cpp tests/channel_reach_tests.cpp tests/falls_tests.cpp
     tests/flow_tests.cpp)
if(TARGET engine::channels)
  list(APPEND _content_deps channels channels_schemas schema schemas scene_gen)
endif()
# `landform` the same way, with the landform capability (docs/subsystems/landform.md): a region
# sketch solved into an authored heightfield and its fields. `image` writes its shaded relief.
if(TARGET engine::landform)
  list(APPEND _content_deps landform landform_schemas image)
endif()
# `matgen` the same way, with the matgen capability (docs/subsystems/matgen.md): generated material
# sets built into a pack directory. `image` writes their PNGs.
if(TARGET engine::matgen)
  list(APPEND _content_deps matgen matgen_schemas materials image schema)
endif()
# `routes` the same way, with the routes capability (docs/subsystems/routes.md): a scene's
# footpaths written as benched treads, their mask regions and plan keys.
if(TARGET engine::routes)
  list(APPEND _content_deps routes routes_schemas schema schemas scene_gen)
endif()
# `bridges` the same way, with the bridges capability (docs/subsystems/bridges.md): the footbridges
# where a scene's routes ford its streams. It reads the routes' plans, so it wants both.
if(TARGET engine::bridges AND TARGET engine::routes)
  list(APPEND _content_deps bridges bridges_schemas routes routes_schemas schema schemas scene_gen)
endif()
# `village` the same way, with the village capability (docs/subsystems/village.md): a scene's
# village as its plan, its treads' mask regions and a camera path into one of its houses.
if(TARGET engine::village)
  list(APPEND _content_deps village village_schemas schema schemas scene_gen)
endif()
# `dwelling` the same way, with the dwellings capability (docs/subsystems/dwellings.md): the rural
# filler as a tool, a plot, a household and a seed to a `.structure.json`, its plan and its walk.
if(TARGET engine::dwellings)
  list(APPEND _content_deps dwellings structures structures_schemas)
endif()
# `cave-plan` the same way, with the caves capability (docs/subsystems/caves.md): a network's
# plan as a survey. Linked, it is also what makes `build` take a `.cavecell.json`.
if(TARGET engine::caves)
  list(APPEND _content_deps caves caves_schemas scene_gen schema)
endif()
if(TARGET engine::litter)
  list(APPEND _content_deps litter)
  list(APPEND _content_tests tests/litter_tests.cpp)
endif()
if(TARGET engine::deadwood)
  list(APPEND _content_deps deadwood)
endif()
if(TARGET engine::cover)
  list(APPEND _content_deps cover cover_schemas flora schema)
endif()
list(REMOVE_DUPLICATES _content_deps)
# **A host that reads scenes** (T121; docs/subsystems/scene_gen.md, "Which generators a host
# carries"): `masks check` reads a scene through the renderer's own reader as far as its ground
# (`renderer::SceneFileOptions::ground_only`), so the ground it checks has every entry's plan in it
# (the routes' benches, the channels' cuts) exactly as a load's has. That reader finds a planning
# entry's generator by name, so this app carries the build's one generator list, as engine-view,
# engine-host and engine-editor do, and the configure holds it to the same list. `ground sample`
# (G201 stage 2) reads the same ground through the same reader, so it carries every entry's plan
# too; the renderer is not a capability, so every configuration has both commands.
list(APPEND _content_deps renderer scene_gen)
engine_host_generators(engine_content _content_deps)

engine_app(NAME engine_content OUTPUT engine-content
  SOURCES main.cpp tissue_commands.cpp ruins_commands.cpp city_commands.cpp limit_dump.cpp
          normal_cases.cpp clip_commands.cpp terrain_commands.cpp tileset_commands.cpp masks_check_commands.cpp npc_commands.cpp
          flora_commands.cpp rocks_commands.cpp channels_commands.cpp cover_commands.cpp soil_commands.cpp morphs.cpp
          landform_commands.cpp matgen_commands.cpp routes_commands.cpp caves_commands.cpp
          bridges_commands.cpp ground_commands.cpp falls_commands.cpp static_kit_commands.cpp
          town_kit_commands.cpp town_kit_pictures.cpp kit_gltf.cpp facts_commands.cpp
          alpha_merge_commands.cpp
          flow_commands.cpp flow_solve.cpp
          dwellings_commands.cpp village_commands.cpp micromaps_commands.cpp
  DEPS ${_content_deps}
  E2E_TESTS ${_content_tests} tests/soil_tests.cpp tests/morphs_tests.cpp tests/matgen_tests.cpp
            tests/micromaps_tests.cpp
  # engine-content links the renderer for its scene reader and opens no GPU device, and its tests
  # start nothing else: they run in the CPU pool, not a GPU chain (roadmap T170, what-to-run.md,
  # "Tests that open no device"). A command that opens one takes this off.
  E2E_NO_DEVICE
  # Five parts. Two since roadmap T183: the 86 cases took 524 to 546 s of the 600 s budget in
  # msvc-debug on a loaded machine, spread over the tissue settles (Jolt's soft body and the cage's
  # winding queries, about 220 s), the erg's statistics (70 s), the crowns (51 s) and the rest; no
  # one loop to make faster. Three since gate b99b (2026-12-19): the second part, 476 s in
  # msvc-release beside the device suites on the gate before, was ended by the budget in its last
  # case, its flora cooks two and a half times slower beside two debug viewer parts. Five since
  # T499 (2026-12-27): with W433's town cases, about 90 s, three parts took 524, 442 and 490 s in
  # one run and 537, 477 and 473 s in the next (msvc-debug on a loaded machine, no driver, four
  # jobs), and two of them were ended by the budget on a full one.
  E2E_PARTS 5)

if(TARGET engine::tissue)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_TISSUE=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_TISSUE=1)
  endif()
endif()
if(TARGET engine::ruins)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_RUINS=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_RUINS=1)
  endif()
endif()
if(TARGET engine::terrain)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_TERRAIN=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_TERRAIN=1)
  endif()
endif()
if(TARGET engine::tileset)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_TILESET=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_TILESET=1)
    target_link_libraries(engine_engine_content_tests PRIVATE engine::tileset)
  endif()
endif()
if(TARGET engine::city)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_CITY=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_CITY=1)
  endif()
endif()
if(TARGET engine::audio)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_AUDIO=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_AUDIO=1)
    # The clip test reads a built `.clip` back, and builds one itself to compare.
    target_link_libraries(engine_engine_content_tests PRIVATE engine::audio)
  endif()
endif()
# The end-to-end tests write their own glTF fixtures, with PNGs that foundation/image encodes, so
# nothing binary lives in the tree; the texture test reads a built `.tex` back. The committed scenes
# are found from the source directory in every configuration: the facts test needs no capability.
if(TARGET engine_engine_content_tests)
  target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  target_link_libraries(engine_engine_content_tests PRIVATE engine::image engine::texture)
endif()
# engine-view's mesh end-to-end test drives this app, which sits beside engine-view in bin/, to
# write the container it then renders.
if(TARGET engine_engine_view_tests)
  add_dependencies(engine_engine_view_tests engine_engine_content)
endif()
if(TARGET engine::flora)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_FLORA=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_FLORA=1)
    # The sward cook's case (G255) holds its provenance's cover figures to flora's own helpers, and
    # the moved pack's (G360) resolves the images a container records.
    target_link_libraries(engine_engine_content_tests PRIVATE engine::flora engine::materials)
  endif()
endif()
if(TARGET engine::rocks)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_ROCKS=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_ROCKS=1)
  endif()
endif()
if(TARGET engine::cover)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_COVER=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_COVER=1)
  endif()
endif()
if(TARGET engine::npc)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_NPC=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_NPC=1)
  endif()
endif()

if(TARGET engine::soil)
  target_link_libraries(engine_engine_content PRIVATE engine::soil)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_SOIL=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_SOIL=1)
  endif()
endif()

if(TARGET engine::wetland)
  target_link_libraries(engine_engine_content PRIVATE engine::wetland)
  if(TARGET engine_engine_content_tests)
    # The wetland case of the pack's tests (G369) builds a reed through the app.
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_WETLAND=1)
  endif()
endif()

if(TARGET engine::landform)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_LANDFORM=1)
endif()

if(TARGET engine::matgen)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_MATGEN=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_MATGEN=1)
    target_link_libraries(engine_engine_content_tests PRIVATE engine::materials)
  endif()
endif()
if(TARGET engine::routes)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_ROUTES=1)
endif()
if(TARGET engine::bridges AND TARGET engine::routes)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_BRIDGES=1)
endif()
if(TARGET engine::village)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_VILLAGE=1)
endif()
if(TARGET engine::dwellings)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_DWELLINGS=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_DWELLINGS=1)
  endif()
endif()
if(TARGET engine::caves)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_CAVES=1)
endif()

if(TARGET engine::channels)
  target_compile_definitions(engine_engine_content PRIVATE ENGINE_CONTENT_CHANNELS=1)
  if(TARGET engine_engine_content_tests)
    target_compile_definitions(engine_engine_content_tests PRIVATE ENGINE_CONTENT_CHANNELS=1)
    target_link_libraries(engine_engine_content_tests PRIVATE engine::channels)
  endif()
endif()
