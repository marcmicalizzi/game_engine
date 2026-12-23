// The medium's fill with the sun's visibility read from the volume the frame traced (roadmap R465;
// docs/subsystems/volumetrics.md, "Shafts under traced shadows"). A module of its own and not a
// branch in medium.slang, so that with the switch off the medium's module is the text it was: only
// `froxel_fill_main` is made into a pipeline from this one, and the integration and the apply are
// medium.slang's.
#define MEDIUM_SUN_VOLUME 1
#include "medium.slang"
