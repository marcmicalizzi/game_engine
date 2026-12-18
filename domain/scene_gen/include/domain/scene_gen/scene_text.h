#pragma once

// **A scene file's one grammar** (F55; docs/subsystems/scene_gen.md, "A scene file's one
// grammar"). Every reader of a scene file — the renderer's load and its props read, engine-view's
// actor read, the world sound's `sound` block, engine-content's terrain command — turns the file's
// text into `engine.scene.Scene` through this one function, so a file one of them takes no other
// refuses, and the next field read by its shape is taught to all of them in one place. Here, in the
// registry every host that reads a scene already links, below the renderer and the world sound
// both, beside the water channels' migration it runs.
//
// The grammar, all of it:
//   - the schema's: `engine.scene.Scene` with no unknown field, read straight from the text with
//     no tree of the whole file (D40; core/schema/json_text.h), the tree path's verdicts word for
//     word;
//   - strict: a key given twice anywhere refuses the file, naming the key (C64);
//   - the fields read by their shape, the only ones read as trees: `water_channels`, whose block of
//     versions 3 to 5 is read through `WaterChannel`'s migration (water_channel.h), and
//     `live_water`, whose one object is `Scene` version 15's one area, read as a list of one
//     (W252; water_live.md, "A mixed area");
//   - the format: empty or `engine.scene.v1`.
// What a file says beyond its grammar (a scene with nothing to draw, a provider this executable
// does not carry, a channel cooked before W120, a lamp's photometric file) is its reader's verdict,
// made after this one.

#include <string>
#include <string_view>

namespace engine::scene {
struct Scene;
}

namespace engine::scene_gen {

struct SceneTextOptions {
  // The file's `water_channels` left unread (an empty list), whatever they hold: the water's cook,
  // which writes them (W120; the renderer's `SceneFileOptions::without_water_channels`).
  bool without_water_channels = false;
};

// Reads `text`, the file at `path` (named in the messages only), into `out`. False with `error`:
// `<path>:<line>: <message>` for the text (and `('<key>' is given twice in one object)` after a
// key given twice), `<path>: <diagnostics>` for the schema (each `<field path>: <message>`, joined
// by "; "), `<path>: format is '<format>', not engine.scene.v1` for the format.
bool read_scene_text(std::string_view text, const std::string& path,
                     const SceneTextOptions& options, scene::Scene& out, std::string& error);

// The file at `path` read whole and given to `read_scene_text`; `cannot read <path>: <status>`
// when it cannot be read. `text`, when given, keeps the file's bytes (the renderer hashes them).
bool read_scene_file_text(const std::string& path, const SceneTextOptions& options,
                          scene::Scene& out, std::string& error, std::string* text = nullptr);

}  // namespace engine::scene_gen
