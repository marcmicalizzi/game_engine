# precipitation capability (ADR-0027; docs/subsystems/precipitation.md): the rain a scene's sky
# names, drawn by one frame pass at the renderer's AfterResolve registration point
# (systems/renderer/frame_pass.h).
#
# OPTIONAL creates ENGINE_WITH_PRECIPITATION (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module, its schema types, its shader and its tests from the build,
# and the rest of the tree still builds and passes: the renderer carries a sky's `precipitation`
# block uninterpreted and engine-view says the build draws none. WHOLE_ARCHIVE keeps the tunables'
# static registration objects.
#
# It links no other capability, so it declares no edge: the sky is read through the frame's
# gfx::SkyParams, which the renderer fills, and the map of what stands overhead is the renderer's
# (systems/renderer/overhead_map.h).

# The scene file's `sky.precipitation` block (`engine.scene.Precipitation`), read here alone.
engine_schema_library(NAME precipitation_schemas SCHEMAS schemas/precipitation.schema
                      CAPABILITY precipitation)

# The rain's shader: it includes domain/gfx's material.slang, sky.slang, view_ray.slang and
# overhead.slang by their paths, as the renderer's texture feedback includes the first.
engine_shaders(NAME precipitation SOURCES shaders/rain.slang)

engine_module(NAME precipitation LAYER systems OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math log json schema schemas tunables gfx renderer precipitation_schemas
  SOURCES src/precipitation.cpp src/rain_model.cpp)
# A WHOLE_ARCHIVE module is an interface over its `_impl` library, which the shader header is for.
if(TARGET engine_precipitation_impl AND TARGET engine_shaders_precipitation)
  target_link_libraries(engine_precipitation_impl PRIVATE engine_shaders_precipitation)
endif()

engine_module_tests(NAME precipitation
  SOURCES tests/rain_model_tests.cpp tests/size_table.cpp tests/rain_gpu_tests.cpp
  DEVICE_FILES rain_gpu_tests.cpp)
if(TARGET engine_precipitation_tests)
  target_compile_definitions(engine_precipitation_tests PRIVATE
                             ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endif()
