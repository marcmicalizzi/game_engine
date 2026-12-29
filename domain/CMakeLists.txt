# Layer L2: domain. Modules here own one kind of data behind a schema-declared interface and
# depend only on core and generated schemas.
add_subdirectory(doc)
add_subdirectory(geometry)
add_subdirectory(materials)
add_subdirectory(anim)
add_subdirectory(assets)
# After geometry: the built texture, whose per-image records a `.clusters` container carries.
add_subdirectory(texture)
# After assets: the atlas step rewrites an imported mesh (`assets::MeshData`) in place. After
# texture: the rebake's sRGB tables are the texture build's (roadmap G7).
add_subdirectory(atlas)
# After atlas and texture: the content build calls the atlas step and the texture build, so it
# sits above geometry, assets, atlas and texture, and engine-content and engine-host both link it.
add_subdirectory(content_build)
add_subdirectory(gfx)
add_subdirectory(protocol)
# sim before ecs: ADR-0028 seam 2 makes `ecs::TickPhase` an alias of `sim::TickPhase`, so the
# scheduler's module is declared first and the entity store depends on it, never the other way
# round — `domain/sim` has to stay free of flecs for the executor to be replaceable.
add_subdirectory(sim)
add_subdirectory(ecs)
# After sim and doc: the world event bus (events.md), a capability that installs into the
# scheduler's table and reads the document's change feed.
add_subdirectory(events)
# After events: stocks, prices and standings that answer the bus and settle back (economy.md).
add_subdirectory(economy)
add_subdirectory(physics)
add_subdirectory(nav)
# After geometry (the limit surface and the binding) and physics (the cage-size verdict): the
# tissue definition and its validators.
add_subdirectory(tissue)
# After protocol (audio.devices): the device and mixing half of audio. Its ECS half is
# systems/audio_system, because flecs belongs to systems/ (ADR-0028 seam 5).
add_subdirectory(audio)
# After geometry (a ground's ring chunks are cluster LOD DAGs), before every generator: the registry
# the ground providers and placement generators below register into, and the renderer's scene reader
# and the world ring look them up in (ADR-0046).
add_subdirectory(scene_gen)
# After physics, events, anim and scene_gen: what a contact or a footfall sets off (contacts.md).
add_subdirectory(contacts)
add_subdirectory(mesh_ground)
add_subdirectory(placement_check)  # after nav and scene_gen, which its tests link
add_subdirectory(ruins)
add_subdirectory(terrain)
add_subdirectory(tileset)
add_subdirectory(city)
# The sky capability: the sky provider "earth" (ADR-0048), registered into scene_gen's registry.
add_subdirectory(sky)
add_subdirectory(flora)
add_subdirectory(rocks)
add_subdirectory(cover)
# A scene's own instances a tile at a time: the placement generator "authored" (authored.md).
add_subdirectory(authored)
add_subdirectory(deadwood)
add_subdirectory(soil)
add_subdirectory(litter)
add_subdirectory(wetland)
add_subdirectory(caves)
add_subdirectory(channels)
add_subdirectory(landform)
add_subdirectory(walls)
add_subdirectory(matgen)
add_subdirectory(routes)
add_subdirectory(bridges)
add_subdirectory(structures)
add_subdirectory(dwellings)
add_subdirectory(village)
add_subdirectory(water_state)
add_subdirectory(wind_field)
add_subdirectory(fracture)  # after physics, which its tests hand every chunk to where it is built
add_subdirectory(support)
add_subdirectory(perception)
