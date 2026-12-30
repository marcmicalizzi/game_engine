#pragma once

// The audio capability's protocol methods (docs/plan/06-agent-tooling.md §6.2, ADR-0027's
// "protocol methods" registration point).
//
//   audio.devices   no params -> engine.audio.AudioDevicesResult
//
// The app that owns the dispatcher calls `register_methods()`; engine-host does when the
// capability is in its build, so `engine-cli audio.devices` is the probe for "what can this
// machine play to" — the same question `gpu.adapters` answers for the GPU, and with the same
// property that an empty answer is a normal one.
//
// Answering it **opens every playback endpoint of the machine**, unstarted, to read what each one
// is (`enumerate_devices()`, device.h). A caller that only asks whether the host has audio reads
// the method catalogue (`engine.methods`) and calls nothing.

namespace engine::protocol {
class Dispatcher;
}

namespace engine::audio {

struct DeviceList;
struct AudioDevicesResult;

void register_methods(protocol::Dispatcher& dispatcher);

// What `audio.devices` answers for `list`: each device as it stands, the mix rate, and the layout a
// mixer would be declared with for the list's default device. Fills a fresh `result`. Apart from
// the method so that a test holds the answer over a list of its own, with no endpoint opened
// (docs/subsystems/audio.md, "No test opens the speakers"; roadmap T483).
void fill_devices_result(const DeviceList& list, AudioDevicesResult& result);

}  // namespace engine::audio
