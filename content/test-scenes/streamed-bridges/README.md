# streamed-bridges

The smallest committed scene whose streamed tiles hand meshes (roadmap T497;
[a tile's meshes](../../../docs/subsystems/world.md#a-tiles-meshes-residency-by-reference)). Text
only: twelve crossings of the [bridges](../../../docs/subsystems/bridges.md) generator, one to a
32 m tile along +x, and beside each a post, the committed `../turned-boxes/turned-block.gltf` at a
quarter of its size.

- **Two kinds of placement in every tile.** The bridge's mesh is built from the crossing and arrives
  with the tile; the post's is the scene's own, resident from the load.
- **Every bridge is a mesh of its own**: the crossings differ by `station`, which their seeds are
  drawn from, so no tile finds its mesh already resident from another.
- **The crossings carry their own ground** (`profile_mm`): a gully 3 m wide and 2 m deep that the
  terrain does not have. A clapper of two slabs over it stands 225 mm over its banks, more than a
  riser, so it has one step an end; a deck a riser or less over its banks would ask the ground for an
  earthwork, which a terrain with no tile set refuses.
- **Two rings** of 1.5 and 3 tiles, and a camera path that begins and ends beyond both ends of the
  row, so each tile comes in at the outer ring, passes through the inner one, and is let go.

**It asks one question: does the frame loop allocate nothing over tiles that hand meshes?** The
answer was no (flown 2026-12-29): 3 of the second flight's 96 frames allocated, three times each,
when a tile's build was taken. Since then a tile's first build makes the room those three lists grew
into, and the flight below should show none in the second. **It has not been flown since.** Roadmap
T497 has the frames, the sites and the mend. It is not a scene for tiles the mesh room refuses: its
bridges are 153 clusters in all, the largest 13 (built, 2026-12-27), and the smallest room holds 398,
so it refuses none. The 25 tiles of `refused_tiles_view_tests.cpp`, 2,276 clusters, are for that
(roadmap W449).

The path is 40 s at 30 frames a second. The frame loop's rule (`frame_loop_tests.cpp`) is asked of it
by flying it twice, resampled to 96 frames. The scene is not in that test's list yet: it joins once
a flight has shown the rule holds. This is the flight, in `msvc-debug`; the rule reads `allocations`
and `buffers` of every record of `repeat` 1, the second flight, and wants them all zero:

```powershell
engine-view --scene content/test-scenes/streamed-bridges/scene.json `
            --camera-path content/test-scenes/streamed-bridges/camera-path.json `
            --offscreen --benchmark bridges.jsonl --frames 96 --repeat 2 `
            --warmup 12 --warmup-seconds 0 --width 160 --height 96 `
            --tunable world.placements.build_wait_ms=2000
```

The last flag makes each update wait, at most 2 s, for the tile the last one asked for (roadmap
T530). Nothing else paces an offscreen flight, so on a loaded machine the first pass can miss a tile
that the second builds, whose first lists then grow in the second: a timing, and not the rule. With
the wait a tile should be built twice in the first pass, which grows both sides of its lists with or
without T497's mend, so this flight shows that the rule holds. What shows the mend is the case in
`tile_meshes_tests.cpp`, "a tile built again after it was let go allocates nothing as it is taken".

**It is the post that has a tile built again as it changes ring, and not the bridge.** A tile is
built again where any entry on it draws the two rings as different ones. The scene's own instances
say that of every two rings, though a post is one mesh in both; a bridge's tile is the same in every
ring, and its generator says so (roadmap T540). A tile with no entry like the posts' is not built
again as it changes ring: its forms are rewritten where they stand.
