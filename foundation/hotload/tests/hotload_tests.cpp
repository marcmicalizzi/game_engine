// The hot-reloadable game module host (docs/subsystems/hotload.md): load, call, read through views,
// poll, swap a rebuilt module in with its state carried through the schema descriptors, refuse a
// build that cannot take over and keep the old one running, and leave nothing loaded or locked.
//
// The modules are real shared libraries built by engine_game_module() (tests/modules/), and one
// test compiles a new build from source with the helper's exported command. Every library the
// host loads is a copy in the test's own scratch directory.
#include "hotload_test_support.h"

#include <core/schema/ops.h>
#include <foundation/hotload/module_host.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <schemas/hotload_test.h>
#include <span>
#include <string>
#include <string_view>

#if defined(__linux__)
#include <dlfcn.h>
#endif

using namespace engine;
using namespace engine::hotload;
using engine::hotload::test::build_module;
using engine::hotload::test::in_bundle;
using engine::hotload::test::place;
using engine::hotload::test::write_text;

namespace {

struct Counter {
  ModuleHost host;
  FunctionId bump, get, build, read_health;

  explicit Counter(const engine::test::TempDir& dir)
      : host(HostConfig{.shadow_directory = dir.file("shadow")}) {}

  Status load(const std::string& path) {
    const Status status = host.load(path);
    if (status != Status::Ok) return status;
    REQUIRE(host.find<VoidFn>("bump", bump) == Status::Ok);
    REQUIRE(host.find<NumberFn>("get", get) == Status::Ok);
    REQUIRE(host.find<NumberFn>("build", build) == Status::Ok);
    REQUIRE(host.find<ViewNumberFn>("read_health", read_health) == Status::Ok);
    return status;
  }
  void call_bump() { host.function<VoidFn>(bump)(host.context()); }
  f64 call_get() { return host.function<NumberFn>(get)(host.context(), 0.0); }
  f64 call_build() { return host.function<NumberFn>(build)(host.context(), 0.0); }
  f64 call_read_health(View view) {
    return host.function<ViewNumberFn>(read_health)(host.context(), view);
  }
};

bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

bool listed(const Vector<std::string>& names, std::string_view name) {
  for (const std::string& n : names)
    if (n == name) return true;
  return false;
}

// ---- hand-built state descriptors for the nested-struct migration cases (roadmap F35) ----------
//
// Two builds of one state are one qualified name with two layouts, which the registry would refuse
// as a collision, so these are written the way schemac writes a descriptor, by hand and never
// registered: each case is two descriptors, the old state's values and the report expected.

schema::TypeRef scalar_ref(schema::Kind kind, usize size) {
  schema::TypeRef r;
  r.kind = kind;
  r.size = size;
  r.align = size;
  return r;
}

schema::TypeRef struct_ref(const schema::TypeInfo& type) {
  schema::TypeRef r;
  r.kind = schema::Kind::Struct;
  r.size = type.size;
  r.align = type.align;
  r.type = &type;
  return r;
}

schema::TypeRef fixed_ref(const schema::TypeRef& element, u32 count, usize size, usize align,
                          const schema::ArrayOps& ops) {
  schema::TypeRef r;
  r.kind = schema::Kind::FixedArray;
  r.fixed_count = count;
  r.size = size;
  r.align = align;
  r.element = &element;
  r.array_ops = &ops;
  return r;
}

schema::FieldInfo field_info(const char* name, const schema::TypeRef& type, usize offset) {
  schema::FieldInfo f{};
  f.name = name;
  f.type = type;
  f.offset = static_cast<u32>(offset);
  f.since_version = 1;
  f.flags = 0;
  f.doc = "";
  return f;
}

schema::TypeInfo struct_info(const char* qualified_name, const char* name, usize size, usize align,
                             std::span<const schema::FieldInfo> fields,
                             const schema::StructOps& ops) {
  schema::TypeInfo t{};
  t.qualified_name = qualified_name;
  t.name = name;
  t.ns = "engine.hotload_test";
  t.kind = schema::Kind::Struct;
  t.size = static_cast<u32>(size);
  t.align = static_cast<u32>(align);
  t.version = 1;
  t.flags = 0;
  t.tag = "";
  t.doc = "";
  t.fields = fields;
  t.enum_underlying = schema::Kind::Bool;
  t.ops = &ops;
  return t;
}

// The element structs: one field each, at offset 0 and the whole struct, named and kinded by the
// struct so a descriptor can be built for any of them. `SlotHp` is the old build's; the others are
// what a new build made of it: the field renamed (defaulting to 5), retyped to i32, widened to f64.
struct SlotHp {
  static constexpr const char* k_field = "hp";
  static constexpr schema::Kind k_kind = schema::Kind::F32;
  f32 hp = 0.0f;
  bool operator==(const SlotHp&) const = default;
};
struct SlotHealth {
  static constexpr const char* k_field = "health";
  static constexpr schema::Kind k_kind = schema::Kind::F32;
  f32 health = 5.0f;
  bool operator==(const SlotHealth&) const = default;
};
struct SlotHpI32 {
  static constexpr const char* k_field = "hp";
  static constexpr schema::Kind k_kind = schema::Kind::I32;
  i32 hp = 0;
  bool operator==(const SlotHpI32&) const = default;
};
struct SlotHpF64 {
  static constexpr const char* k_field = "hp";
  static constexpr schema::Kind k_kind = schema::Kind::F64;
  f64 hp = 0.0;
  bool operator==(const SlotHpF64&) const = default;
};

// `struct Slots { slots: Slot[N] }` with `Slot` one of the element structs above.
template <class Element, u32 N>
struct SlotsState {
  std::array<Element, N> slots{};
  bool operator==(const SlotsState&) const = default;
};

template <class Element, u32 N>
struct SlotsDesc {
  using State = SlotsState<Element, N>;
  schema::FieldInfo slot_fields[1]{};
  schema::TypeInfo slot{};
  schema::TypeRef element{};
  schema::FieldInfo state_fields[1]{};
  schema::TypeInfo state{};

  SlotsDesc() {
    slot_fields[0] = field_info(Element::k_field, scalar_ref(Element::k_kind, sizeof(Element)), 0);
    slot = struct_info("engine.hotload_test.Slot", "Slot", sizeof(Element), alignof(Element),
                       slot_fields, schema::StructOpsFor<Element>::ops);
    element = struct_ref(slot);
    state_fields[0] = field_info(
        "slots",
        fixed_ref(element, N, sizeof(std::array<Element, N>), alignof(std::array<Element, N>),
                  schema::FixedArrayOpsFor<std::array<Element, N>>::ops),
        offsetof(State, slots));
    state = struct_info("engine.hotload_test.Slots", "Slots", sizeof(State), alignof(State),
                        state_fields, schema::StructOpsFor<State>::ops);
  }
  SlotsDesc(const SlotsDesc&) = delete;
  SlotsDesc& operator=(const SlotsDesc&) = delete;
};

// One level deeper: `struct Squads { squads: Squad[2] }`, `struct Squad { id: u32  stats: Stats }`,
// with `Stats` one of the element structs above: a struct inside a struct inside a fixed array.
template <class Inner>
struct Squad {
  u32 id = 0;
  Inner stats{};
  bool operator==(const Squad&) const = default;
};

template <class Inner>
struct SquadsState {
  std::array<Squad<Inner>, 2> squads{};
  bool operator==(const SquadsState&) const = default;
};

template <class Inner>
struct SquadsDesc {
  using Element = Squad<Inner>;
  using State = SquadsState<Inner>;
  schema::FieldInfo stats_fields[1]{};
  schema::TypeInfo stats{};
  schema::FieldInfo squad_fields[2]{};
  schema::TypeInfo squad{};
  schema::TypeRef element{};
  schema::FieldInfo state_fields[1]{};
  schema::TypeInfo state{};

  SquadsDesc() {
    stats_fields[0] = field_info(Inner::k_field, scalar_ref(Inner::k_kind, sizeof(Inner)), 0);
    stats = struct_info("engine.hotload_test.Stats", "Stats", sizeof(Inner), alignof(Inner),
                        stats_fields, schema::StructOpsFor<Inner>::ops);
    squad_fields[0] =
        field_info("id", scalar_ref(schema::Kind::U32, sizeof(u32)), offsetof(Element, id));
    squad_fields[1] = field_info("stats", struct_ref(stats), offsetof(Element, stats));
    squad = struct_info("engine.hotload_test.Squad", "Squad", sizeof(Element), alignof(Element),
                        squad_fields, schema::StructOpsFor<Element>::ops);
    element = struct_ref(squad);
    state_fields[0] = field_info(
        "squads",
        fixed_ref(element, 2, sizeof(std::array<Element, 2>), alignof(std::array<Element, 2>),
                  schema::FixedArrayOpsFor<std::array<Element, 2>>::ops),
        offsetof(State, squads));
    state = struct_info("engine.hotload_test.Squads", "Squads", sizeof(State), alignof(State),
                        state_fields, schema::StructOpsFor<State>::ops);
  }
  SquadsDesc(const SquadsDesc&) = delete;
  SquadsDesc& operator=(const SquadsDesc&) = delete;
};

}  // namespace

TEST_CASE("hotload: load, call, read through a view, and a poll that finds no change") {
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-load");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  Counter counter(dir);
  REQUIRE(counter.load(live) == Status::Ok);
  CHECK(counter.host.generation() == 1);
  CHECK(counter.host.module_name() == "counter");
  CHECK(counter.call_build() == 1.0);
  counter.call_bump();
  counter.call_bump();
  CHECK(counter.call_get() == 2.0);

  hotload_test::Character npc;
  npc.health = 42.0f;
  const View view = counter.host.bind(npc);
  CHECK(counter.call_read_health(view) == 42.0);

  CHECK(counter.host.poll_changes() == 0);
  CHECK(counter.host.generation() == 1);

  FunctionId wrong;
  CHECK(counter.host.find<VoidFn>("get", wrong) == Status::SignatureMismatch);
  CHECK(counter.host.find<VoidFn>("no_such_function", wrong) == Status::NotFound);

  JsonValue state;
  REQUIRE(counter.host.state_json(state));
  u64 count = 0;
  REQUIRE(state.find("count") != nullptr);
  CHECK(state.find("count")->get_u64(count));
  CHECK(count == 2);
  CHECK(counter.host.module_abi() == k_abi_version);
}

TEST_CASE(
    "hotload: modules built against ABI 3 to 8 load on this header's host and run unchanged") {
  // ABI 4 to 11 appended to the table and moved nothing (module_abi.h, `k_abi_oldest`): a build
  // that declares 3 to 8 is what a module compiled against that header hands the host. It loads,
  // its exports run, it reads through a view, and a rebuild against `k_abi_version` takes over
  // from it with its state. And one of 14, the last before the accumulation (R496).
  if (in_bundle()) return;
  struct Old {
    const char* path;
    u32 abi;
  };
  for (const Old old : {Old{HOTLOAD_MODULE_COUNTER_ABI3, 3}, Old{HOTLOAD_MODULE_COUNTER_ABI4, 4},
                        Old{HOTLOAD_MODULE_COUNTER_ABI5, 5}, Old{HOTLOAD_MODULE_COUNTER_ABI6, 6},
                        Old{HOTLOAD_MODULE_COUNTER_ABI7, 7}, Old{HOTLOAD_MODULE_COUNTER_ABI8, 8},
                        Old{HOTLOAD_MODULE_COUNTER_ABI14, 14}}) {
    INFO("ABI " << old.abi);
    engine::test::TempDir dir("hotload-old-abi");
    const std::string live = place(dir, old.path, "live");
    Counter counter(dir);
    REQUIRE_MESSAGE(counter.load(live) == Status::Ok, counter.host.last_error());
    CHECK(counter.host.module_abi() == old.abi);
    counter.call_bump();
    CHECK(counter.call_get() == 1.0);
    hotload_test::Character npc;
    npc.health = 7.0f;
    CHECK(counter.call_read_health(counter.host.bind(npc)) == 7.0);
    place(dir, HOTLOAD_MODULE_COUNTER_V1, "live", 10);
    REQUIRE_MESSAGE(counter.host.reload() == Status::Ok, counter.host.last_error());
    CHECK(counter.host.module_abi() == k_abi_version);
    CHECK(counter.call_get() == 1.0);  // the state carried
  }
}

TEST_CASE(
    "hotload: ABI 6's images and fonts forward, and an older element arrives at the defaults") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, hud_image));
  CHECK(ENGINE_HOTLOAD_HAS(api, hud_font));
  // A table as an ABI 5 host built it ends before the images: the helpers do not call them.
  HostApi v5 = *api;
  v5.size = static_cast<u32>(offsetof(HostApi, hud_image));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v5, hud_image));
  CHECK(ENGINE_HOTLOAD_HAS(&v5, ground_height));
  ModuleContext old_host{&v5, nullptr};
  HudImage panel;
  panel.id = 2;
  panel.path = "hud/panel.png";
  u32 font = 9;
  CHECK(hud_image(&old_host, panel) == Result::Unsupported);
  CHECK(hud_font(&old_host, "hud/font.ttf", 24.0f, font) == Result::Unsupported);
  CHECK(font == 9);

  ModuleContext context{api, nullptr};
  CHECK(hud_image(&context, panel) == Result::Unsupported);  // no game services
  CHECK(hud_font(&context, "hud/font.ttf", 24.0f, font) == Result::Unsupported);
  // The host's own checks, before anything is forwarded.
  HudImage small = panel;
  small.size = 40;
  CHECK(api->hud_image(api->host, &small) == Result::InvalidArgument);
  CHECK(api->hud_image(api->host, nullptr) == Result::InvalidArgument);
  CHECK(api->hud_font(api->host, "a.ttf", 5, 24.0f, nullptr) == Result::InvalidArgument);

  struct Seen {
    u32 image = 0;
    u64 path_length = 0;
    std::string font_path;
    f32 font_px = 0.0f;
    u32 element_size = 0;
    u32 element_font = 0;
    f32 spacing = -1.0f;
    u8 shadow_alpha = 0;
  } seen;
  GameServices services;
  services.user = &seen;
  services.hud_image = [](void* user, const HudImage& i) {
    static_cast<Seen*>(user)->image = i.id;
    static_cast<Seen*>(user)->path_length = i.path_length;
    return Result::Ok;
  };
  services.hud_font = [](void* user, std::string_view path, f32 size_px, u32* out) {
    static_cast<Seen*>(user)->font_path = std::string(path);
    static_cast<Seen*>(user)->font_px = size_px;
    *out = 1;
    return Result::Ok;
  };
  services.hud_element = [](void* user, const HudElement& e) {
    Seen& s = *static_cast<Seen*>(user);
    s.element_size = e.size;
    s.element_font = e.font;
    s.spacing = e.letter_spacing_px;
    s.shadow_alpha = e.shadow_color[3];
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(hud_image(&context, panel) == Result::Ok);
  CHECK(seen.image == 2);
  CHECK(seen.path_length == 13);  // the helper measured the C string
  CHECK(hud_font(&context, "hud/font.ttf", 24.0f, font) == Result::Ok);
  CHECK(font == 1);
  CHECK(seen.font_path == "hud/font.ttf");
  CHECK(seen.font_px == 24.0f);

  // An element as an ABI 5 module built it: ABI 4's 72 bytes, followed in its memory by whatever
  // the module had there. The host reads the 72 and nothing past them, so the new fields arrive
  // at their defaults.
  struct Older {
    HudElement element;
  } older;
  older.element.id = 1;
  older.element.text = "[E] Pick up";
  older.element.text_length = 11;
  older.element.font = 7;  // what an ABI 5 module's memory held past its struct
  older.element.letter_spacing_px = 99.0f;
  older.element.shadow_color[3] = 1;
  older.element.size = k_hud_element_v4_size;
  CHECK(api->hud_element(api->host, &older.element) == Result::Ok);
  CHECK(seen.element_size == k_hud_element_v4_size);
  CHECK(seen.element_font == 0);
  CHECK(seen.spacing == 0.0f);
  CHECK(seen.shadow_alpha == 160);
  // And one of ABI 6's own size arrives whole.
  HudElement styled;
  styled.id = 3;
  styled.font = 1;
  styled.letter_spacing_px = 2.0f;
  CHECK(hud_element(&context, styled) == Result::Ok);
  CHECK(seen.element_size == sizeof(HudElement));
  CHECK(seen.element_font == 1);
  CHECK(seen.spacing == 2.0f);
  // Smaller than ABI 4's is refused, as before.
  older.element.size = k_hud_element_v4_size - 8;
  CHECK(api->hud_element(api->host, &older.element) == Result::InvalidArgument);
}

TEST_CASE("hotload: ABI 5's actor entries and the ground forward, and answer Unsupported without") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_find));
  CHECK(ENGINE_HOTLOAD_HAS(api, ground_height));
  // A table as an ABI 4 host built it ends before the actors: the helpers do not call them.
  HostApi v4 = *api;
  v4.size = static_cast<u32>(offsetof(HostApi, actor_find));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v4, actor_find));
  CHECK(ENGINE_HOTLOAD_HAS(&v4, request_graphics));
  ModuleContext old_host{&v4, nullptr};
  u32 actor = 7;
  f64 height = -1.0;
  const f64 at[3] = {1.0, 2.0, 3.0};
  ActorState state;
  CHECK(actor_find(&old_host, "bar", actor) == Result::Unsupported);
  CHECK(actor_place(&old_host, 0, at, 0.0f) == Result::Unsupported);
  CHECK(actor_state(&old_host, 0, state) == Result::Unsupported);
  CHECK(ground_height(&old_host, 0.0, 0.0, height) == Result::Unsupported);
  CHECK(actor == 7);

  // No game services: every entry answers Unsupported, and a lookup is not remembered.
  ModuleContext context{api, nullptr};
  CHECK(actor_find(&context, "bar", actor) == Result::Unsupported);
  CHECK(actor_spawn(&context, "bar", at, 0.0f, actor) == Result::Unsupported);
  CHECK(actor_play(&context, 0, "bend", 0.0f, true) == Result::Unsupported);
  CHECK(actor_stop(&context, 0, 0.5f) == Result::Unsupported);
  CHECK(actor_speed(&context, 0, 2.0f) == Result::Unsupported);
  CHECK(ground_height(&context, 0.0, 0.0, height) == Result::Unsupported);
  // The host's own checks, before anything is forwarded.
  ActorState small;
  small.size = 16;
  CHECK(api->actor_state(api->host, 0, &small) == Result::InvalidArgument);
  CHECK(api->actor_play(api->host, 0, "be\0nd", 5, 0.0f, 1) == Result::InvalidArgument);
  CHECK(api->actor_place(api->host, 0, nullptr, 0.0f) == Result::InvalidArgument);
  CHECK(api->ground_height(api->host, 0.0, 0.0, nullptr) == Result::InvalidArgument);

  struct Seen {
    std::string clip;
    f32 fade = 0.0f;
    bool looping = false;
    f64 position[3] = {0.0, 0.0, 0.0};
  } seen;
  GameServices services;
  services.user = &seen;
  services.actor_find = [](void*, std::string_view name, u32* out, std::string* why) {
    if (name == "bar") {
      *out = 3;
      return Result::Ok;
    }
    if (why != nullptr) *why = "no actor '" + std::string(name) + "' (the scene names bar)";
    return Result::NotFound;
  };
  services.actor_place = [](void* user, u32, const f64* p, f32) {
    for (u32 k = 0; k < 3; ++k)
      static_cast<Seen*>(user)->position[k] = p[k];
    return Result::Ok;
  };
  services.actor_play = [](void* user, u32, std::string_view clip, f32 fade, bool looping) {
    static_cast<Seen*>(user)->clip = std::string(clip);
    static_cast<Seen*>(user)->fade = fade;
    static_cast<Seen*>(user)->looping = looping;
    return Result::Ok;
  };
  services.actor_state = [](void*, u32 a, ActorState& out) {
    out.instance = a;
    out.pose_hash = 0x1234;
    out.clip[0] = 'b';
    return Result::Ok;
  };
  services.ground_height = [](void*, f64 x, f64 z, f64* out) {
    *out = x + z;
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(actor_find(&context, "bar", actor) == Result::Ok);
  CHECK(actor == 3);
  CHECK(actor_find(&context, "tortoise", actor) == Result::NotFound);  // at a tick: an answer
  CHECK(actor_place(&context, 3, at, 0.5f) == Result::Ok);
  CHECK(seen.position[2] == 3.0);
  CHECK(actor_play(&context, 3, "bend", 0.25f, false) == Result::Ok);
  CHECK(seen.clip == "bend");  // the helper measured the C string
  CHECK(seen.fade == 0.25f);
  CHECK_FALSE(seen.looping);
  CHECK(actor_state(&context, 3, state) == Result::Ok);
  CHECK(state.instance == 3);
  CHECK(state.pose_hash == 0x1234);
  CHECK(state.size == sizeof(ActorState));
  CHECK(ground_height(&context, 2.0, 0.5, height) == Result::Ok);
  CHECK(height == 2.5);
  CHECK(actor_stop(&context, 3, 0.0f) == Result::Unsupported);  // not forwarded: no service
  CHECK(actor_spawn(&context, "bar", at, 0.0f, actor) == Result::Unsupported);
}

TEST_CASE(
    "hotload: ABI 8's aligned placement and ground sample forward, and a module built against 7 "
    "gets as much of ActorState as it owns") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_place_aligned));
  CHECK(ENGINE_HOTLOAD_HAS(api, ground_sample));
  // A table as an ABI 7 host built it ends before the two: the helpers do not call them.
  HostApi v7 = *api;
  v7.size = static_cast<u32>(offsetof(HostApi, actor_place_aligned));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v7, actor_place_aligned));
  CHECK(ENGINE_HOTLOAD_HAS(&v7, hud_font));
  ModuleContext old_host{&v7, nullptr};
  const f64 at[3] = {1.0, 2.0, 3.0};
  const f32 up[3] = {0.0f, 1.0f, 0.0f};
  GroundSample sample;
  CHECK(actor_place_aligned(&old_host, 0, at, 0.0f, up) == Result::Unsupported);
  CHECK(ground_sample(&old_host, 0.0, 0.0, sample) == Result::Unsupported);

  // No game services: both answer Unsupported. The host's own checks come first.
  ModuleContext context{api, nullptr};
  CHECK(actor_place_aligned(&context, 0, at, 0.0f, up) == Result::Unsupported);
  CHECK(ground_sample(&context, 0.0, 0.0, sample) == Result::Unsupported);
  CHECK(api->actor_place_aligned(api->host, 0, nullptr, 0.0f, up, 0.0f) == Result::InvalidArgument);
  CHECK(api->actor_place_aligned(api->host, 0, at, 0.0f, nullptr, 0.0f) == Result::InvalidArgument);
  GroundSample small;
  small.size = 16;
  CHECK(api->ground_sample(api->host, 0.0, 0.0, &small) == Result::InvalidArgument);
  CHECK(api->ground_sample(api->host, 0.0, 0.0, nullptr) == Result::InvalidArgument);

  struct Seen {
    f32 up[3] = {0.0f, 0.0f, 0.0f};
    f32 yaw = -1.0f;
    f32 max_tilt = -1.0f;
    f32 footprint = -1.0f;
  } seen;
  GameServices services;
  services.user = &seen;
  services.actor_place_aligned = [](void* user, u32, const f64*, f32 yaw, const f32* u, f32 max) {
    Seen& s = *static_cast<Seen*>(user);
    s.yaw = yaw;
    s.max_tilt = max;
    for (u32 k = 0; k < 3; ++k)
      s.up[k] = u[k];
    return Result::Ok;
  };
  services.ground_sample = [](void* user, f64 x, f64 z, GroundSample& io) {
    static_cast<Seen*>(user)->footprint = io.footprint_m;
    io.height = x + z;
    io.normal[0] = 0.6f;
    io.normal[1] = 0.8f;
    io.normal[2] = 0.0f;
    return Result::Ok;
  };
  services.actor_state = [](void*, u32 a, ActorState& out) {
    out.instance = a;
    out.pose_hash = 0x1234;
    out.up[0] = 0.5f;
    out.tilt_rad = 0.25f;
    out.tilt_clamped = 1;
    return Result::Ok;
  };
  host.set_game_services(services);
  const f32 slope[3] = {-0.5f, 0.8660254f, 0.0f};
  CHECK(actor_place_aligned(&context, 3, at, 0.5f, slope, 0.7f) == Result::Ok);
  CHECK(seen.up[0] == -0.5f);
  CHECK(seen.yaw == 0.5f);
  CHECK(seen.max_tilt == 0.7f);
  CHECK(ground_sample(&context, 2.0, 0.5, sample, 2.5f) == Result::Ok);
  CHECK(seen.footprint == 2.5f);  // the module's input reached the service
  CHECK(sample.height == 2.5);
  CHECK(sample.normal[0] == 0.6f);
  CHECK(sample.size == sizeof(GroundSample));

  // The state a module built against ABI 7 asks for: the 136 bytes it owns. The memory after them
  // (here the struct's own ABI 8 fields, holding sentinels) is a neighbour's in a real module, and
  // the host fills the 136 and writes nothing past; `size` stays the module's. A module of ABI 8
  // gets the orientation too.
  ActorState older;
  older.size = k_actor_state_v5_size;
  older.up[0] = -9.0f;
  older.up[1] = -8.0f;
  older.tilt_rad = -7.0f;
  older.tilt_clamped = 77;
  CHECK(api->actor_state(api->host, 3, &older) == Result::Ok);
  CHECK(older.size == k_actor_state_v5_size);
  CHECK(older.instance == 3);
  CHECK(older.pose_hash == 0x1234);
  CHECK(older.up[0] == -9.0f);
  CHECK(older.up[1] == -8.0f);
  CHECK(older.tilt_rad == -7.0f);
  CHECK(older.tilt_clamped == 77);
  ActorState current;
  CHECK(actor_state(&context, 3, current) == Result::Ok);
  CHECK(current.size == sizeof(ActorState));
  CHECK(current.up[0] == 0.5f);
  CHECK(current.tilt_rad == 0.25f);
  CHECK(current.tilt_clamped == 1);
  // A size between ABI 5's and ABI 8's is served up to that size, rounded as bytes.
  ActorState middle;
  middle.size = k_actor_state_v5_size + 4;
  CHECK(api->actor_state(api->host, 3, &middle) == Result::Ok);
  CHECK(middle.up[0] == 0.5f);
  CHECK(middle.up[1] == 1.0f);  // past the size: the module's own value, untouched
}

TEST_CASE(
    "hotload: ABI 9's actor shape entries forward, answer Unsupported without services or through "
    "a table that ends before them, and a module built against 8 gets as much of ActorState as it "
    "owns") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_morph));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_scale));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_morph_info));
  // A table as an ABI 8 host built it ends before the three: the helpers do not call them.
  HostApi v8 = *api;
  v8.size = static_cast<u32>(offsetof(HostApi, actor_morph));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v8, actor_morph));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v8, actor_morph_info));
  CHECK(ENGINE_HOTLOAD_HAS(&v8, ground_sample));
  ModuleContext old_host{&v8, nullptr};
  const f32 weights[2] = {0.5f, -0.25f};
  MorphInfo info;
  CHECK(actor_morph(&old_host, 0, weights, 2) == Result::Unsupported);
  CHECK(actor_scale(&old_host, 0, 1.1f) == Result::Unsupported);
  CHECK(actor_morph_info(&old_host, 0, 0, info) == Result::Unsupported);

  // No game services: all three answer Unsupported. The host's own checks come first: a null
  // `weights` with a count, a null or short `MorphInfo`.
  ModuleContext context{api, nullptr};
  CHECK(actor_morph(&context, 0, weights, 2) == Result::Unsupported);
  CHECK(actor_morph(&context, 0, nullptr, 0) == Result::Unsupported);  // count 0: no weights needed
  CHECK(actor_scale(&context, 0, 1.1f) == Result::Unsupported);
  CHECK(actor_morph_info(&context, 0, 0, info) == Result::Unsupported);
  CHECK(api->actor_morph(api->host, 0, nullptr, 2) == Result::InvalidArgument);
  CHECK(api->actor_morph_info(api->host, 0, nullptr) == Result::InvalidArgument);
  MorphInfo small;
  small.size = 16;
  CHECK(api->actor_morph_info(api->host, 0, &small) == Result::InvalidArgument);

  struct Seen {
    u32 actor = ~0u;
    u32 count = ~0u;
    f32 first = 0.0f;
    f32 scale = 0.0f;
    u32 index = ~0u;
  } seen;
  GameServices services;
  services.user = &seen;
  services.actor_morph = [](void* user, u32 actor, const f32* w, u32 count) {
    Seen& s = *static_cast<Seen*>(user);
    s.actor = actor;
    s.count = count;
    s.first = count > 0 ? w[0] : 0.0f;
    return Result::Ok;
  };
  services.actor_scale = [](void* user, u32, f32 scale) {
    static_cast<Seen*>(user)->scale = scale;
    return Result::Ok;
  };
  services.actor_morph_info = [](void* user, u32, MorphInfo& io) {
    static_cast<Seen*>(user)->index = io.index;
    io.count = 2;
    io.name = io.index == 1 ? "bend" : "girth";
    io.name_length = io.index == 1 ? 4u : 5u;
    return Result::Ok;
  };
  services.actor_state = [](void*, u32 a, ActorState& out) {
    out.instance = a;
    out.pose_hash = 0x5678;
    out.tilt_rad = 0.125f;
    out.scale = 1.1f;
    out.morph_count = 2;
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(actor_morph(&context, 4, weights, 2) == Result::Ok);
  CHECK(seen.actor == 4);
  CHECK(seen.count == 2);
  CHECK(seen.first == 0.5f);
  CHECK(actor_scale(&context, 4, 1.1f) == Result::Ok);
  CHECK(seen.scale == 1.1f);
  // The module's `index` reaches the service; the answer comes back whole, `size` the module's.
  CHECK(actor_morph_info(&context, 4, 1, info) == Result::Ok);
  CHECK(seen.index == 1);
  CHECK(info.size == sizeof(MorphInfo));
  CHECK(info.count == 2);
  REQUIRE(info.name != nullptr);
  CHECK(std::string(info.name, info.name_length) == "bend");
  // A bigger struct (a later ABI's) gets ABI 9's fields and keeps its own size.
  struct Bigger {
    MorphInfo info;
    u64 later = 0x77;
  } bigger;
  bigger.info.size = sizeof(Bigger);
  CHECK(api->actor_morph_info(api->host, 4, &bigger.info) == Result::Ok);
  CHECK(bigger.info.size == sizeof(Bigger));
  CHECK(bigger.info.count == 2);
  CHECK(bigger.later == 0x77);

  // The state a module built against ABI 8 asks for: the 160 bytes it owns. The memory after them
  // (the struct's own ABI 9 fields, holding sentinels) is a neighbour's in a real module, and the
  // host fills the 160 and writes nothing past; `size` stays the module's. A module of ABI 9 gets
  // the shape too.
  ActorState older;
  older.size = k_actor_state_v8_size;
  older.scale = -9.0f;
  older.morph_count = 99;
  CHECK(api->actor_state(api->host, 4, &older) == Result::Ok);
  CHECK(older.size == k_actor_state_v8_size);
  CHECK(older.instance == 4);
  CHECK(older.pose_hash == 0x5678);
  CHECK(older.tilt_rad == 0.125f);
  CHECK(older.scale == -9.0f);
  CHECK(older.morph_count == 99);
  ActorState current;
  CHECK(actor_state(&context, 4, current) == Result::Ok);
  CHECK(current.size == sizeof(ActorState));
  CHECK(current.scale == 1.1f);
  CHECK(current.morph_count == 2);
}

TEST_CASE(
    "hotload: ABI 10's world queries forward, answer Unsupported without services or through a "
    "table that ends before them, and copy back only as far as the module's struct") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(ENGINE_HOTLOAD_HAS(api, cast_ray));
  CHECK(ENGINE_HOTLOAD_HAS(api, supports_near));
  HostApi v9 = *api;
  v9.size = static_cast<u32>(offsetof(HostApi, cast_ray));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v9, cast_ray));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v9, supports_near));
  CHECK(ENGINE_HOTLOAD_HAS(&v9, actor_morph_info));
  const f64 at[3] = {1.0, 2.0, 3.0};
  const f32 down[3] = {0.0f, -1.0f, 0.0f};
  CastHit hit;
  WaterSample water;
  Support out[4];
  SupportQuery query;
  ModuleContext old_host{&v9, nullptr};
  CHECK(cast_ray(&old_host, at, down, 10.0f, hit) == Result::Unsupported);
  CHECK(cast_sphere(&old_host, at, down, 10.0f, 0.5f, hit) == Result::Unsupported);
  CHECK(water_at(&old_host, 1.0, 3.0, water) == Result::Unsupported);
  CHECK(supports_near(&old_host, at, 4.0f, 0.0f, out, 4, query) == Result::Unsupported);
  // No services: Unsupported, after the host's own checks (null pointers, short structs).
  ModuleContext context{api, nullptr};
  CHECK(cast_ray(&context, at, down, 10.0f, hit) == Result::Unsupported);
  CHECK(water_at(&context, 1.0, 3.0, water) == Result::Unsupported);
  CHECK(supports_near(&context, at, 4.0f, 0.0f, out, 4, query) == Result::Unsupported);
  CHECK(api->cast_ray(api->host, nullptr, down, 10.0f, &hit) == Result::InvalidArgument);
  CastHit short_hit;
  short_hit.size = 16;
  CHECK(api->cast_ray(api->host, at, down, 10.0f, &short_hit) == Result::InvalidArgument);
  WaterSample short_water;
  short_water.size = 8;
  CHECK(api->water_at(api->host, 1.0, 3.0, &short_water) == Result::InvalidArgument);
  SupportQuery small_records;
  small_records.support_size = 16;
  small_records.capacity = 1;
  small_records.out = out;
  CHECK(api->supports_near(api->host, at, &small_records) == Result::InvalidArgument);
  SupportQuery no_out;
  no_out.capacity = 2;
  CHECK(api->supports_near(api->host, at, &no_out) == Result::InvalidArgument);

  struct Seen {
    u32 flags = 0;
    f32 radius = -1.0f;
    u32 capacity = 0;
  } seen;
  GameServices services;
  services.user = &seen;
  services.cast_ray = [](void* user, const f64*, const f32*, f32, CastHit& h) {
    static_cast<Seen*>(user)->flags = h.flags;
    h.what = static_cast<u32>(WorldHit::Ground);
    h.distance = 2.5f;
    h.covered = 1;
    return Result::Ok;
  };
  services.cast_sphere = [](void* user, const f64*, const f32*, f32, f32 radius, CastHit& h) {
    static_cast<Seen*>(user)->radius = radius;
    h.covered = 0;
    return Result::NotFound;
  };
  services.water_at = [](void*, f64, f64, WaterSample& w) {
    w.wet = 1;
    w.level = -0.45;
    w.depth = 1.25f;
    w.source = k_water_body;
    return Result::Ok;
  };
  services.supports_near = [](void* user, const f64*, SupportQuery& q) {
    static_cast<Seen*>(user)->capacity = q.capacity;
    for (u32 i = 0; i < q.capacity && i < 3; ++i) {
      q.out[i] = Support{};
      q.out[i].kind = k_support_limb;
      q.out[i].distance = static_cast<f32>(i);
    }
    q.count = q.capacity < 3 ? q.capacity : 3;
    q.found = 3;
    q.covered = 1;
    return Result::Ok;
  };
  host.set_game_services(services);
  hit.flags = k_cast_water;
  CHECK(cast_ray(&context, at, down, 10.0f, hit) == Result::Ok);
  CHECK(seen.flags == k_cast_water);  // the module's flags reach the service
  CHECK(hit.size == sizeof(CastHit));
  CHECK(hit.what == static_cast<u32>(WorldHit::Ground));
  CHECK(hit.distance == 2.5f);
  CHECK(hit.covered == 1u);
  // A miss copies back too: `covered` is the answer to whether the miss can be trusted.
  CHECK(cast_sphere(&context, at, down, 10.0f, 0.5f, hit) == Result::NotFound);
  CHECK(seen.radius == 0.5f);
  CHECK(hit.covered == 0u);
  CHECK(water_at(&context, 1.0, 3.0, water) == Result::Ok);
  CHECK(water.size == sizeof(WaterSample));
  CHECK(water.wet == 1u);
  CHECK(water.level == -0.45);
  CHECK(water.depth == 1.25f);
  // Straight into the module's array, as many as it holds.
  CHECK(supports_near(&context, at, 4.0f, 0.0f, out, 2, query) == Result::Ok);
  CHECK(seen.capacity == 2u);
  CHECK(query.count == 2u);
  CHECK(query.found == 3u);
  CHECK(query.covered == 1u);
  CHECK(out[1].kind == k_support_limb);
  CHECK(out[1].distance == 1.0f);
  // Records larger than ABI 10's (a later header's) arrive at the module's stride, each one's own
  // later field untouched.
  struct Wider {
    Support s;
    u64 later = 0x55;
  } wider[3];
  SupportQuery wide;
  wide.support_size = sizeof(Wider);
  wide.capacity = 3;
  wide.out = &wider[0].s;
  CHECK(api->supports_near(api->host, at, &wide) == Result::Ok);
  CHECK(wide.count == 3u);
  CHECK(wider[2].s.kind == k_support_limb);
  CHECK(wider[2].s.distance == 2.0f);
  CHECK(wider[1].later == 0x55u);
  CHECK(wider[2].later == 0x55u);
}

// ABI 12 (A45): `Support` grew by the limb's axis and the piece's name. A module built against 10
// or 11 passes 72-byte records and gets 72 bytes each, its `flags` (its `reserved`) 0 and nothing
// past its record touched; a module of 12 gets the whole record and the flags that say it is whole.
TEST_CASE("hotload: ABI 12's supports reach a module only as far as its records") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  GameServices services;
  services.supports_near = [](void*, const f64*, SupportQuery& q) {
    for (u32 i = 0; i < q.capacity && i < 2; ++i) {
      q.out[i] = Support{};
      q.out[i].kind = k_support_limb;
      q.out[i].part = 7 + i;
      q.out[i].along[0] = 1.0f;
      q.out[i].placement = 0x1234 + i;
      q.out[i].flags = k_support_has_along | k_support_has_placement;
    }
    q.count = q.capacity < 2 ? q.capacity : 2;
    q.found = 2;
    return Result::Ok;
  };
  host.set_game_services(services);
  const f64 at[3] = {1.0, 2.0, 3.0};
  ModuleContext context{api, nullptr};
  Support whole[2];
  SupportQuery query;
  CHECK(supports_near(&context, at, 4.0f, 0.0f, whole, 2, query) == Result::Ok);
  CHECK(query.count == 2u);
  CHECK(whole[1].part == 8u);
  CHECK(whole[1].along[0] == 1.0f);
  CHECK(whole[1].placement == 0x1235u);
  CHECK(whole[1].flags == (k_support_has_along | k_support_has_placement));
  // An ABI 11 module's records: 72 bytes each, back to back, and a guard word after the last.
  u8 old_records[2 * k_support_v10_size + 8];
  std::memset(old_records, 0xAB, sizeof old_records);
  SupportQuery old_query;
  old_query.support_size = k_support_v10_size;
  old_query.radius_m = 4.0f;
  old_query.capacity = 2;
  old_query.out = reinterpret_cast<Support*>(old_records);
  CHECK(api->supports_near(api->host, at, &old_query) == Result::Ok);
  CHECK(old_query.count == 2u);
  Support second;
  // Its first 72 bytes over a whole record's defaults, as a module of 11 would read them.
  std::memcpy(static_cast<void*>(&second), old_records + k_support_v10_size, k_support_v10_size);
  CHECK(second.kind == k_support_limb);
  CHECK(second.part == 8u);
  CHECK(second.flags == 0u);  // what was its `reserved`
  for (u32 b = 2 * k_support_v10_size; b < sizeof old_records; ++b)
    CHECK(old_records[b] == 0xABu);
  // Smaller than ABI 10's is refused, as it was.
  old_query.support_size = k_support_v10_size - 8;
  CHECK(api->supports_near(api->host, at, &old_query) == Result::InvalidArgument);
}

TEST_CASE(
    "hotload: ABI 13's wind entries forward, answer Unsupported without services or through the "
    "doors' table, and a WindState comes back up to the module's size") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(ENGINE_HOTLOAD_HAS(api, wind_gust));
  // The doors' 13 ends at door_toggle: a module's helpers do not call past it.
  HostApi doors = *api;
  doors.size = static_cast<u32>(offsetof(HostApi, door_toggle) + sizeof(void (*)()));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&doors, wind_state));
  ModuleContext old_host{&doors, nullptr};
  WindState wind;
  CHECK(wind_state(&old_host, wind) == Result::Unsupported);
  CHECK(wind_set(&old_host, 10.0) == Result::Unsupported);
  CHECK(wind_gust(&old_host, true) == Result::Unsupported);
  // No services: Unsupported, after the host's checks on the struct.
  ModuleContext context{api, nullptr};
  CHECK(wind_state(&context, wind) == Result::Unsupported);
  CHECK(wind_set(&context, 10.0) == Result::Unsupported);
  CHECK(api->wind_state(api->host, nullptr) == Result::InvalidArgument);
  WindState small;
  small.size = 16;
  CHECK(api->wind_state(api->host, &small) == Result::InvalidArgument);

  struct Seen {
    f64 mean = -1.0;
    f64 to = -2.0;
    u32 held = 7;
  } seen;
  GameServices services;
  services.user = &seen;
  services.wind_state = [](void*, WindState& out) {
    out.flags = k_wind_live | k_wind_gust_held;
    out.mean_m_s = 18.9;
    out.to_deg = 90.0;
    out.gust = 0.5;
    out.speed_m_s = 23.0;
    return Result::Ok;
  };
  services.wind_set = [](void* user, f64 mean, f64 to) {
    static_cast<Seen*>(user)->mean = mean;
    static_cast<Seen*>(user)->to = to;
    return Result::Ok;
  };
  services.wind_gust = [](void* user, u32 held) {
    static_cast<Seen*>(user)->held = held;
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(wind_set(&context, 12.5) == Result::Ok);
  CHECK(seen.mean == 12.5);
  CHECK(seen.to == -1.0);  // the helper's default keeps the direction
  CHECK(wind_gust(&context, true) == Result::Ok);
  CHECK(seen.held == 1u);
  REQUIRE(wind_state(&context, wind) == Result::Ok);
  CHECK(wind.size == sizeof(WindState));
  CHECK(wind.flags == (k_wind_live | k_wind_gust_held));
  CHECK(wind.speed_m_s == 23.0);
  // A later ABI's larger struct gets this one's fields and keeps its own size and tail.
  struct Bigger {
    WindState wind;
    u64 tail = 0xABABABABABABABABull;
  } bigger;
  bigger.wind.size = sizeof(Bigger);
  REQUIRE(api->wind_state(api->host, &bigger.wind) == Result::Ok);
  CHECK(bigger.wind.size == sizeof(Bigger));
  CHECK(bigger.wind.mean_m_s == 18.9);
  CHECK(bigger.tail == 0xABABABABABABABABull);
}

TEST_CASE(
    "hotload: ABI 11's actor animation entries forward, answer Unsupported without services or "
    "through a table that ends before them, and a ClipInfo comes back up to the module's size") {
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_lod_bias));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_clip_info));
  CHECK(ENGINE_HOTLOAD_HAS(api, actor_seek));
  // A table as an ABI 10 host built it ends before the three: the helpers do not call them.
  HostApi v10 = *api;
  v10.size = static_cast<u32>(offsetof(HostApi, supports_near) + sizeof(void (*)()));
  CHECK(ENGINE_HOTLOAD_HAS(&v10, supports_near));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v10, actor_lod_bias));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v10, actor_seek));
  ModuleContext old_host{&v10, nullptr};
  ClipInfo info;
  CHECK(actor_lod_bias(&old_host, 0, 2.0f) == Result::Unsupported);
  CHECK(actor_clip_info(&old_host, 0, 0, info) == Result::Unsupported);
  CHECK(actor_seek(&old_host, 0, 0.5f) == Result::Unsupported);

  // No game services: all three answer Unsupported, after the host's own checks on a ClipInfo.
  ModuleContext context{api, nullptr};
  CHECK(actor_lod_bias(&context, 0, 2.0f) == Result::Unsupported);
  CHECK(actor_clip_info(&context, 0, 0, info) == Result::Unsupported);
  CHECK(actor_seek(&context, 0, 0.5f) == Result::Unsupported);
  CHECK(api->actor_clip_info(api->host, 0, nullptr) == Result::InvalidArgument);
  ClipInfo small;
  small.size = 24;
  CHECK(api->actor_clip_info(api->host, 0, &small) == Result::InvalidArgument);

  struct Seen {
    u32 actor = ~0u;
    f32 bias = -1.0f;
    u32 index = ~0u;
    f32 seek = -1.0f;
  } seen;
  GameServices services;
  services.user = &seen;
  services.actor_lod_bias = [](void* user, u32 actor, f32 bias) {
    Seen& s = *static_cast<Seen*>(user);
    s.actor = actor;
    s.bias = bias;
    return Result::Ok;
  };
  services.actor_clip_info = [](void* user, u32, ClipInfo& io) {
    static_cast<Seen*>(user)->index = io.index;
    io.count = 3;
    io.duration_s = 1.25f;
    io.name = "bar/bend";
    io.name_length = 8;
    return Result::Ok;
  };
  services.actor_seek = [](void* user, u32, f32 seconds) {
    static_cast<Seen*>(user)->seek = seconds;
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(actor_lod_bias(&context, 4, 2.5f) == Result::Ok);
  CHECK(seen.actor == 4);
  CHECK(seen.bias == 2.5f);
  CHECK(actor_seek(&context, 4, 0.75f) == Result::Ok);
  CHECK(seen.seek == 0.75f);
  // The module's `index` reaches the service; the answer comes back whole, `size` the module's.
  CHECK(actor_clip_info(&context, 4, 2, info) == Result::Ok);
  CHECK(seen.index == 2);
  CHECK(info.size == sizeof(ClipInfo));
  CHECK(info.count == 3);
  CHECK(info.duration_s == 1.25f);
  REQUIRE(info.name != nullptr);
  CHECK(std::string(info.name, info.name_length) == "bar/bend");
  // A bigger struct (a later ABI's) gets ABI 11's fields and keeps its own size.
  struct Bigger {
    ClipInfo info;
    u64 later = 0x77;
  } bigger;
  bigger.info.size = sizeof(Bigger);
  CHECK(api->actor_clip_info(api->host, 4, &bigger.info) == Result::Ok);
  CHECK(bigger.info.size == sizeof(Bigger));
  CHECK(bigger.info.count == 3);
  CHECK(bigger.later == 0x77);
}

TEST_CASE("hotload: ABI 4's entries forward to the game services, and answer Unsupported without") {
  // No module: the table the host hands every module, called as one would call it.
  ModuleHost host;
  const HostApi* api = host.context()->api;
  CHECK(api->abi_version == k_abi_version);
  CHECK(api->size == sizeof(HostApi));
  CHECK(ENGINE_HOTLOAD_HAS(api, hud_element));
  CHECK(ENGINE_HOTLOAD_HAS(api, request_graphics));
  // A table as an ABI 3 host built it ends before the new entries: the helpers do not call them.
  HostApi v3 = *api;
  v3.size = static_cast<u32>(offsetof(HostApi, hud_element));
  CHECK_FALSE(ENGINE_HOTLOAD_HAS(&v3, hud_element));
  CHECK(ENGINE_HOTLOAD_HAS(&v3, sound_stop));
  ModuleContext old_host{&v3, nullptr};
  HudElement prompt;
  prompt.id = 1;
  prompt.text = "[E] Pick up";
  CHECK(hud_element(&old_host, prompt) == Result::Unsupported);
  CHECK(hud_remove(&old_host, 1) == Result::Unsupported);

  ModuleContext context{api, nullptr};
  CHECK(hud_element(&context, prompt) == Result::Unsupported);  // no game services
  GraphicsState state;
  CHECK(graphics_state(&context, state) == Result::Unsupported);
  // A struct smaller than ABI 4's is refused before anything is forwarded.
  HudElement small = prompt;
  small.size = 16;
  CHECK(api->hud_element(api->host, &small) == Result::InvalidArgument);
  CHECK(api->hud_element(api->host, nullptr) == Result::InvalidArgument);

  struct Seen {
    u32 id = 0;
    u64 length = 0;
    u32 removed = 0;
  } seen;
  GameServices services;
  services.user = &seen;
  services.hud_element = [](void* user, const HudElement& e) {
    static_cast<Seen*>(user)->id = e.id;
    static_cast<Seen*>(user)->length = e.text_length;
    return Result::Ok;
  };
  services.hud_remove = [](void* user, u32 id) {
    static_cast<Seen*>(user)->removed = id;
    return Result::Ok;
  };
  services.graphics_state = [](void*, GraphicsState& out) {
    out.width = 1920;
    out.raster[0] = 'm';
    return Result::Ok;
  };
  host.set_game_services(services);
  CHECK(hud_element(&context, prompt) == Result::Ok);
  CHECK(seen.id == 1);
  CHECK(seen.length == 11);  // the helper measured the C string
  CHECK(hud_remove(&context, 1) == Result::Ok);
  CHECK(seen.removed == 1);
  CHECK(graphics_state(&context, state) == Result::Ok);
  CHECK(state.width == 1920);
  CHECK(state.size == sizeof(GraphicsState));
  CHECK(request_graphics(&context, GraphicsRequest{}) == Result::Unsupported);  // not forwarded
}

TEST_CASE("hotload: ABI 14's white forwards, and an older module's structs are neither overrun") {
  // R400: the graphics state and the request grew at their end. No module: the table called as one
  // built against 14 calls it, and then with the sizes one built against 4 to 13 passes.
  ModuleHost host;
  ModuleContext context{host.context()->api, nullptr};
  const HostApi* api = host.context()->api;
  struct Seen {
    GraphicsRequest request;
    u32 calls = 0;
  } seen;
  GameServices services;
  services.user = &seen;
  services.graphics_state = [](void*, GraphicsState& out) {
    out.width = 1920;
    std::memcpy(out.reasons[3], "last", 5);
    std::memcpy(out.white, "d55", 4);
    out.white_degree = 0.5f;
    out.white_movable = 1;
    return Result::Ok;
  };
  services.request_graphics = [](void* user, const GraphicsRequest& r) {
    static_cast<Seen*>(user)->request = r;
    ++static_cast<Seen*>(user)->calls;
    return Result::Ok;
  };
  host.set_game_services(services);

  GraphicsState state;
  CHECK(graphics_state(&context, state) == Result::Ok);
  CHECK(std::string_view(state.white) == "d55");
  CHECK(state.white_degree == 0.5f);
  CHECK(state.white_movable == 1);
  GraphicsRequest ask;
  std::memcpy(ask.white, "a", 2);
  ask.white_degree = 0.25f;
  CHECK(request_graphics(&context, ask) == Result::Ok);
  CHECK(std::string_view(seen.request.white) == "a");
  CHECK(seen.request.white_degree == 0.25f);

  // The older state: its own 528 bytes written, and what lies behind them in its module left alone.
  GraphicsState older;
  older.size = k_graphics_state_v4_size;
  std::memset(older.white, 0x5A, sizeof(older.white));
  older.white_degree = 7.0f;
  older.white_movable = 9;
  CHECK(api->graphics_state(api->host, &older) == Result::Ok);
  CHECK(older.size == k_graphics_state_v4_size);
  CHECK(older.width == 1920);
  CHECK(std::string_view(older.reasons[3]) == "last");  // the last bytes it has
  for (const char c : older.white)
    CHECK(c == 0x5A);
  CHECK(older.white_degree == 7.0f);
  CHECK(older.white_movable == 9);

  // The older request: what lies behind it is not read, and it asks for no white.
  GraphicsRequest old_ask = ask;
  old_ask.size = k_graphics_request_v4_size;
  std::memcpy(old_ask.display, "sdr", 4);
  CHECK(api->request_graphics(api->host, &old_ask) == Result::Ok);
  CHECK(seen.request.size == k_graphics_request_v4_size);
  CHECK(std::string_view(seen.request.display) == "sdr");
  CHECK(seen.request.white[0] == '\0');
  CHECK(seen.request.white_degree == 1.0f);

  // Smaller than ABI 4's: refused before anything is forwarded.
  older.size = k_graphics_state_v4_size - 4;
  CHECK(api->graphics_state(api->host, &older) == Result::InvalidArgument);
  old_ask.size = k_graphics_request_v4_size - 4;
  CHECK(api->request_graphics(api->host, &old_ask) == Result::InvalidArgument);
  CHECK(seen.calls == 2);
}

// R496: the same two structs grown once more. Fails with either copied whole, with a field of 15
// read past a 14 module's request, and with 14's own fields lost on the way.
TEST_CASE("hotload: ABI 15's accumulation forwards, and a module of 14's structs is not overrun") {
  ModuleHost host;
  ModuleContext context{host.context()->api, nullptr};
  const HostApi* api = host.context()->api;
  CHECK(api->abi_version == k_abi_version);
  CHECK(api->size == sizeof(HostApi));  // the table did not grow
  struct Seen {
    GraphicsRequest request;
    u32 calls = 0;
  } seen;
  GameServices services;
  services.user = &seen;
  services.graphics_state = [](void*, GraphicsState& out) {
    std::memcpy(out.white, "d55", 4);
    out.white_movable = 1;
    std::memcpy(out.accumulation, "on", 3);
    out.accumulation_movable = 1;
    std::memcpy(out.accumulation_reason, "no memory", 10);
    return Result::Ok;
  };
  services.request_graphics = [](void* user, const GraphicsRequest& r) {
    static_cast<Seen*>(user)->request = r;
    ++static_cast<Seen*>(user)->calls;
    return Result::Ok;
  };
  host.set_game_services(services);

  GraphicsState state;
  CHECK(graphics_state(&context, state) == Result::Ok);
  CHECK(state.size == sizeof(GraphicsState));
  CHECK(std::string_view(state.accumulation) == "on");
  CHECK(state.accumulation_movable == 1);
  CHECK(std::string_view(state.accumulation_reason) == "no memory");
  GraphicsRequest ask;
  CHECK(ask.accumulation[0] == '\0');  // a request that names nothing asks nothing
  std::memcpy(ask.white, "a", 2);
  std::memcpy(ask.accumulation, "off", 4);
  CHECK(request_graphics(&context, ask) == Result::Ok);
  CHECK(std::string_view(seen.request.accumulation) == "off");
  CHECK(std::string_view(seen.request.white) == "a");

  // 14's state: its own 560 bytes written, its white among them, and nothing behind them.
  GraphicsState older;
  older.size = k_graphics_state_v14_size;
  std::memset(older.accumulation, 0x5A, sizeof(older.accumulation));
  older.accumulation_movable = 9;
  std::memset(older.accumulation_reason, 0x5A, sizeof(older.accumulation_reason));
  CHECK(api->graphics_state(api->host, &older) == Result::Ok);
  CHECK(older.size == k_graphics_state_v14_size);
  CHECK(std::string_view(older.white) == "d55");
  CHECK(older.white_movable == 1);  // the last bytes it has
  for (const char c : older.accumulation)
    CHECK(c == 0x5A);
  CHECK(older.accumulation_movable == 9);
  for (const char c : older.accumulation_reason)
    CHECK(c == 0x5A);

  // 14's request: what lies behind it is not read, so it leaves the accumulation alone.
  GraphicsRequest old_ask = ask;
  old_ask.size = k_graphics_request_v14_size;
  CHECK(api->request_graphics(api->host, &old_ask) == Result::Ok);
  CHECK(seen.request.size == k_graphics_request_v14_size);
  CHECK(std::string_view(seen.request.white) == "a");
  CHECK(seen.request.accumulation[0] == '\0');
  CHECK(seen.calls == 2);
}

TEST_CASE(
    "hotload: a rebuilt module is swapped in with its state carried, a field added and one "
    "removed") {
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-swap");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  Counter counter(dir);
  REQUIRE(counter.load(live) == Status::Ok);
  const std::string first_copy = counter.host.loaded_copy_path();
  for (int i = 0; i < 3; ++i)
    counter.call_bump();
  hotload_test::Character npc;
  npc.health = 21.0f;
  const View view = counter.host.bind(npc);

  // The build writes the watched file in place; the host is running a copy.
  place(dir, HOTLOAD_MODULE_COUNTER_V2, "live", 10);
  REQUIRE(counter.host.poll_changes() == 1);
  INFO(counter.host.last_error());
  CHECK(counter.host.generation() == 2);
  CHECK(counter.call_build() == 2.0);
  // count (3) carried, scale widened from f32 to f64, bonus added at its default (5).
  CHECK(counter.call_get() == 8.0);
  CHECK(counter.call_read_health(view) == 42.0);  // the new code, through the same view
  const ReloadReport& report = counter.host.last_report();
  CHECK(listed(report.added, "bonus"));
  CHECK(listed(report.removed, "label"));
  CHECK(listed(report.converted, "scale"));
  CHECK(report.state_bytes > 0);
  CHECK_FALSE(std::filesystem::exists(first_copy));  // the old build is unloaded and its copy gone

  // And back: bonus dropped, label back at its default, the count still carried.
  counter.call_bump();
  place(dir, HOTLOAD_MODULE_COUNTER_V1, "live", 20);
  REQUIRE(counter.host.poll_changes() == 1);
  CHECK(counter.call_build() == 1.0);
  CHECK(counter.call_get() == 4.0);
  CHECK(listed(counter.host.last_report().removed, "bonus"));
  CHECK(listed(counter.host.last_report().added, "label"));
}

TEST_CASE(
    "hotload: an incompatible state change is refused, naming the field, and the old build runs "
    "on") {
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-retyped");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  Counter counter(dir);
  REQUIRE(counter.load(live) == Status::Ok);
  counter.call_bump();
  counter.call_bump();

  place(dir, HOTLOAD_MODULE_COUNTER_RETYPED, "live", 10);
  CHECK(counter.host.poll_changes() == 0);
  const std::string error = counter.host.last_error();
  MESSAGE("refused: " << error);
  CHECK(contains(error, "StateIncompatible"));
  CHECK(contains(error, "'count'"));
  CHECK(counter.host.generation() == 1);
  CHECK(counter.call_build() == 1.0);
  counter.call_bump();
  CHECK(counter.call_get() == 3.0);
  // A refused build is not retried until the file changes again.
  CHECK(counter.host.poll_changes() == 0);
  CHECK(counter.host.stats().failed_loads == 1);
}

TEST_CASE("hotload: builds the host must refuse, first and as a reload") {
  if (in_bundle()) return;
  struct Case {
    const char* name;
    const char* path;
    Status first;   // loading it alone
    Status reload;  // loading it over a running counter
    const char* says;
  };
  const Case cases[] = {
      {"no entry point", HOTLOAD_MODULE_REFUSAL_NO_ENTRY, Status::NoEntryPoint,
       Status::NoEntryPoint, "engine_hotload_describe"},
      {"describe fails", HOTLOAD_MODULE_REFUSAL_DESCRIBE, Status::DescribeFailed,
       Status::DescribeFailed, "refuses on purpose"},
      {"another ABI", HOTLOAD_MODULE_REFUSAL_ABI, Status::AbiMismatch, Status::AbiMismatch,
       "rebuild the module"},
      {"paths that do not resolve", HOTLOAD_MODULE_REFUSAL_PATHS, Status::LoadHookFailed,
       Status::LoadHookFailed, "'helth'"},
      {"drops a held function", HOTLOAD_MODULE_REFUSAL_DROPS, Status::Ok, Status::MissingFunction,
       "'get'"},
  };
  for (const Case& c : cases) {
    SUBCASE(c.name) {
      engine::test::TempDir dir("hotload-refusal");
      {
        ModuleHost alone(HostConfig{.shadow_directory = dir.file("shadow-alone")});
        CHECK(alone.load(place(dir, c.path, "alone")) == c.first);
        if (c.first != Status::Ok) {
          CHECK_FALSE(alone.loaded());
          CHECK(contains(alone.last_error(), c.says));
        }
      }
      const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
      Counter counter(dir);
      REQUIRE(counter.load(live) == Status::Ok);
      counter.call_bump();
      place(dir, c.path, "live", 10);
      CHECK(counter.host.reload() == c.reload);
      MESSAGE(std::string(c.name) << ": " << counter.host.last_error());
      CHECK(contains(counter.host.last_error(), c.says));
      CHECK(counter.host.generation() == 1);
      CHECK(counter.call_get() == 1.0);
    }
  }
  SUBCASE("every unresolved path is listed at once") {
    engine::test::TempDir dir("hotload-paths");
    ModuleHost host(HostConfig{.shadow_directory = dir.file("shadow")});
    CHECK(host.load(place(dir, HOTLOAD_MODULE_REFUSAL_PATHS, "paths")) == Status::LoadHookFailed);
    CHECK(contains(host.last_error(), "has no field 'helth'"));
    CHECK(contains(host.last_error(), "has no field 'strenght'"));
    CHECK(contains(host.last_error(), "is not an enum"));
  }
  SUBCASE("a file that is not a library") {
    engine::test::TempDir dir("hotload-garbage");
    write_text(dir.file("garbage.bin"), "this is not a shared library");
    ModuleHost host(HostConfig{.shadow_directory = dir.file("shadow")});
    CHECK(host.load(dir.file("garbage.bin")) == Status::LoadFailed);
    MESSAGE("not a library: " << host.last_error());
  }
}

TEST_CASE("hotload: unloading leaves no handle open") {
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-unload");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  std::string copy;
  {
    ModuleHost host(HostConfig{.shadow_directory = dir.file("shadow")});
    REQUIRE(host.load(live) == Status::Ok);
    copy = host.loaded_copy_path();
    CHECK(std::filesystem::exists(copy));
    // The watched file is not held while the module runs: the build can replace it.
    std::error_code ec;
    std::filesystem::remove(live, ec);
    CHECK_FALSE(ec);
    host.unload();
    CHECK_FALSE(host.loaded());
    CHECK_FALSE(std::filesystem::exists(copy));
  }
#if defined(__linux__) && defined(HOTLOAD_DLCLOSE_IS_NOOP)
  // Tracy's client defines dlclose as a no-op on Linux (TracyOverride.cpp), so that it can still
  // symbolize addresses in a library that was closed: in a build with ENGINE_TRACY every unloaded
  // build stays mapped, by the profiler's design (docs/subsystems/hotload.md).
  MESSAGE("ENGINE_TRACY: dlclose is Tracy's no-op here; the unloaded build stays mapped");
#elif defined(__linux__)
  // A dlclose that does not unload (a GNU-unique symbol pins a library) would leave the module's
  // code mapped and glibc still holding it. Only an executable mapping counts: a profiler's
  // symbolizer (Tracy's libbacktrace, in the release presets) may keep a read-only view of every
  // image it has seen, which is not the module staying loaded.
  std::ifstream maps("/proc/self/maps");
  std::string line;
  bool code_mapped = false;
  while (std::getline(maps, line)) {
    if (line.find(copy) == std::string::npos) continue;
    MESSAGE("still mapped after unload: " << line);
    const usize space = line.find(' ');
    if (space != std::string::npos && line.size() > space + 3 && line[space + 3] == 'x')
      code_mapped = true;
  }
  CHECK_FALSE(code_mapped);
  // RTLD_NOLOAD finds a loaded object by name before touching the (deleted) file.
  void* still = dlopen(copy.c_str(), RTLD_NOW | RTLD_NOLOAD);
  CHECK(still == nullptr);
  if (still != nullptr) dlclose(still);
#endif
}

TEST_CASE("hotload: after unload no held function is handed out, and a reload hands them back") {
  // Roadmap F35: `unload()` kept the export table and `find_function` searched it before asking
  // whether anything was loaded, so a name held before the unload came back `Ok`, with a pointer
  // into the closed library.
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-unload-held");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  Counter counter(dir);
  REQUIRE(counter.load(live) == Status::Ok);
  counter.call_bump();
  CHECK(counter.call_get() == 1.0);

  counter.host.unload();
  REQUIRE_FALSE(counter.host.loaded());
  FunctionId again;
  CHECK(counter.host.find<NumberFn>("get", again) == Status::NotLoaded);
  CHECK_FALSE(again.valid());
  CHECK(counter.host.find<NumberFn>("no_such_function", again) == Status::NotLoaded);
  // Compared outside the macro: a function pointer is not something every doctest prints.
  const bool get_cleared = counter.host.function<NumberFn>(counter.get) == nullptr;
  const bool bump_cleared = counter.host.function<VoidFn>(counter.bump) == nullptr;
  CHECK(get_cleared);
  CHECK(bump_cleared);

  // The names are kept: a reload of the watched file re-resolves the ids handed out before, and
  // the state starts at its defaults, since the unload destroyed the old one.
  REQUIRE_MESSAGE(counter.host.reload() == Status::Ok, counter.host.last_error());
  const bool get_back = counter.host.function<NumberFn>(counter.get) != nullptr;
  REQUIRE(get_back);
  CHECK(counter.call_get() == 0.0);
  counter.call_bump();
  CHECK(counter.call_get() == 1.0);
  REQUIRE(counter.host.find<NumberFn>("get", again) == Status::Ok);
  CHECK(again.index == counter.get.index);
}

TEST_CASE("hotload: views read through the host's descriptors, and go stale") {
  if (in_bundle()) return;
  ModuleHost host;
  hotload_test::Character a;
  a.name = "Ada";
  a.health = 12.5f;
  a.faction = hotload_test::Faction::Drifters;
  a.position = Vec3{1.0f, -2.0f, 3.0f};
  a.attributes.strength = 17;
  a.inventory.push_back(Id128{1, 2});
  hotload_test::Character b;
  b.health = 99.0f;
  hotload_test::Ten ten;

  FieldRef health, strength, faction, name, position, inventory, home, bad;
  const char* type = "engine.hotload_test.Character";
  REQUIRE(host.resolve(type, "health", health) == Result::Ok);
  REQUIRE(host.resolve(type, "attributes.strength", strength) == Result::Ok);
  REQUIRE(host.resolve(type, "faction", faction) == Result::Ok);
  REQUIRE(host.resolve(type, "name", name) == Result::Ok);
  REQUIRE(host.resolve(type, "position", position) == Result::Ok);
  REQUIRE(host.resolve(type, "inventory", inventory) == Result::Ok);
  REQUIRE(host.resolve(type, "home", home) == Result::Ok);
  CHECK(host.resolve(type, "position.x", bad) == Result::NotFound);  // a vec3 is not a struct
  CHECK(host.resolve(type, "helth", bad) == Result::NotFound);
  CHECK(host.resolve("engine.hotload_test.Nobody", "health", bad) == Result::NotFound);
  FieldRef again;
  REQUIRE(host.resolve(type, "health", again) == Result::Ok);
  CHECK(again.index == health.index);  // one entry per path, however often it is resolved
  // A module built before a rename names the type, or a field, by its former name (`@alias`;
  // roadmap D43): it resolves to the same entry the current names do, as every other reader of a
  // name answers through `Registry::resolve` and `find_field_alias`.
  FieldRef former;
  REQUIRE(host.resolve("engine.hotload_test.Person", "health", former) == Result::Ok);
  CHECK(former.index == health.index);
  REQUIRE(host.resolve(type, "attributes.might", former) == Result::Ok);
  CHECK(former.index == strength.index);
  REQUIRE(host.resolve("engine.hotload_test.Person", "attributes.might", former) == Result::Ok);
  CHECK(former.index == strength.index);
  CHECK(host.resolve("engine.hotload_test.Person", "helth", bad) == Result::NotFound);

  View view = host.bind(a);
  Value v;
  REQUIRE(host.read(view, health, v) == Result::Ok);
  CHECK(v.kind == ValueKind::Float);
  CHECK(v.f == 12.5);
  REQUIRE(host.read(view, strength, v) == Result::Ok);
  CHECK(v.kind == ValueKind::Int);
  CHECK(v.i == 17);
  REQUIRE(host.read(view, faction, v) == Result::Ok);
  CHECK(v.kind == ValueKind::Enum);
  CHECK(v.i == 2);
  CHECK(std::string(v.str.data, v.str.length) == "Drifters");
  REQUIRE(host.read(view, name, v) == Result::Ok);
  CHECK(std::string(v.str.data, v.str.length) == "Ada");
  REQUIRE(host.read(view, position, v) == Result::Ok);
  CHECK(v.count == 3);
  CHECK(v.v[1] == -2.0f);
  REQUIRE(host.read(view, inventory, v) == Result::Ok);
  CHECK(v.kind == ValueKind::Array);
  CHECK(v.count == 1);
  REQUIRE(host.read(view, home, v) == Result::Ok);
  CHECK(v.kind == ValueKind::Nil);

  // The wrong type, a rebind and an unbind are refusals, never memory.
  const View ten_view = host.bind(ten);
  CHECK(host.read(ten_view, health, v) == Result::WrongType);
  const View before = view;
  host.rebind(view, &b);
  CHECK(host.read(before, health, v) == Result::StaleView);
  REQUIRE(host.read(view, health, v) == Result::Ok);
  CHECK(v.f == 99.0);
  host.unbind(view);
  CHECK(host.read(view, health, v) == Result::StaleView);
  CHECK(v.kind == ValueKind::Nil);
  CHECK(host.stats().refused_reads == 3);
}

TEST_CASE("hotload: a read into a null value is refused and counted, never written through") {
  // Roadmap F35: `HostApi::read` and `read_element` wrote their answer through `out` without
  // looking at it, where every other entry refuses a null pointer.
  ModuleHost host;
  const HostApi* api = host.context()->api;
  hotload_test::Character npc;
  npc.health = 3.0f;
  npc.inventory.push_back(Id128{1, 2});
  FieldRef health, inventory;
  const char* type = "engine.hotload_test.Character";
  REQUIRE(host.resolve(type, "health", health) == Result::Ok);
  REQUIRE(host.resolve(type, "inventory", inventory) == Result::Ok);
  const View view = host.bind(npc);

  CHECK(api->read(api->host, view, health, nullptr) == Result::InvalidArgument);
  CHECK(api->read_element(api->host, view, inventory, 0, nullptr) == Result::InvalidArgument);
  CHECK(host.stats().refused_reads == 2);

  // The same reads with somewhere to put the answer still answer, and are not counted.
  Value v;
  REQUIRE(api->read(api->host, view, health, &v) == Result::Ok);
  CHECK(v.f == 3.0);
  REQUIRE(api->read_element(api->host, view, inventory, 0, &v) == Result::Ok);
  CHECK(v.kind == ValueKind::Id128);
  CHECK(host.stats().refused_reads == 2);
}

TEST_CASE("hotload: a module's state holds fixed-layout values only, and migrates field by field") {
  std::string error;
  CHECK(check_state_type(schema::type_of<hotload_test::Ten>(), error));
  CHECK_FALSE(check_state_type(schema::type_of<hotload_test::Character>(), error));
  MESSAGE("Character as module state: " << error);
  CHECK(contains(error, "'name'"));

  hotload_test::Ten from;
  from.a = 11.0f;
  from.j = 200;
  hotload_test::Ten to;
  ReloadReport report;
  REQUIRE(migrate_state(schema::type_of<hotload_test::Ten>(), &from,
                        schema::type_of<hotload_test::Ten>(), &to, report, error));
  CHECK(to.a == 11.0f);
  CHECK(to.j == 200);
  CHECK(report.added.empty());
  CHECK(report.removed.empty());
  // Two different types are not one state across builds.
  hotload_test::Attributes other;
  CHECK_FALSE(migrate_state(schema::type_of<hotload_test::Ten>(), &from,
                            schema::type_of<hotload_test::Attributes>(), &other, report, error));
}

TEST_CASE("hotload: a struct inside a fixed array migrates by the top level's rules") {
  // Roadmap F35: `migrate_state` called two structs inside a fixed array the same without reading
  // a field, so `Slot{hp}` renamed `Slot{health}` lost the value with an empty report and an f32
  // become i32 was carried where the top level refuses it. Each case's report is worked by hand
  // from the two descriptors (DRAFT of batch 92).
  std::string error;
  ReloadReport report;

  SUBCASE("the same layout, described twice, carries every value and reports nothing") {
    const SlotsDesc<SlotHp, 2> old_desc;
    const SlotsDesc<SlotHp, 2> new_desc;
    SlotsState<SlotHp, 2> from;
    from.slots[0].hp = 3.0f;
    from.slots[1].hp = 4.0f;
    SlotsState<SlotHp, 2> to;
    REQUIRE_MESSAGE(migrate_state(old_desc.state, &from, new_desc.state, &to, report, error),
                    error);
    CHECK(to.slots[0].hp == 3.0f);
    CHECK(to.slots[1].hp == 4.0f);
    CHECK(report.added.empty());
    CHECK(report.removed.empty());
    CHECK(report.converted.empty());
  }

  SUBCASE("a field renamed inside the element is a drop and an addition, reported") {
    const SlotsDesc<SlotHp, 2> old_desc;
    const SlotsDesc<SlotHealth, 2> new_desc;
    SlotsState<SlotHp, 2> from;
    from.slots[0].hp = 3.0f;
    from.slots[1].hp = 4.0f;
    SlotsState<SlotHealth, 2> to;
    REQUIRE_MESSAGE(migrate_state(old_desc.state, &from, new_desc.state, &to, report, error),
                    error);
    REQUIRE(report.added.size() == 1);
    CHECK(report.added[0] == "slots[].health");
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed[0] == "slots[].hp");
    CHECK(report.converted.empty());
    // The value is lost, as a renamed field at the top level loses it: the new field's default.
    CHECK(to.slots[0].health == 5.0f);
    CHECK(to.slots[1].health == 5.0f);
  }

  SUBCASE("a field retyped f32 to i32 inside the element is refused, naming it") {
    const SlotsDesc<SlotHp, 2> old_desc;
    const SlotsDesc<SlotHpI32, 2> new_desc;
    SlotsState<SlotHp, 2> from;
    from.slots[0].hp = 3.0f;
    SlotsState<SlotHpI32, 2> to;
    CHECK_FALSE(migrate_state(old_desc.state, &from, new_desc.state, &to, report, error));
    MESSAGE("refused: " << error);
    CHECK(contains(error, "'slots[].hp' was f32 and is now i32"));
  }

  SUBCASE("a field widened f32 to f64 inside the element converts, reported") {
    const SlotsDesc<SlotHp, 2> old_desc;
    const SlotsDesc<SlotHpF64, 2> new_desc;
    SlotsState<SlotHp, 2> from;
    from.slots[0].hp = 3.0f;
    from.slots[1].hp = 4.0f;
    SlotsState<SlotHpF64, 2> to;
    REQUIRE_MESSAGE(migrate_state(old_desc.state, &from, new_desc.state, &to, report, error),
                    error);
    REQUIRE(report.converted.size() == 1);
    CHECK(report.converted[0] == "slots[].hp");
    CHECK(report.added.empty());
    CHECK(report.removed.empty());
    CHECK(to.slots[0].hp == 3.0);
    CHECK(to.slots[1].hp == 4.0);
  }

  SUBCASE("a fixed array whose length changed is refused, naming the array") {
    const SlotsDesc<SlotHp, 2> old_desc;
    const SlotsDesc<SlotHp, 3> new_desc;
    SlotsState<SlotHp, 2> from;
    SlotsState<SlotHp, 3> to;
    CHECK_FALSE(migrate_state(old_desc.state, &from, new_desc.state, &to, report, error));
    MESSAGE("refused: " << error);
    CHECK(contains(error,
                   "'slots' was struct engine.hotload_test.Slot[2] and is now struct "
                   "engine.hotload_test.Slot[3]"));
  }

  SUBCASE("a struct inside a struct inside a fixed array: renamed, and retyped") {
    const SquadsDesc<SlotHp> old_desc;
    SquadsState<SlotHp> from;
    from.squads[0].id = 7;
    from.squads[0].stats.hp = 3.0f;
    from.squads[1].id = 9;
    from.squads[1].stats.hp = 4.0f;

    const SquadsDesc<SlotHealth> renamed;
    SquadsState<SlotHealth> to;
    REQUIRE_MESSAGE(migrate_state(old_desc.state, &from, renamed.state, &to, report, error), error);
    REQUIRE(report.added.size() == 1);
    CHECK(report.added[0] == "squads[].stats.health");
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed[0] == "squads[].stats.hp");
    CHECK(report.converted.empty());
    CHECK(to.squads[0].id == 7u);
    CHECK(to.squads[1].id == 9u);
    CHECK(to.squads[0].stats.health == 5.0f);

    const SquadsDesc<SlotHpI32> retyped;
    SquadsState<SlotHpI32> to_retyped;
    CHECK_FALSE(migrate_state(old_desc.state, &from, retyped.state, &to_retyped, report, error));
    MESSAGE("refused: " << error);
    CHECK(contains(error, "'squads[].stats.hp' was f32 and is now i32"));
  }
}

TEST_CASE("hotload: a build compiled from source onto the watched file is swapped in") {
  if (in_bundle()) return;
  engine::test::TempDir dir("hotload-rebuild");
  const std::string live = place(dir, HOTLOAD_MODULE_COUNTER_V1, "live");
  Counter counter(dir);
  REQUIRE(counter.load(live) == Status::Ok);
  for (int i = 0; i < 4; ++i)
    counter.call_bump();

  // A third build, written here and compiled with the configured compiler: the state gains a
  // field, `get` changes, and the output is the file the host watches.
  const std::string src = dir.file("src");
  std::filesystem::create_directories(src);
  write_text(src + "/counter.schema", R"(namespace engine.hotload_counter
struct CounterState @version(3) {
  count: u32 = 0
  scale: f32 = 1
  label: u16 = 7
  extra: f32 = 0.5
}
)");
  write_text(src + "/counter.cpp", R"(#include <foundation/hotload/module_state.h>
#include <schemas/counter.h>
using namespace engine;
using namespace engine::hotload;
using State = hotload_counter::CounterState;
namespace {
void bump(ModuleContext* c) { state<State>(c).count += 10; }
f64 get(ModuleContext* c, f64 x) {
  const State& s = state<State>(c);
  return static_cast<f64>(s.count) * static_cast<f64>(s.scale) + static_cast<f64>(s.extra) + 1000.0 + x;
}
f64 build(ModuleContext*, f64) { return 3.0; }
f64 read_health(ModuleContext*, View) { return 0.0; }
}  // namespace
ENGINE_HOTLOAD_DESCRIBE(api, out) {
  (void)api;
  static const Export exports[] = {
      export_function<VoidFn>("bump", &bump),
      export_function<NumberFn>("get", &get),
      export_function<NumberFn>("build", &build),
      export_function<ViewNumberFn>("read_health", &read_health),
  };
  out->abi_version = k_abi_version;
  out->desc_size = static_cast<u32>(sizeof(ModuleDesc));
  out->name = "counter";
  out->exports = exports;
  out->export_count = 4;
  describe_state<State>(out);
  return 0;
}
)");
  std::string output;
  const bool built = build_module(src, live, output);
  INFO(output);
  REQUIRE(built);
  REQUIRE(counter.host.poll_changes() == 1);
  CHECK(counter.call_build() == 3.0);
  CHECK(counter.call_get() == 4.0 + 0.5 + 1000.0);
  counter.call_bump();
  CHECK(counter.call_get() == 14.0 + 0.5 + 1000.0);
  CHECK(listed(counter.host.last_report().added, "extra"));
}
