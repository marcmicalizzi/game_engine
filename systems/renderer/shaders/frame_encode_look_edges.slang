// The output encode with a look and the edge filter in it (roadmap R472 and R478; docs/subsystems/
// renderer.md, "The look" and "The edge filter"): the second module of frame_encode_look.slang, as
// frame_encode_edges.slang is of frame_encode.slang's, so the encode of a renderer with one of the
// two is the program it was. Its fragment stage takes the encode's where the load has a look and
// `renderer.edge_filter` both (SceneRenderer::describe_frame_pass_pipelines), with the same entry
// point and the same constants. The look first, each pixel by itself, and then the mix.

#define ENCODE_EDGE_FILTER 1
#include "frame_encode_look.slang"
