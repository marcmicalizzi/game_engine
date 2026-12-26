# contacts capability (ADR-0027; roadmap S176; docs/subsystems/contacts.md): what happens at a
# contact. A closed list of surface kinds, the document's table from (pair of kinds, strength) to a
# sound, the ground query that names a surface, the footfalls a clip's marks give, and the system
# that turns the physics world's contacts and those footfalls into events on the world event bus.
#
# OPTIONAL creates ENGINE_WITH_CONTACTS (ON by default): switching it off, or configuring with
# ENGINE_MINIMAL=ON, removes this module and its tests from the build, and nothing else in the tree
# names it. It is off in a build without the physics (whose contacts it reads) or the events (whose
# bus it raises on). `scene_gen` is the ground's mask seam and `anim` the clip's marks; neither is a
# capability. WHOLE_ARCHIVE keeps the schema types' static registration from being dropped.
engine_capability_requires(contacts physics events)

engine_schema_library(NAME contacts_schemas SCHEMAS schemas/contacts.schema CAPABILITY contacts)

engine_module(NAME contacts LAYER domain OPTIONAL WHOLE_ARCHIVE
  DEPS base containers math time ids json schema schemas sim doc events physics scene_gen anim
       contacts_schemas
  SOURCES src/surfaces.cpp src/table.cpp src/footfall.cpp src/contacts.cpp)

engine_module_tests(NAME contacts
  SOURCES tests/table_tests.cpp tests/surfaces_tests.cpp tests/footfall_tests.cpp
          tests/contacts_tests.cpp tests/size_table.cpp
  DEPS memory)
