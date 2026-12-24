// The only translation unit in the engine that includes miniaudio (cmake/EngineAudio.cmake,
// docs/subsystems/audio.md "What miniaudio is asked to do"). The implementation is compiled once,
// as C, into engine_miniaudio; this file sees its declarations and nothing sees this file's.
#include "backend.h"

#include <core/base/macros.h>
#include <domain/audio/format.h>
#include <domain/audio/mixer.h>

#include <cstring>
#include <limits>
#include <memory>
#include <miniaudio.h>

namespace engine::audio {

// The device and the context it was opened from, at addresses that do not move: miniaudio's
// device thread holds a pointer to both, and its callbacks reach the rest through `pUserData`,
// which is a view: the owner is a unique_ptr on the controlling thread (docs/subsystems/audio.md,
// "Who owns what, and the order it goes in").
struct Output::Device {
  Device() = default;
  // The whole teardown, from however far the open got: the device, then the context it was opened
  // from (`ma_context_uninit` asks that no device of it be left), then, once this returns, the
  // memory both are in.
  ~Device() {
    closing.store(true, std::memory_order_release);
    // Stops the device and joins its thread: after this no callback is running or will run.
    if (device_open) ma_device_uninit(&device);
    if (context_open) ma_context_uninit(&context);
  }
  ENGINE_NON_COPYABLE(Device);

  ma_context context;
  ma_device device;
  Mixer* mixer = nullptr;
  // The output's `DeviceEvent` flags: the notification callback sets bits here and does nothing
  // else.
  std::atomic<u32>* events = nullptr;
  // Set before the device is closed on purpose, so the `stopped` notification that closing
  // causes is not taken for a lost device.
  std::atomic<bool> closing{false};
  // What was initialized, and so what the destructor has to undo.
  bool context_open = false;
  bool device_open = false;
};

namespace backend {

namespace {

// The platform APIs the engine asks, in order. One on Windows: WASAPI is on every Windows the
// engine supports, and DirectSound and WinMM are compiled out. On Linux PulseAudio first (it is
// what a desktop runs, and PipeWire answers it), then ALSA for a machine with no sound server.
// Both are loaded at run time, so their absence is a failed init here and not a failed build.
#if ENGINE_PLATFORM_WINDOWS
constexpr ma_backend k_backends[] = {ma_backend_wasapi};
#else
constexpr ma_backend k_backends[] = {ma_backend_pulseaudio, ma_backend_alsa};
#endif
constexpr ma_uint32 k_backend_count =
    static_cast<ma_uint32>(sizeof(k_backends) / sizeof(k_backends[0]));

const char* backend_name(ma_backend backend) noexcept {
  switch (backend) {
    case ma_backend_wasapi: return "wasapi";
    case ma_backend_pulseaudio: return "pulseaudio";
    case ma_backend_alsa: return "alsa";
    default: return "other";
  }
}

bool init_context(ma_context& context) noexcept {
  ma_context_config config = ma_context_config_init();
  // No sound server is started on the engine's behalf: a machine without one has no devices, and
  // that is an answer (device.h).
  config.pulse.tryAutoSpawn = MA_FALSE;
  return ma_context_init(k_backends, k_backend_count, &config, &context) == MA_SUCCESS;
}

// Reads of 4096 frames straight into the clip's own buffer: large enough that the per-call
// overhead vanishes, and the buffer grows geometrically when the decoder could not say its length
// up front (MP3 without a Xing header).
constexpr u32 k_read_frames = 4096;

DecodeStatus read_all(ma_decoder& decoder, u32 channels, DecodedClip& out) {
  // A u32 counts the samples, so the clip's frame count times its channels must fit one.
  constexpr u64 k_max_samples = std::numeric_limits<u32>::max() - u64{k_read_frames} * 2u;
  ma_uint64 expected = 0;
  if (ma_decoder_get_length_in_pcm_frames(&decoder, &expected) == MA_SUCCESS && expected > 0 &&
      expected * channels < k_max_samples) {
    out.samples.reserve(static_cast<u32>(expected * channels) + k_read_frames * channels);
  }
  u64 total = 0;
  for (;;) {
    const u32 at = out.samples.size();
    out.samples.resize(at + k_read_frames * channels);
    ma_uint64 read = 0;
    const ma_result result =
        ma_decoder_read_pcm_frames(&decoder, out.samples.data() + at, k_read_frames, &read);
    out.samples.resize(at + static_cast<u32>(read) * channels);
    total += read;
    if (total * channels >= k_max_samples) return DecodeStatus::TooLong;
    if (result == MA_AT_END || (result == MA_SUCCESS && read == 0)) break;
    if (result != MA_SUCCESS) return DecodeStatus::Corrupt;
  }
  if (total == 0) return DecodeStatus::Empty;
  out.frames = static_cast<u32>(total);
  return DecodeStatus::Ok;
}

}  // namespace

DecodeStatus decode(std::span<const u8> encoded, DecodedClip& out) {
  out = DecodedClip{};
  if (encoded.empty()) return DecodeStatus::UnknownFormat;

  // First with the source's own channel count, to learn it; a source with more than two channels
  // is opened a second time with miniaudio's channel converter folding it to stereo.
  ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, k_sample_rate);
  config.resampling.algorithm = ma_resample_algorithm_linear;
  // The highest filter order miniaudio offers: this runs once per clip at load, never per block,
  // so there is no reason to alias a 96 kHz source to save a few microseconds.
  config.resampling.linear.lpfOrder = MA_MAX_FILTER_ORDER;

  ma_decoder decoder;
  if (ma_decoder_init_memory(encoded.data(), encoded.size(), &config, &decoder) != MA_SUCCESS)
    return DecodeStatus::UnknownFormat;

  ma_format source_format = ma_format_unknown;
  ma_uint32 source_channels = 0;
  ma_uint32 source_rate = 0;
  if (ma_data_source_get_data_format(decoder.pBackend, &source_format, &source_channels,
                                     &source_rate, nullptr, 0) != MA_SUCCESS) {
    ma_decoder_uninit(&decoder);
    return DecodeStatus::Corrupt;
  }
  if (source_channels == 0 || source_rate == 0) {
    ma_decoder_uninit(&decoder);
    return DecodeStatus::Corrupt;
  }

  u32 channels = decoder.outputChannels;
  if (channels > 2) {
    ma_decoder_uninit(&decoder);
    config.channels = 2;
    if (ma_decoder_init_memory(encoded.data(), encoded.size(), &config, &decoder) != MA_SUCCESS)
      return DecodeStatus::Corrupt;
    channels = decoder.outputChannels;
  }
  if (channels != 1 && channels != 2) {
    ma_decoder_uninit(&decoder);
    return DecodeStatus::Corrupt;
  }

  const DecodeStatus status = read_all(decoder, channels, out);
  ma_decoder_uninit(&decoder);
  if (status != DecodeStatus::Ok) {
    out = DecodedClip{};
    return status;
  }
  out.channels = static_cast<u8>(channels);
  out.source_channels = static_cast<u8>(source_channels > 255u ? 255u : source_channels);
  out.source_rate = source_rate;
  return DecodeStatus::Ok;
}

// ---- incremental decoding ----------------------------------------------------------------------
//
// miniaudio reads a source through a VFS — open, read, seek, tell, size — and the decoder is opened
// with `ma_decoder_init_vfs`, which is the one entry point that gives every decoder a `tell`
// (dr_wav uses it to clamp a data chunk that claims more than the file holds; the memory decoder
// `decode` uses has one too, so the two read a malformed file the same way). The "file" the VFS
// opens is the StreamDecoder itself, and its reads are the source's: a copy out of the store's
// bytes, or a positional read of the file by range.

struct StreamDecoder {
  StreamDecoder() = default;
  // The decoder closes its "file" through the VFS, so it goes while the members the VFS reads are
  // still there.
  ~StreamDecoder() {
    if (open) ma_decoder_uninit(&decoder);
  }
  ENGINE_NON_COPYABLE(StreamDecoder);

  // First: miniaudio casts the `ma_vfs*` it is handed to `ma_vfs_callbacks*`.
  ma_vfs_callbacks vfs;
  ByteSource source;
  u64 position = 0;
  ma_decoder decoder;
  bool open = false;
  // A file is read ahead a window at a time: the decoders ask for a few kilobytes per call, and a
  // positional read is a system call and a wait, so without it a quarter second of 16-bit stereo
  // was a dozen reads (audio.stream.fill_wav_file, docs/subsystems/audio.md "Streaming").
  Vector<u8> window;
  u64 window_start = 0;
  u64 window_bytes = 0;
};

// The read-ahead window: 64 KiB is a whole fill of 16-bit stereo (48 KB at the default fill-ahead)
// in one read, and a hundredth of a stream's ring in memory.
inline constexpr u64 k_stream_read_ahead = 64u * 1024u;

namespace {

u64 source_size(const ByteSource& source) noexcept {
  return source.file != nullptr ? source.size : static_cast<u64>(source.memory.size());
}

StreamDecoder& decoder_of(ma_vfs_file file) noexcept { return *static_cast<StreamDecoder*>(file); }

ma_result vfs_open(ma_vfs* vfs, const char*, ma_uint32, ma_vfs_file* file) {
  // The file is the decoder the VFS belongs to (its first member, so the same address); every open
  // starts at the beginning.
  StreamDecoder& d = *static_cast<StreamDecoder*>(vfs);
  d.position = 0;
  *file = &d;
  return MA_SUCCESS;
}

ma_result vfs_open_w(ma_vfs* vfs, const wchar_t*, ma_uint32 mode, ma_vfs_file* file) {
  return vfs_open(vfs, nullptr, mode, file);
}

ma_result vfs_close(ma_vfs*, ma_vfs_file) { return MA_SUCCESS; }

ma_result vfs_read(ma_vfs*, ma_vfs_file file, void* dst, size_t bytes, size_t* read) {
  StreamDecoder& d = decoder_of(file);
  if (read != nullptr) *read = 0;
  const u64 total = source_size(d.source);
  const u64 remaining = total > d.position ? total - d.position : 0u;
  const u64 n = bytes < remaining ? static_cast<u64>(bytes) : remaining;
  if (n == 0) return bytes == 0 ? MA_SUCCESS : MA_AT_END;
  u64 got = n;
  if (d.source.file != nullptr) {
    const bool inside =
        d.position >= d.window_start && d.position + n <= d.window_start + d.window_bytes;
    if (!inside && n < k_stream_read_ahead) {
      // Refill the window from here: one read serves this call and the next several.
      if (d.window.size() != k_stream_read_ahead) d.window.resize_exact(k_stream_read_ahead);
      u64 filled = 0;
      if (d.source.file->read_at(d.position, d.window.data(), k_stream_read_ahead, filled) !=
          io::Status::Ok) {
        d.window_bytes = 0;
        return MA_IO_ERROR;
      }
      d.window_start = d.position;
      d.window_bytes = filled;
    }
    if (d.position >= d.window_start && d.position + n <= d.window_start + d.window_bytes) {
      std::memcpy(dst, d.window.data() + (d.position - d.window_start), static_cast<size_t>(n));
    } else {
      // Larger than the window, or past what the file held when it was read: straight through.
      if (d.source.file->read_at(d.position, dst, n, got) != io::Status::Ok) return MA_IO_ERROR;
      if (got == 0) return MA_AT_END;
    }
  } else {
    std::memcpy(dst, d.source.memory.data() + d.position, static_cast<size_t>(n));
  }
  d.position += got;
  if (read != nullptr) *read = static_cast<size_t>(got);
  return MA_SUCCESS;
}

ma_result vfs_write(ma_vfs*, ma_vfs_file, const void*, size_t, size_t* written) {
  if (written != nullptr) *written = 0;
  return MA_NOT_IMPLEMENTED;
}

ma_result vfs_seek(ma_vfs*, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin) {
  StreamDecoder& d = decoder_of(file);
  const i64 total = static_cast<i64>(source_size(d.source));
  i64 base = 0;
  if (origin == ma_seek_origin_current) base = static_cast<i64>(d.position);
  if (origin == ma_seek_origin_end) base = total;
  const i64 target = base + static_cast<i64>(offset);
  if (target < 0 || target > total) return MA_BAD_SEEK;
  d.position = static_cast<u64>(target);
  return MA_SUCCESS;
}

ma_result vfs_tell(ma_vfs*, ma_vfs_file file, ma_int64* cursor) {
  *cursor = static_cast<ma_int64>(decoder_of(file).position);
  return MA_SUCCESS;
}

ma_result vfs_info(ma_vfs*, ma_vfs_file file, ma_file_info* info) {
  info->sizeInBytes = source_size(decoder_of(file).source);
  return MA_SUCCESS;
}

// The configuration `decode` uses, so a streamed clip is the same samples as a stored one.
ma_decoder_config stream_config(u32 channels) noexcept {
  ma_decoder_config config = ma_decoder_config_init(ma_format_f32, channels, k_sample_rate);
  config.resampling.algorithm = ma_resample_algorithm_linear;
  config.resampling.linear.lpfOrder = MA_MAX_FILTER_ORDER;
  return config;
}

bool init_stream(StreamDecoder& d, u32 channels) noexcept {
  const ma_decoder_config config = stream_config(channels);
  // A name with no extension (miniaudio refuses an empty one): the decoder is found by trying each
  // in turn, as the memory decoder does, rather than guessed from a suffix.
  d.open = ma_decoder_init_vfs(&d.vfs, "stream", &config, &d.decoder) == MA_SUCCESS;
  return d.open;
}

}  // namespace

void StreamDecoderDelete::operator()(StreamDecoder* decoder) const noexcept {
  delete decoder;  // engine-lint: allow-raw-new the unique_ptr's deleter
}

StreamDecoderPtr open_stream_decoder(const ByteSource& source, StreamFormat& format,
                                     DecodeStatus& status) {
  format = StreamFormat{};
  status = DecodeStatus::UnknownFormat;
  if (source_size(source) == 0) return nullptr;
  auto d = std::make_unique<StreamDecoder>();
  d->vfs.onOpen = vfs_open;
  d->vfs.onOpenW = vfs_open_w;
  d->vfs.onClose = vfs_close;
  d->vfs.onRead = vfs_read;
  d->vfs.onWrite = vfs_write;
  d->vfs.onSeek = vfs_seek;
  d->vfs.onTell = vfs_tell;
  d->vfs.onInfo = vfs_info;
  d->source = source;

  if (!init_stream(*d, 0)) return nullptr;
  ma_format source_format = ma_format_unknown;
  ma_uint32 source_channels = 0;
  ma_uint32 source_rate = 0;
  if (ma_data_source_get_data_format(d->decoder.pBackend, &source_format, &source_channels,
                                     &source_rate, nullptr, 0) != MA_SUCCESS ||
      source_channels == 0 || source_rate == 0) {
    status = DecodeStatus::Corrupt;
    return nullptr;
  }
  u32 channels = d->decoder.outputChannels;
  if (channels > 2) {
    // As `decode` does: opened again with the channel converter folding it to stereo.
    ma_decoder_uninit(&d->decoder);
    d->open = false;
    if (!init_stream(*d, 2)) {
      status = DecodeStatus::Corrupt;
      return nullptr;
    }
    channels = d->decoder.outputChannels;
  }
  if (channels != 1 && channels != 2) {
    status = DecodeStatus::Corrupt;
    return nullptr;
  }
  ma_uint64 frames = 0;
  if (ma_decoder_get_length_in_pcm_frames(&d->decoder, &frames) != MA_SUCCESS) frames = 0;
  format.frames = frames;
  format.channels = static_cast<u8>(channels);
  format.source_channels = static_cast<u8>(source_channels > 255u ? 255u : source_channels);
  format.source_rate = source_rate;
  status = DecodeStatus::Ok;
  return StreamDecoderPtr(d.release());
}

u32 read_stream_decoder(StreamDecoder* d, f32* out, u32 frames, DecodeStatus& status) {
  status = DecodeStatus::Ok;
  if (frames == 0) return 0;
  ma_uint64 read = 0;
  const ma_result result = ma_decoder_read_pcm_frames(&d->decoder, out, frames, &read);
  if (result != MA_SUCCESS && result != MA_AT_END) status = DecodeStatus::Corrupt;
  return static_cast<u32>(read);
}

bool seek_stream_decoder(StreamDecoder* d, u64 frame) {
  return ma_decoder_seek_to_pcm_frame(&d->decoder, frame) == MA_SUCCESS;
}

DecodeStatus probe(const ByteSource& source, StreamFormat& format) {
  DecodeStatus status = DecodeStatus::Ok;
  const StreamDecoderPtr closed_on_return = open_stream_decoder(source, format, status);
  return status;
}

namespace {

// ---- channel maps -------------------------------------------------------------------------------

Speaker speaker_of(ma_channel channel) noexcept {
  switch (channel) {
    case MA_CHANNEL_MONO: return Speaker::Mono;
    case MA_CHANNEL_FRONT_LEFT: return Speaker::FrontLeft;
    case MA_CHANNEL_FRONT_RIGHT: return Speaker::FrontRight;
    case MA_CHANNEL_FRONT_CENTER: return Speaker::FrontCentre;
    case MA_CHANNEL_LFE: return Speaker::LowFrequency;
    case MA_CHANNEL_BACK_LEFT: return Speaker::BackLeft;
    case MA_CHANNEL_BACK_RIGHT: return Speaker::BackRight;
    case MA_CHANNEL_SIDE_LEFT: return Speaker::SideLeft;
    case MA_CHANNEL_SIDE_RIGHT: return Speaker::SideRight;
    case MA_CHANNEL_TOP_FRONT_LEFT: return Speaker::TopFrontLeft;
    case MA_CHANNEL_TOP_FRONT_RIGHT: return Speaker::TopFrontRight;
    case MA_CHANNEL_TOP_BACK_LEFT: return Speaker::TopBackLeft;
    case MA_CHANNEL_TOP_BACK_RIGHT: return Speaker::TopBackRight;
    default: return Speaker::Count;  // a position no shipped profile has
  }
}

ma_channel channel_of(Speaker speaker) noexcept {
  switch (speaker) {
    case Speaker::Mono: return MA_CHANNEL_MONO;
    case Speaker::FrontLeft: return MA_CHANNEL_FRONT_LEFT;
    case Speaker::FrontRight: return MA_CHANNEL_FRONT_RIGHT;
    case Speaker::FrontCentre: return MA_CHANNEL_FRONT_CENTER;
    case Speaker::LowFrequency: return MA_CHANNEL_LFE;
    case Speaker::BackLeft: return MA_CHANNEL_BACK_LEFT;
    case Speaker::BackRight: return MA_CHANNEL_BACK_RIGHT;
    case Speaker::SideLeft: return MA_CHANNEL_SIDE_LEFT;
    case Speaker::SideRight: return MA_CHANNEL_SIDE_RIGHT;
    case Speaker::TopFrontLeft: return MA_CHANNEL_TOP_FRONT_LEFT;
    case Speaker::TopFrontRight: return MA_CHANNEL_TOP_FRONT_RIGHT;
    case Speaker::TopBackLeft: return MA_CHANNEL_TOP_BACK_LEFT;
    case Speaker::TopBackRight: return MA_CHANNEL_TOP_BACK_RIGHT;
    case Speaker::Count: break;
  }
  return MA_CHANNEL_NONE;
}

// Nothing plays through a probe: it is initialized to read the endpoint and never started.
void silent_callback(ma_device*, void*, const void*, ma_uint32) {}

// Uninitializes a device whose memory something else owns.
struct DeviceUninit {
  void operator()(ma_device* device) const noexcept { ma_device_uninit(device); }
};

// What the endpoint really is. The platform only says once a device is opened — WASAPI's mix format
// carries the speaker mask, PulseAudio's sink its channel map — so the device is opened in its own
// native format, read, and closed without ever starting.
struct Endpoint {
  u32 channels = 0;
  u32 sample_rate = 0;
  u32 map_channels = 0;
  ma_channel map[MA_MAX_CHANNELS] = {};
  ChannelLayout layout = ChannelLayout::Unknown;
};

bool probe(ma_context& context, const ma_device_id* id, Endpoint& out) {
  ma_device_config config = ma_device_config_init(ma_device_type_playback);
  config.playback.pDeviceID = id;
  config.playback.format = ma_format_f32;
  config.playback.channels = 0;  // native
  config.sampleRate = 0;         // native
  config.dataCallback = silent_callback;
  // ma_device is large; it lives on the heap for the few milliseconds the probe takes,
  // and `ma_device_init` clears it first, so nothing else does.
  const auto device = std::make_unique_for_overwrite<ma_device>();
  if (ma_device_init(&context, &config, device.get()) != MA_SUCCESS) return false;
  // Declared after the memory, so it goes first: uninitialized, then freed.
  const std::unique_ptr<ma_device, DeviceUninit> initialized(device.get());
  out.channels = device->playback.internalChannels;
  out.sample_rate = device->playback.internalSampleRate;
  out.map_channels = out.channels < MA_MAX_CHANNELS ? out.channels : MA_MAX_CHANNELS;
  Speaker speakers[MA_MAX_CHANNELS];
  for (u32 c = 0; c < out.map_channels; ++c) {
    out.map[c] = device->playback.internalChannelMap[c];
    speakers[c] = speaker_of(out.map[c]);
  }
  out.layout = layout_from_speakers(std::span<const Speaker>(speakers, out.map_channels));
  return true;
}

// The endpoint's id in the spelling the platform file takes (endpoint.h), or null.
const endpoint::IdChar* platform_id(const ma_context& context, const ma_device_id& id) noexcept {
#if ENGINE_PLATFORM_WINDOWS
  return context.backend == ma_backend_wasapi ? id.wasapi : nullptr;
#else
  (void)context;
  (void)id;
  return nullptr;
#endif
}

DeviceInfo describe(ma_context& context, const ma_device_info& device) {
  DeviceInfo info;
  info.name = device.name;
  info.is_default = device.isDefault != MA_FALSE;
  info.form_factor = endpoint::form_factor(platform_id(context, device.id));
  Endpoint endpoint;
  if (probe(context, &device.id, endpoint)) {
    info.layout = endpoint.layout;
    info.channels = endpoint.channels;
    info.sample_rate = endpoint.sample_rate;
    return info;
  }
  // A device that would not open to be read is still a device: whatever the platform lists for it
  // without opening, and an `Unknown` layout.
  ma_device_info detail;
  if (ma_context_get_device_info(&context, ma_device_type_playback, &device.id, &detail) ==
          MA_SUCCESS &&
      detail.nativeDataFormatCount > 0) {
    info.channels = detail.nativeDataFormats[0].channels;
    info.sample_rate = detail.nativeDataFormats[0].sampleRate;
  }
  return info;
}

// The audio thread's entry point. Everything below it is Mixer::render: no allocation, no lock,
// no log. `ma_device_config::noPreSilencedOutputBuffer` is set because render overwrites the whole
// buffer, and `noClip` because render clips itself.
void data_callback(ma_device* device, void* output, const void* input, ma_uint32 frames) {
  (void)input;
  static_cast<Output::Device*>(device->pUserData)->mixer->render(static_cast<f32*>(output), frames);
}

// miniaudio's device notifications, on whichever thread the backend raises them. They set a bit
// and return: the reopen is `Output::update()`'s, on the controlling thread (device.h).
void notification_callback(const ma_device_notification* notification) {
  auto* device = static_cast<Output::Device*>(notification->pDevice->pUserData);
  if (device == nullptr || device->closing.load(std::memory_order_acquire)) return;
  DeviceEvent event;
  switch (notification->type) {
    case ma_device_notification_type_stopped: event = DeviceEvent::Stopped; break;
    case ma_device_notification_type_rerouted: event = DeviceEvent::Rerouted; break;
    default: return;  // started, and the mobile platforms' interruptions and unlocks
  }
  device->events->fetch_or(static_cast<u32>(event), std::memory_order_release);
}

}  // namespace

DeviceList enumerate() {
  DeviceList list;
  ma_context context;
  if (!init_context(context)) return list;
  list.backend = backend_name(context.backend);

  ma_device_info* playback = nullptr;
  ma_uint32 playback_count = 0;
  if (ma_context_get_devices(&context, &playback, &playback_count, nullptr, nullptr) ==
      MA_SUCCESS) {
    // The list belongs to the context and a probe may refresh it, so it is copied first.
    Vector<ma_device_info> devices;
    devices.append(std::span<const ma_device_info>(playback, playback_count));
    list.devices.reserve(playback_count);
    for (const ma_device_info& device : devices)
      list.devices.push_back(describe(context, device));
  }
  ma_context_uninit(&context);
  return list;
}

Output::DevicePtr open_device(const DeviceRequest& request, Mixer& mixer, std::atomic<u32>& events,
                              DeviceInfo& opened, std::string& why) {
  // Value-initialized: miniaudio's two structs start zeroed, as it expects. Every failure below
  // just returns, and the destructor undoes what was initialized.
  auto out = std::make_unique<Output::Device>();
  out->mixer = &mixer;
  out->events = &events;
  if (!init_context(out->context)) {
    why = "no platform audio API initialized";
    return nullptr;
  }
  out->context_open = true;

  ma_device_info* playback = nullptr;
  ma_uint32 playback_count = 0;
  if (ma_context_get_devices(&out->context, &playback, &playback_count, nullptr, nullptr) !=
          MA_SUCCESS ||
      playback_count == 0) {
    why = "no playback device";
    return nullptr;
  }

  // The named device, or the default one — which is also what a null id opens.
  ma_device_info chosen{};
  bool found = false;
  const bool by_name = request.name != nullptr && !request.name->empty();
  for (ma_uint32 i = 0; i < playback_count && !found; ++i) {
    if (by_name ? *request.name == playback[i].name : playback[i].isDefault != MA_FALSE) {
      chosen = playback[i];
      found = true;
    }
  }
  if (!found && by_name) {
    why = "no playback device named '" + *request.name + "'";
    return nullptr;
  }
  if (!found) chosen = playback[0];

  // Feed the device in the mixer's layout. When the endpoint *is* that layout, open it with the
  // endpoint's own channel map, so a 5.1 whose surrounds the platform labels "side" is fed as it
  // stands and the platform converts nothing; otherwise with the table's map, and the platform's
  // converter maps the declared layout onto the endpoint.
  const LayoutInfo& layout = layout_info(mixer.layout());
  Endpoint endpoint;
  const bool probed = probe(out->context, &chosen.id, endpoint);
  ma_channel map[k_max_layout_channels];
  if (probed && endpoint.layout == layout.layout) {
    for (u32 c = 0; c < layout.channels; ++c)
      map[c] = endpoint.map[c];
  } else {
    for (u32 c = 0; c < layout.channels; ++c)
      map[c] = channel_of(layout.speakers[c]);
  }

  ma_device_config config = ma_device_config_init(ma_device_type_playback);
  // The default is opened as "the default", not by the id it has today: PulseAudio then moves the
  // stream when the default sink changes and miniaudio says so (`rerouted`); a stream opened by id
  // is pinned to that sink. A named device is opened by its id.
  config.playback.pDeviceID = by_name ? &chosen.id : nullptr;
  config.playback.format = ma_format_f32;
  config.playback.channels = layout.channels;
  config.playback.pChannelMap = map;
  config.sampleRate = k_sample_rate;
  config.periodSizeInFrames = request.period_frames;
  config.performanceProfile = ma_performance_profile_low_latency;
  config.noPreSilencedOutputBuffer = MA_TRUE;
  config.noClip = MA_TRUE;
  // The device thread registers with MMCSS as "Pro Audio" on Windows: the mix has a deadline every
  // period and nothing else on the machine should be able to make it late (device.h). Elsewhere
  // miniaudio's device thread runs at the highest priority the platform grants it.
  config.wasapi.usage = ma_wasapi_usage_pro_audio;
  // miniaudio's own WASAPI rerouting is off. It reinitializes the device on the COM notification
  // thread, holding a mutex that `ma_device_uninit` destroys — so an output closed or reopened from
  // the controlling thread while a reroute was in flight would race it inside miniaudio. The engine
  // owns the policy instead: its own endpoint watcher (endpoint.cpp) and this device's
  // notifications only set a flag, and `Output::update()` reopens on the controlling thread.
  config.wasapi.noAutoStreamRouting = MA_TRUE;
  config.dataCallback = data_callback;
  config.notificationCallback = notification_callback;
  config.pUserData = out.get();

  if (ma_device_init(&out->context, &config, &out->device) != MA_SUCCESS) {
    why = "the device would not open";
    return nullptr;
  }
  out->device_open = true;
  if (ma_device_start(&out->device) != MA_SUCCESS) {
    why = "the device would not start";
    return nullptr;
  }

  opened = DeviceInfo{};
  opened.name = out->device.playback.name;
  opened.is_default = !by_name || chosen.isDefault != MA_FALSE;
  opened.form_factor = endpoint::form_factor(platform_id(out->context, out->device.playback.id));
  opened.channels = out->device.playback.internalChannels;
  opened.sample_rate = out->device.playback.internalSampleRate;
  Speaker speakers[MA_MAX_CHANNELS];
  const u32 count = opened.channels < MA_MAX_CHANNELS ? opened.channels : MA_MAX_CHANNELS;
  for (u32 c = 0; c < count; ++c)
    speakers[c] = speaker_of(out->device.playback.internalChannelMap[c]);
  opened.layout = layout_from_speakers(std::span<const Speaker>(speakers, count));
  return Output::DevicePtr(out.release());
}

bool device_stopped(const Output::Device* device) noexcept {
  return ma_device_get_state(&device->device) == ma_device_state_stopped;
}

const endpoint::IdChar* endpoint_id(const Output::Device* device) noexcept {
  return platform_id(device->context, device->device.playback.id);
}

}  // namespace backend

void Output::DeviceDelete::operator()(Device* device) const noexcept {
  delete device;  // engine-lint: allow-raw-new the unique_ptr's deleter
}

}  // namespace engine::audio
