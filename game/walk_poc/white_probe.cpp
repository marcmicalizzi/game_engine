// walk_poc_white: the fixture of a module that reads and moves the scene's white (hotload ABI 14;
// roadmap R400; docs/subsystems/apps.md, "The scene's white, moved by a game"). The game runner's
// cases (apps/engine_view/tests/game_runner_tests.cpp) tick it by hand with no device.
//
// On its ticks, counted from its first: at 1 it reads the white as the session resolved it; at 2 it
// asks what the host must refuse (a white it does not have, a degree past 1, a NaN degree); at 3 it
// asks for CIE A at half; at 4 it reads the white back; at 5 it asks for a white and the cascaded
// maps in one request; at 6 it asks for "off"; at 7 it reads again and ends the run with every
// answer. Its state is the tick it is at (white_probe.schema), so a new run asks it all again.

#include <foundation/hotload/module_state.h>

#include <cstdio>
#include <limits>
#include <schemas/white_probe.h>

using namespace engine;
using namespace engine::hotload;
using WhiteProbe = walk_poc::WhiteProbe;

namespace {

// The answer, built in a fixed buffer: a module allocates nothing on a tick.
char g_json[2048];
u32 g_at = 0;
void put(const char* text) {
  while (*text != '\0' && g_at + 1 < sizeof(g_json))
    g_json[g_at++] = *text++;
  g_json[g_at] = '\0';
}

void read(ModuleContext* context, const char* name) {
  GraphicsState state;
  const Result r = graphics_state(context, state);
  char line[192];
  std::snprintf(line, sizeof line,
                "%s\"%s\":{\"result\":%u,\"white\":\"%s\",\"degree\":%.9g,\"movable\":%u}",
                g_at > 1 ? "," : "", name, static_cast<u32>(r), state.white,
                static_cast<f64>(state.white_degree), state.white_movable);
  put(line);
}

void ask(ModuleContext* context, const char* name, const char* white, f32 degree,
         const char* shadows = "") {
  GraphicsRequest request;
  std::snprintf(request.white, sizeof request.white, "%s", white);
  std::snprintf(request.shadows, sizeof request.shadows, "%s", shadows);
  request.white_degree = degree;
  char line[96];
  std::snprintf(line, sizeof line, ",\"%s\":%u", name,
                static_cast<u32>(request_graphics(context, request)));
  put(line);
}

void game_tick(ModuleContext* context, View, f32) {
  const u32 tick = ++state<WhiteProbe>(context).ticks;
  if (tick == 1) {
    g_at = 0;
    put("{");
    read(context, "start");
  }
  if (tick == 2) {
    ask(context, "unknown", "tungsten", 1.0f);
    ask(context, "past_one", "a", 1.5f);
    ask(context, "not_a_number", "a", std::numeric_limits<f32>::quiet_NaN());
  }
  if (tick == 3) ask(context, "half", "a", 0.5f);
  if (tick == 4) read(context, "after_half");
  if (tick == 5) ask(context, "with_shadows", "d50", 1.0f, "csm");
  if (tick == 6) ask(context, "off", "off", 1.0f);
  if (tick == 7) {
    read(context, "after_off");
    put("}");
    context->api->end_run(context->api->host, g_json, g_at);
  }
}

}  // namespace

ENGINE_HOTLOAD_DESCRIBE(api, out) {
  (void)api;
  static const Export exports[] = {
      export_function<TickFn>("game_tick", &game_tick),
  };
  out->abi_version = k_abi_version;
  out->desc_size = static_cast<u32>(sizeof(ModuleDesc));
  out->name = "walk_poc_white";
  out->exports = exports;
  out->export_count = static_cast<u32>(sizeof(exports) / sizeof(exports[0]));
  out->on_load = nullptr;
  describe_state<WhiteProbe>(out);
  return 0;
}
