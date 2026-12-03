# turned-boxes

**Declared collision boxes that turn, and an instance whose body is two** (roadmap W220; the
Toronto proof of concept's gap G-T68; [how an instance collides](../../../docs/subsystems/scene_collision.md#how-an-instance-collides)).
No terrain, no sky, no generator: three instances and their bodies, every mesh a small glTF file
in this directory with its buffer inline.

- **The L** (`l-building.gltf` at (-40, 0, -10)): a wing 20 by 8 m along x and a wing 8 by 12 m
  along z from its west end, 12 m tall, the instance's origin at the L's outer corner. Its body is
  the two wings: the first wing as the box (`half_extents` [10, 6, 4] about [10, 6, 4]) and the
  second as its one `more_boxes` entry ([4, 6, 6] about [4, 6, 14]). A walker in the L's inner
  corner meets the first wing's face; one box round the L would hold it 12 m out.
- **The turned block, by yaw** (`turned-block.gltf` at (40, 0, 0)): a block 24 by 10 m and 12 m
  tall whose mesh is turned 16 degrees about +y in its own frame, as a city's block on a grid 16
  degrees off east sits in a mesh whose x is east. Its box is its outline: `half_extents`
  [12, 6, 5] about [0, 6, 0] with `yaw_deg` 16, not the 25.8 by 16.2 m box round the turned mesh.
- **The turned block, by rotation** (the same mesh at (40, 0, 40)): the same box turned by
  `rotation` [0, 0.13917311, 0, 0.99026807], the quaternion of 16 degrees about +y; it collides as
  the yaw's does.

The meshes were written by a scratch script (positions, normals and UVs of boxes wound
counter-clockwise from outside, the turned one turned in its own frame). What the cases count is in
`systems/scene_collision/tests/instance_collision_tests.cpp` ("the turned-boxes fixture collides at
its outlines").
