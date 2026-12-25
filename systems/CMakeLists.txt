# Layer L3: systems. Renderer, streaming, simulation, destruction, deformation, ui, animation,
# and the capabilities a game adds (ADR-0027, docs/plan/02-architecture.md §2.8). Declaration
# order matters: a module's dependencies are declared before it, so lower layers first and, in
# this file, dependencies first. `tools/new-capability.ps1` appends to the end of this list,
# which is always correct for a new capability because its dependencies already exist.
add_subdirectory(renderer)
add_subdirectory(doc_scene)
add_subdirectory(animation)
add_subdirectory(audio_system)
add_subdirectory(kinematics)
add_subdirectory(bodies)
add_subdirectory(world)
add_subdirectory(npc)
add_subdirectory(scene_collision)
add_subdirectory(scatter)
add_subdirectory(muscle)
add_subdirectory(muscle_sim)
add_subdirectory(volumetrics)
add_subdirectory(water)
add_subdirectory(world_sound)
add_subdirectory(water_live)
add_subdirectory(particles)
add_subdirectory(precipitation)
