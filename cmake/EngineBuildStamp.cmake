# The build stamp: which commit an app was built from, so a tool that measures with a binary can
# refuse one older than the source it reports (tools/e10-harness.ps1; docs/content-generation.md,
# "Which binaries"). Every app links it (engine_app); apps exposing `--version` print it.
#
# **Captured at build time, not at configure time.** CMake does not re-run on a commit, so a commit
# captured at configure would name the tree as it was when the build directory was configured —
# days before, in a long-lived build tree — and a harness trusting it would refuse every freshly
# built binary or wave through a stale one. An always-run target asks git on every build instead
# (one `rev-parse` and one lock-free `status`, tens of milliseconds) and rewrites the generated
# source only when the answer changed; the custom command's byproduct is restat, so after a build
# with no commit in between Ninja recompiles and relinks nothing.
#
# **Only apps link it**, so a commit recompiles one two-line file and relinks the handful of
# executables in bin/, not the hundreds of test and bench binaries.
#
# **The stamp is in a binary and its digest reads past it** (roadmap T258): on MSVC its bytes are a
# section of their own, `.stamp`, of a fixed size (cmake/WriteBuildStamp.cmake), so a commit changes
# those bytes and the ones the linker derives from the whole image, and nothing else. `--version`,
# the report's `build` and the crash record still name the commit; the gate's budget digest
# (tools/lib/Gate.psm1, Get-BinaryDigest) is the one reader that skips it.
set(ENGINE_BUILD_STAMP_DIR "${CMAKE_BINARY_DIR}/generated/build_stamp")
set(_engine_stamp_script "${CMAKE_CURRENT_LIST_DIR}/WriteBuildStamp.cmake")

# Once now, so the source and the header exist before the first build asks for them.
execute_process(COMMAND "${CMAKE_COMMAND}" "-DENGINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
  "-DENGINE_STAMP_DIR=${ENGINE_BUILD_STAMP_DIR}" -P "${_engine_stamp_script}")

add_custom_target(engine_build_stamp_update
  COMMAND "${CMAKE_COMMAND}" "-DENGINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
          "-DENGINE_STAMP_DIR=${ENGINE_BUILD_STAMP_DIR}" -P "${_engine_stamp_script}"
  BYPRODUCTS "${ENGINE_BUILD_STAMP_DIR}/engine_build_stamp.cpp"
             "${ENGINE_BUILD_STAMP_DIR}/include/engine_build_stamp.h"
  COMMENT "Build stamp"
  VERBATIM)

add_library(engine_build_stamp STATIC "${ENGINE_BUILD_STAMP_DIR}/engine_build_stamp.cpp")
add_dependencies(engine_build_stamp engine_build_stamp_update)
target_include_directories(engine_build_stamp PUBLIC "${ENGINE_BUILD_STAMP_DIR}/include")
target_compile_options(engine_build_stamp PRIVATE ${ENGINE_NO_EXCEPTIONS_FLAGS})
engine_apply_warnings(engine_build_stamp)

# **An app's optimized link is whole** (roadmap T258): `/INCREMENTAL:NO`, so two links of one tree
# lay the image out alike and differ only in what the gate's digest reads past (the link's time
# stamp and PDB signature; docs/ci/gate.md, "What the bytes are in practice"). An incremental link
# patches the last image in place, padding and thunks where the history left them, so its layout
# depends on what was linked before. Through the stamp's usage requirements, so it reaches exactly
# the apps (the targets that link the stamp, which are what the budgets and the release copies
# are) and no test executable. Debug keeps its incremental links, which a developer's edit-and-run
# loop leans on and nothing carries. `/Brepro` was tried and is not here: measured on 2026-12-06,
# two `/Brepro` links of one tree still differed in the time stamp, the signature and the hash
# record and in nothing else, so its hash reads more than the image (the PDB is the likely input),
# and it bought nothing the digest does not already read past.
#
# **And it names its PDB by file name** (roadmap T315): `/PDBALTPATH:%_PDB%`. The linker otherwise
# writes the PDB's absolute path into the image, so two checkouts of one commit linked two different
# images (an included header's `__FILE__` can still part them: docs/ci/gate.md, "What the bytes are
# in practice"). The option changes only what the image says, not where the PDB is written, and
# `%_PDB%` is the linker's own variable, the PDB's file name with no path. It has to reach link.exe
# as typed: Ninja puts link flags on the `cmd.exe /C` command line and not in the response file, and
# cmd would put in the value of an environment variable named `_PDB`; with none it leaves the text
# alone. apps/engine_content/tests/pdb_name_tests.cpp reads the name back from a linked app and fails
# on anything else. The PDB is written beside the executable, which is where the debuggers look for a
# bare name (docs/subsystems/platform.md, "Resolving a line").
target_link_options(engine_build_stamp INTERFACE
  "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<NOT:$<CONFIG:Debug>>>:/INCREMENTAL:NO;/PDBALTPATH:%_PDB%>")
