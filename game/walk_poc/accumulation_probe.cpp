// walk_poc_accumulation: the fixture of a module with the frame accumulation in its own graphics
// settings (hotload ABI 15; roadmap R496; docs/subsystems/apps.md, "The accumulation, switched by a
// game"). `set_accumulation` below is what an options screen calls when its switch is thrown.
//
// On its ticks, counted from its first: at 1 it reads the setting; at 2 it asks what a host must
// refuse (`mean`, which is the tests', and a name it does not have); at 3 it turns it on; at 4 it
// reads it back; at 5 it asks for on again beside the cascaded maps, in one request; at 6 it turns
// it off; at 7 it reads it back. Then as a player would, with time to look: on at 60, off at 1200;
// and at 1680 it reads it a last time and ends the run with every answer. Its state is the tick it
// is at (accumulation_probe.schema), so a new run asks it all again.

#include <foundation/hotload/module_state.h>

#include <cstdio>
#include <schemas/accumulation_probe.h>

using namespace engine;
using namespace engine::hotload;
using AccumulationProbe = walk_poc::AccumulationProbe;

namespace {

// The answer, built in a fixed buffer: a module allocates nothing on a tick.
char g_json[2048];
u32 g_at = 0;
void put(const char* text) {
  while (*text != '\0' && g_at + 1 < sizeof(g_json))
    g_json[g_at++] = *text++;
  g_json[g_at] = '\0';
}

// The setting thrown: the request names the accumulation and leaves the rest as it is. `Ok` says
// it is taken, and the frames follow within a moment; `Unsupported` that this run keeps its own,
// for the reason `GraphicsState::accumulation_reason` gives.
Result set_accumulation(ModuleContext* context, bool on) {
  GraphicsRequest request;
  std::snprintf(request.accumulation, sizeof request.accumulation, "%s", on ? "on" : "off");
  return request_graphics(context, request);
}

void answer(const char* name, Result result) {
  char line[96];
  std::snprintf(line, sizeof line, ",\"%s\":%u", name, static_cast<u32>(result));
  put(line);
}

Result ask(ModuleContext* context, const char* accumulation, const char* shadows = "") {
  GraphicsRequest request;
  std::snprintf(request.accumulation, sizeof request.accumulation, "%s", accumulation);
  std::snprintf(request.shadows, sizeof request.shadows, "%s", shadows);
  return request_graphics(context, request);
}

void read(ModuleContext* context, const char* name) {
  GraphicsState state;
  const Result r = graphics_state(context, state);
  char line[256];
  std::snprintf(line, sizeof line, "%s\"%s\":{\"result\":%u,\"set\":\"%s\",\"movable\":%u}",
                g_at > 1 ? "," : "", name, static_cast<u32>(r), state.accumulation,
                state.accumulation_movable);
  put(line);
}

void game_tick(ModuleContext* context, View, f32) {
  const u32 tick = ++state<AccumulationProbe>(context).ticks;
  if (tick == 1) {
    g_at = 0;
    put("{");
    read(context, "start");
  }
  if (tick == 2) {
    answer("mean", ask(context, "mean"));
    answer("unknown", ask(context, "sharp"));
  }
  if (tick == 3) answer("on", set_accumulation(context, true));
  if (tick == 4) read(context, "after_on");
  if (tick == 5) answer("with_shadows", ask(context, "on", "csm"));
  if (tick == 6) answer("off", set_accumulation(context, false));
  if (tick == 7) read(context, "after_off");
  if (tick == 60) answer("played_on", set_accumulation(context, true));
  if (tick == 1200) answer("played_off", set_accumulation(context, false));
  if (tick == 1680) {
    read(context, "end");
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
  out->name = "walk_poc_accumulation";
  out->exports = exports;
  out->export_count = static_cast<u32>(sizeof(exports) / sizeof(exports[0]));
  out->on_load = nullptr;
  describe_state<AccumulationProbe>(out);
  return 0;
}
