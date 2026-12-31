// The fill of a medium with a water fog, or with a dust that lies on the ground under each froxel
// (R466), and with the sun's visibility read from the volume the frame traced (R465;
// docs/subsystems/volumetrics.md, "Shafts under traced shadows"): medium.slang compiled with both.
// Without it a scene that asks for the two would draw the shafts' fill, which holds none of the
// fog. Only `froxel_fill_main` is made into a pipeline from this one; the apply is medium_fog.slang's.
#define MEDIUM_FOG 1
#define MEDIUM_SUN_VOLUME 1
#include "medium.slang"
