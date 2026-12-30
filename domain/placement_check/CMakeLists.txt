# placement_check: which placed boxes float, are buried, stand in one another or cannot be walked to
# (docs/subsystems/placement_check.md; roadmap G19 and the first of A17's validators).
#
# Not OPTIONAL: it is arithmetic over boxes with four core modules under it, as a rule of the content
# build is. It names neither the scene generators nor the navigation mesh. A ground is a function
# pointer and a context (the type `scene_gen::HeightFn` is), and nav is a capability, which a module
# that is not one may not depend on (ADR-0027): it is reached through `CheckNav`'s two functions.
engine_module(NAME placement_check LAYER domain
  DEPS base containers math ids
  SOURCES src/placement_check.cpp)

# scene_gen for the one case that holds `HeightFn` to its type. The navigation mesh behind the table
# is asked where the configuration has it; the rule itself is tested in every one, against a floor
# the tests make.
set(_placement_check_tests tests/placement_check_tests.cpp tests/neighbours_tests.cpp
  tests/size_table.cpp)
set(_placement_check_test_deps scene_gen)
if(TARGET engine::nav)
  list(APPEND _placement_check_tests tests/nav_access_tests.cpp)
  list(APPEND _placement_check_test_deps nav)
endif()
# NO_DEVICE: no case opens a GPU device (docs/ci/what-to-run.md, "Tests that open no device").
engine_module_tests(NAME placement_check NO_DEVICE
  SOURCES ${_placement_check_tests}
  DEPS ${_placement_check_test_deps})

# What a check costs over a scatter and the shapes a sort along one axis was worst at, and its search
# for neighbours against that sort (placement_check.md, "Performance notes").
engine_module_bench(NAME placement_check SOURCES bench/placement_check_bench.cpp)
