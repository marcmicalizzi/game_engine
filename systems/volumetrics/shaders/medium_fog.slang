// The medium with a water fog, or with a dust that lies on the ground under each froxel (roadmap
// R466; docs/subsystems/volumetrics.md, "Water fog"): medium.slang compiled with its fog. Only its
// fill and its apply are made into pipelines, and only for a scene whose `medium` block asks: every
// other scene draws with medium.slang's own, which holds none of it.
#define MEDIUM_FOG 1
#include "medium.slang"
