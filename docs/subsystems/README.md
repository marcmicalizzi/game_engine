# Subsystem pages

One page per module, created in the same change that creates the module. Template:

```markdown
# <module> (<layer>)

**Purpose.** One paragraph.

**Owned data.** What this module is the source of truth for. Nothing else may hold or mutate it.

**Invariants.** Bullet list. Each is checked by `validate()` in debug builds and by tests.

**Public API.** The headers under `include/<module>/` and what each is for.

**Depends on.** Modules (must match `engine_module(... DEPS ...)`).

**Testing.** How to run the module's tests and benchmarks; what the size table covers.

**Performance notes.** Hot paths, layout decisions, tunables.
```

| Module | Layer | Page |
|---|---|---|
| base | core | [base.md](base.md) |
| hash | core | [hash.md](hash.md) |
| memory | core | [memory.md](memory.md) |
| profiling | core | [profiling.md](profiling.md) |
| containers | core | [containers.md](containers.md) |
| time | core | [time.md](time.md) |
| math | core | [math.md](math.md) |
| ids | core | [ids.md](ids.md) |
| json | core | [json.md](json.md) |
| schema (+ tools/schemac) | core | [schema.md](schema.md) |
| platform | core | [platform.md](platform.md) |
| log | core | [log.md](log.md) |
| jobs | core | [jobs.md](jobs.md) |
| tunables | foundation | [tunables.md](tunables.md) |
| io | foundation | [io.md](io.md) |
| window | foundation | [window.md](window.md) |
| image | foundation | [image.md](image.md) |
| input | foundation | [input.md](input.md) |
| gpu_lock | foundation | [gpu_lock.md](gpu_lock.md) |
| profiler | foundation | [profiler.md](profiler.md) |
| bench | foundation | [bench.md](bench.md) |
| content_class | foundation | [content_class.md](content_class.md) |
| store (capability) | foundation | [store.md](store.md) |
| scripting (capability) | foundation | [scripting.md](scripting.md) |
| net | foundation | [net.md](net.md) |
| webview (capability) | foundation | [webview.md](webview.md) |
| hotload (capability) | foundation | [hotload.md](hotload.md) |
| doc | domain | [doc.md](doc.md) |
| geometry | domain | [geometry.md](geometry.md) |
| materials | domain | [materials.md](materials.md) |
| anim | domain | [anim.md](anim.md) |
| assets | domain | [assets.md](assets.md) |
| atlas | domain | [atlas.md](atlas.md) |
| texture | domain | [texture.md](texture.md) |
| content_build | domain | [content_build.md](content_build.md) |
| gfx | domain | [gfx.md](gfx.md) |
| protocol | domain | [protocol.md](protocol.md) |
| ecs (capability) | domain | [ecs.md](ecs.md) |
| physics (capability) | domain | [physics.md](physics.md) |
| nav (capability) | domain | [nav.md](nav.md) |
| tissue (capability) | domain | [tissue.md](tissue.md) |
| sim | domain | [sim.md](sim.md) |
| events (capability) | domain | [events.md](events.md) |
| economy (capability) | domain | [economy.md](economy.md) |
| contacts (capability) | domain | [contacts.md](contacts.md) |
| audio (capability) | domain | [audio.md](audio.md) |
| scene_gen | domain | [scene_gen.md](scene_gen.md) |
| mesh_ground | domain | [mesh_ground.md](mesh_ground.md) |
| placement_check | domain | [placement_check.md](placement_check.md) |
| ruins (capability) | domain | [ruins.md](ruins.md) |
| terrain (capability) | domain | [terrain.md](terrain.md) |
| tileset (capability) | domain | [tileset.md](tileset.md) |
| sky (capability) | domain | [sky.md](sky.md) |
| city (capability) | domain | [city.md](city.md) |
| flora (capability) | domain | [flora.md](flora.md) |
| rocks | domain | [rocks.md](rocks.md) |
| cover (capability) | domain | [cover.md](cover.md) |
| authored (capability) | domain | [authored.md](authored.md) |
| deadwood | domain | [deadwood.md](deadwood.md) |
| deadwood_schemas | domain | [deadwood_schemas.md](deadwood_schemas.md) |
| soil | domain | [soil.md](soil.md) |
| litter | domain | [litter.md](litter.md) |
| wetland | domain | [wetland.md](wetland.md) |
| caves | domain | [caves.md](caves.md) |
| channels | domain | [channels.md](channels.md) |
| landform | domain | [landform.md](landform.md) |
| walls | domain | [walls.md](walls.md) |
| matgen | domain | [matgen.md](matgen.md) |
| routes | domain | [routes.md](routes.md) |
| bridges | domain | [bridges.md](bridges.md) |
| structures | domain | [structures.md](structures.md) |
| dwellings | domain | [dwellings.md](dwellings.md) |
| village | domain | [village.md](village.md) |
| water_state | domain | [water_state.md](water_state.md) |
| wind_field | domain | [wind_field.md](wind_field.md) |
| fracture | domain | [fracture.md](fracture.md) |
| support | domain | [support.md](support.md) |
| perception (capability) | domain | [perception.md](perception.md) |
| renderer | systems | [renderer.md](renderer.md) |
| animation | systems | [animation.md](animation.md) |
| audio_system (capability) | systems | [audio_system.md](audio_system.md) |
| kinematics (capability) | systems | [kinematics.md](kinematics.md) |
| bodies (capability) | systems | [bodies.md](bodies.md) |
| world (capability) | systems | [world.md](world.md) |
| npc | systems | [npc.md](npc.md) |
| scene_collision (capability) | systems | [scene_collision.md](scene_collision.md) |
| doc_scene | systems | [doc_scene.md](doc_scene.md) |
| scatter | systems | [scatter.md](scatter.md) |
| muscle | systems | [muscle.md](muscle.md) |
| muscle_sim | systems | [muscle_sim.md](muscle_sim.md) |
| volumetrics | systems | [volumetrics.md](volumetrics.md) |
| water | systems | [water.md](water.md) |
| water: the live surface's shading (no module of its own) | systems | [water-shading.md](../water-shading.md) |
| world_sound | systems | [world_sound.md](world_sound.md) |
| water_live | systems | [water_live.md](water_live.md) |
| particles (capability) | systems | [particles.md](particles.md) |
| precipitation (capability) | systems | [precipitation.md](precipitation.md) |
| engine_host, engine_cli, engine_view, engine_editor, engine_content, engine_input, engine_image, mcp_bridge (engine-mcp) | apps | [apps.md](apps.md) |
| engine_shell (static files served by engine-host --listen) | apps | [engine_shell.md](engine_shell.md) |
