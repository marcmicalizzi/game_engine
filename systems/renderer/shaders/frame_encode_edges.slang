// The output encode with the edge filter in it (roadmap R478; docs/subsystems/renderer.md, "The
// edge filter"): the second module of frame_encode.slang, as visibility_resolve_rt.slang is of the
// resolve's, so the encode of a renderer without the filter is the program it was. Its pipeline
// takes the encode's place where `renderer.edge_filter` is on without a look (SceneRenderer::
// describe_frame_pass_pipelines), with the same entry points.

#define ENCODE_EDGE_FILTER 1
#include "frame_encode.slang"
