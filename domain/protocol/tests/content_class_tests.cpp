// Roadmap C63 (docs/content-classes.md, "Where a class is declared, and by whom"; ADR-0073
// decision 2): a placement record carries its asset's class, any writer may raise it, and only a
// person's role lowers it, by whatever road a transaction reaches the document.
//
// Fixtures are neutral: a "cube" that is a few bytes of glTF JSON and draws nothing, classes under
// an engine category the cube does not depict (`violence`, whose ladder every host holds) or under
// the made-up game category the other content-class tests use (`fixture_glow`: `none`, `dim`,
// `bright`), and roles of this file's own, one of them marked human.
#include <core/json/json.h>
#include <core/time/time.h>
#include <domain/doc/blob_store.h>
#include <domain/doc/checkpoint.h>
#include <domain/geometry/cluster_file.h>
#include <domain/protocol/clients.h>
#include <domain/protocol/policy.h>
#include <domain/protocol/record_classes.h>
#include <domain/protocol/rpc.h>
#include <domain/protocol/session.h>
#include <foundation/content_class/content_class.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if ENGINE_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>  // FSCTL_SET_REPARSE_POINT, for a junction
#endif

using namespace engine;
using namespace engine::protocol;

namespace {

JsonValue obj(std::initializer_list<std::pair<const char*, JsonValue>> fields) {
  JsonValue o = JsonValue::object();
  for (auto& [k, v] : fields)
    o.set(k, v);
  return o;
}

const JsonValue& at(const JsonValue& o, std::string_view key) {
  const JsonValue* v = o.find(key);
  REQUIRE_MESSAGE(v != nullptr, "no '" << key << "' in " << write_json(o));
  return *v;
}

JsonValue who(const char* actor, const char* role) {
  return obj({{"actor", JsonValue(actor)}, {"role", JsonValue(role)}});
}

std::string hex(Id128 id) {
  char buf[Id128::k_hex_length + 1];
  id.to_hex(buf);
  return std::string(buf, Id128::k_hex_length);
}

JsonValue list(std::initializer_list<JsonValue> items) {
  JsonValue a = JsonValue::array();
  for (const JsonValue& v : items)
    a.push_back(v);
  return a;
}

// A literal as the writer writes it, so a composed value compares as text.
std::string canon(const char* json) {
  JsonValue v;
  REQUIRE(parse_json(json, v).ok);
  return write_json(v);
}

i64 num(const JsonValue& v) {
  i64 n = -1;
  REQUIRE(v.get_i64(n));
  return n;
}

std::string reason_of(const JsonValue& error) {
  return std::string(at(at(error, "data"), "reason").as_string());
}

// The roles of these cases. `curator` is the one marked human: a person who may write records,
// which the shipped `reviewer` may not. `designer` needs review, as the shipped one does.
const char* k_roles = R"({
  "default_role": "director",
  "roles": [
    {"name": "director", "methods": ["*"], "layers": ["*"], "untiled": true,
     "object_types": ["*"]},
    {"name": "designer", "methods": ["doc.apply", "doc.undo", "doc.redo", "doc.propose_layer",
                                     "doc.reject", "doc.put_blob", "doc.place_asset"],
     "layers": ["*"], "untiled": true, "object_types": ["*"], "review_required": true},
    {"name": "curator", "human": true, "methods": ["doc.*"], "layers": ["*"], "untiled": true,
     "object_types": ["*"]},
    {"name": "qa", "methods": []}
  ]
})";

const Id128 k_cube = Id128::from_parts(0xC63, 1);
const Id128 k_other = Id128::from_parts(0xC63, 2);

JsonValue levels(const char* category, const char* level) {
  return obj({{"levels", obj({{category, JsonValue(level)}})}});
}

JsonValue cmd_create(Id128 id, JsonValue classes = JsonValue()) {
  JsonValue value =
      obj({{"name", JsonValue("cube")},
           {"mesh", JsonValue("props/cube.gltf")},
           {"translation", list({JsonValue(0.0), JsonValue(0.0), JsonValue(0.0)})},
           {"rotation", list({JsonValue(0.0), JsonValue(0.0), JsonValue(0.0), JsonValue(1.0)})}});
  if (!classes.is_null()) value.set("content_classes", std::move(classes));
  return obj({{"kind", JsonValue("CreateObject")},
              {"id", JsonValue(hex(id))},
              {"type", JsonValue("engine.scene.MeshPlacement")},
              {"value", std::move(value)}});
}

JsonValue cmd_set_class(Id128 id, JsonValue classes) {
  return obj({{"kind", JsonValue("SetProperty")},
              {"id", JsonValue(hex(id))},
              {"name", JsonValue("content_classes")},
              {"value", std::move(classes)}});
}

JsonValue cmd_of(const char* kind, Id128 id, const char* name = "") {
  return obj({{"kind", JsonValue(kind)}, {"id", JsonValue(hex(id))}, {"name", JsonValue(name)}});
}

// One host over a document: a session manager, a dispatcher and this file's roles.
struct Host {
  io::Vfs vfs;
  SessionManager sessions{vfs};
  Policy policy;
  test::TempDir roots_anchor{"roots"};
  io::Roots roots;
  Dispatcher dispatcher{Context{&sessions, nullptr, nullptr, nullptr, &policy}};
  Clients clients;
  std::string session;
  std::string dir;

  Host() {
    (void)roots.add("tests", std::string(io::parent_path(roots_anchor.path())), true);
    dispatcher.context().roots = &roots;
    add_builtin_methods(dispatcher);
    std::string error;
    REQUIRE_MESSAGE(policy.load_roles("roles.json", k_roles, error), error);
  }

  JsonValue call(std::string_view method, JsonValue params) {
    JsonValue req = obj({{"jsonrpc", JsonValue("2.0")}, {"id", JsonValue(1)}});
    req.set("method", JsonValue(method));
    if (params.is_object() && !session.empty() && params.find("session") == nullptr)
      params.set("session", JsonValue(session));
    req.set("params", std::move(params));
    return dispatcher.dispatch(req);
  }
  JsonValue ok(std::string_view method, JsonValue params = JsonValue::object()) {
    JsonValue resp = call(method, std::move(params));
    if (const JsonValue* e = resp.find("error")) FAIL(method << " failed: " << write_json(*e));
    return *resp.find("result");
  }
  i32 fails(std::string_view method, JsonValue params, JsonValue* out = nullptr) {
    JsonValue resp = call(method, std::move(params));
    const JsonValue* e = resp.find("error");
    REQUIRE_MESSAGE(e != nullptr, method << " succeeded: " << write_json(resp));
    if (out != nullptr) *out = *e;
    return static_cast<i32>(e->find("code")->as_int());
  }
  void open(const std::string& path, bool create) {
    dir = path;
    JsonValue info =
        ok("session.open", obj({{"path", JsonValue(path)}, {"create", JsonValue(create)}}));
    session = std::string(at(info, "session").as_string());
  }
  Session& s() { return *sessions.find(session); }

  // The calls that follow come on a socket connection bound to a credential the operator issued
  // for `actor` in `role` (clients.h): the one way a caller is a person. `stdio` ends it.
  void bind(u64 connection, const char* name, const char* actor, const char* role) {
    Client& c = clients.touch(connection, 0);
    c.credential = name;
    c.who.actor = actor;
    c.who.role = role;
    c.identified = true;
    c.bound = true;
    dispatcher.context().clients = &clients;
    dispatcher.context().connection = connection;
  }
  void person() { bind(7, "person-at-desk", "pat", "curator"); }
  void stdio() { dispatcher.context().connection = 0; }

  // The composed `content_classes` of `id` as canonical JSON; "none" when it has none or is gone.
  std::string composed(Id128 id) {
    const doc::Document& d = s().document();
    const JsonValue* v = d.exists(id) ? d.property(id, "content_classes") : nullptr;
    return v != nullptr ? write_json(*v) : std::string("none");
  }
  // A proposal layer of `actor`'s over `target`, without moving the edit layer to it.
  void propose(const char* name, const std::string& target, JsonValue attribution) {
    JsonValue p =
        obj({{"name", JsonValue(name)}, {"target", JsonValue(target)}, {"edit", JsonValue(false)}});
    if (!attribution.is_null()) p.set("attribution", std::move(attribution));
    (void)ok("doc.propose_layer", std::move(p));
  }
  u32 journal() { return static_cast<u32>(s().document().journal().size()); }

  JsonValue apply(JsonValue commands, JsonValue attribution, const char* layer = "") {
    return obj({{"commands", std::move(commands)},
                {"attribution", std::move(attribution)},
                {"layer", JsonValue(layer)}});
  }
  // A refusal of the rule: 1008, `data.reason` "content class", and nothing changed.
  void refused(std::string_view method, JsonValue params) {
    const u32 patches = journal();
    const u32 position = s().undo_position();
    const std::string cube = composed(k_cube);
    JsonValue error;
    CHECK(fails(method, std::move(params), &error) == codes::k_forbidden);
    CHECK(reason_of(error) == "content class");
    // The answer names the record and the category, never a level or a path.
    CHECK(at(at(error, "data"), "object").as_string() == hex(k_cube));
    CHECK(journal() == patches);
    CHECK(s().undo_position() == position);
    CHECK(composed(k_cube) == cube);
  }
};

const char* k_mild = R"({"levels":{"violence":"mild"}})";
const char* k_graphic = R"({"levels":{"violence":"graphic"}})";

// A document holding one placed cube whose record says `violence: <level>`, written by the
// director on stdio (a class where there was none is a raise, which is any writer's).
void place_cube(Host& h, const test::TempDir& tmp, const char* level) {
  h.open(tmp.file("doc"), true);
  (void)h.ok("doc.apply", h.apply(list({cmd_create(k_cube, levels("violence", level))}),
                                  who("dee", "director")));
  REQUIRE(h.s().holds_classes());
}

bool have_git() {
  std::string version, error;
  if (doc::Checkpoints::available(&version, &error)) return true;
  MESSAGE("no git on this machine, so the checkpoint case does not run: " << error);
  return false;
}

}  // namespace

TEST_CASE("content classes: a raise is any writer's, a designer's through its proposal") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  const std::string base = h.s().document().layer(0).name();
  // The designer needs review, so its raise is written into a proposal it owns: allowed there.
  h.propose("glow", base, who("des", "designer"));
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                  who("des", "designer"), "glow"));
  CHECK(h.composed(k_cube) == canon(k_graphic));
  // And lands when the director promotes it: a promotion that raises is anyone's who may promote.
  const JsonValue promoted =
      h.ok("doc.promote",
           obj({{"proposal", JsonValue("glow")}, {"attribution", who("dee", "director")}}));
  CHECK(at(promoted, "promoted").as_bool());
  CHECK(h.composed(k_cube) == canon(k_graphic));
  // The director raises directly, a second category beside the first.
  (void)h.ok("doc.apply",
             h.apply(list({cmd_set_class(
                         k_cube, obj({{"levels", obj({{"violence", JsonValue("graphic")},
                                                      {"sexual", JsonValue("suggestive")}})}}))}),
                     who("dee", "director")));
  // One category left as it was and the other taken away is a lowering.
  h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                 who("dee", "director")));
}

TEST_CASE("content classes: a lowering, a removal and a delete are a person's") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "graphic");

  SUBCASE("a lowering") {
    // Refused whole: the second command of the same atomic transaction lands nothing either.
    h.refused(
        "doc.apply",
        h.apply(list({cmd_create(k_other), cmd_set_class(k_cube, levels("violence", "mild"))}),
                who("dee", "director")));
    CHECK_FALSE(h.s().document().exists(k_other));
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_set_class(k_cube, levels("violence", "mild"))})}}));
    CHECK(h.composed(k_cube) == canon(k_mild));
  }
  SUBCASE("a removal of the property") {
    h.refused("doc.apply", h.apply(list({cmd_of("ClearProperty", k_cube, "content_classes")}),
                                   who("dee", "director")));
    // `none` written out.
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "none"))}),
                                   who("dee", "director")));
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_of("ClearProperty", k_cube, "content_classes")})}}));
    CHECK(h.composed(k_cube) == "none");
  }
  SUBCASE("a delete") {
    h.refused("doc.apply", h.apply(list({cmd_of("DeleteObject", k_cube)}), who("dee", "director")));
    h.refused("doc.apply", h.apply(list({cmd_of("RemoveRecord", k_cube)}), who("dee", "director")));
    h.person();
    (void)h.ok("doc.apply", obj({{"commands", list({cmd_of("DeleteObject", k_cube)})}}));
    CHECK_FALSE(h.s().document().exists(k_cube));
  }
  SUBCASE("a delete, then a place of the same asset") {
    // In one transaction, under a new id and under the same one: the deleted placement is all
    // `none` after it, so the raise cannot be shed by placing the asset again.
    h.refused("doc.apply", h.apply(list({cmd_of("DeleteObject", k_cube), cmd_create(k_other)}),
                                   who("dee", "director")));
    h.refused("doc.apply", h.apply(list({cmd_of("DeleteObject", k_cube),
                                         cmd_create(k_cube, levels("violence", "mild"))}),
                                   who("dee", "director")));
    // Staged into a transaction a client opens, it is refused where it is staged.
    const JsonValue begun = h.ok("doc.begin", obj({{"attribution", who("dee", "director")}}));
    JsonValue staged = h.apply(list({cmd_of("DeleteObject", k_cube)}), who("dee", "director"));
    staged.set("transaction", at(begun, "id"));
    h.refused("doc.apply", std::move(staged));
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_of("DeleteObject", k_cube), cmd_create(k_other)})}}));
    CHECK(h.composed(k_other) == "none");
  }
  SUBCASE("a value that cannot be read is no way round the rule") {
    // Over a class: the flat map a scene's reader takes for no class at all, and a bare string.
    const JsonValue flat = obj({{"violence", JsonValue("none")}});
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, flat)}), who("dee", "director")));
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, JsonValue("graphic"))}),
                                   who("dee", "director")));
    // Where there was none it may be written, and is then a person's to replace: by a class, or by
    // another value that cannot be read. The same value again is no change.
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_of("ClearProperty", k_cube, "content_classes")})}}));
    h.stdio();
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, JsonValue("graphic"))}),
                                    who("dee", "director")));
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                   who("dee", "director")));
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, flat)}), who("dee", "director")));
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, JsonValue("graphic"))}),
                                    who("dee", "director")));
  }
}

TEST_CASE("content classes: an override in a higher layer, and the layer that held a raise") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  const std::string base = h.s().document().layer(0).name();

  SUBCASE("an override in a higher layer lowers the composed value") {
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                    who("dee", "director")));
    (void)h.ok("doc.add_layer", obj({{"name", JsonValue("over")}, {"edit", JsonValue(false)}}));
    h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "mild"))}),
                                   who("dee", "director"), "over"));
    // The same class written there again is no fall, and a person's lowering there is allowed.
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                    who("dee", "director"), "over"));
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_set_class(k_cube, levels("violence", "mild"))})},
                    {"layer", JsonValue("over")}}));
    CHECK(h.composed(k_cube) == canon(k_mild));
  }
  SUBCASE("the layer that held the raise is emptied") {
    // No protocol method takes a layer off the stack; what removes a layer's records whole is the
    // rejection of a proposal, and the raise here sits in one.
    h.propose("raise", base, who("des", "designer"));
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                    who("des", "designer"), "raise"));
    REQUIRE(h.composed(k_cube) == canon(k_graphic));
    h.refused("doc.reject",
              obj({{"proposal", JsonValue("raise")}, {"attribution", who("dee", "director")}}));
    // Its owner may not withdraw it either: an agent cannot undo its own raise.
    h.refused("doc.reject",
              obj({{"proposal", JsonValue("raise")}, {"attribution", who("des", "designer")}}));
    // Still open and still holding it: the refusal changed nothing of the proposal.
    (void)h.ok("doc.apply", h.apply(list({cmd_create(k_other)}), who("des", "designer"), "raise"));
    h.person();
    (void)h.ok("doc.reject", obj({{"proposal", JsonValue("raise")}}));
    CHECK(h.composed(k_cube) == canon(k_mild));
  }
}

TEST_CASE("content classes: an undo of a raise and a redo of a person's lowering") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                  who("dee", "director")));

  SUBCASE("an undo of the raise") {
    h.refused("doc.undo", obj({{"attribution", who("dee", "director")}}));
    h.person();
    const JsonValue undone = h.ok("doc.undo", JsonValue::object());
    CHECK(num(at(undone, "stepped")) == 1);
    CHECK(h.composed(k_cube) == canon(k_mild));
  }
  SUBCASE("an undo of the placement itself") {
    // Two steps back is the cube's creation: the first is refused, so neither is taken.
    JsonValue two = obj({{"steps", JsonValue(2)}, {"attribution", who("dee", "director")}});
    h.refused("doc.undo", std::move(two));
  }
  SUBCASE("a redo of a person's lowering") {
    h.person();
    (void)h.ok("doc.apply",
               obj({{"commands", list({cmd_set_class(k_cube, levels("violence", "mild"))})}}));
    // The person takes the lowering back, which raises; anyone might have.
    (void)h.ok("doc.undo", JsonValue::object());
    REQUIRE(h.composed(k_cube) == canon(k_graphic));
    h.stdio();
    h.refused("doc.redo", obj({{"attribution", who("dee", "director")}}));
    h.person();
    (void)h.ok("doc.redo", JsonValue::object());
    CHECK(h.composed(k_cube) == canon(k_mild));
  }
}

TEST_CASE("content classes: a merge's result applied") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  const std::string base = h.s().document().layer(0).name();
  // The raise is an override in a layer above the one that defines the cube. Merging the lower
  // layer's record over it into a third, stronger layer would put `mild` on top.
  (void)h.ok("doc.add_layer", obj({{"name", JsonValue("main")}, {"edit", JsonValue(false)}}));
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                  who("dee", "director"), "main"));
  REQUIRE(h.composed(k_cube) == canon(k_graphic));
  const auto merge = [&](JsonValue attribution) {
    JsonValue p = obj({{"base_layer", JsonValue("main")},
                       {"ours_layer", JsonValue("main")},
                       {"theirs_layer", JsonValue(base)},
                       {"output_layer", JsonValue("out")}});
    if (!attribution.is_null()) p.set("attribution", std::move(attribution));
    return p;
  };
  h.refused("doc.merge", merge(who("dee", "director")));
  h.person();
  const JsonValue merged = h.ok("doc.merge", merge(JsonValue()));
  CHECK(at(merged, "committed").as_bool());
  CHECK(h.composed(k_cube) == canon(k_mild));
}

TEST_CASE("content classes: a rollback to a checkpoint before the raise") {
  if (!have_git()) return;
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  const JsonValue before = h.ok("doc.checkpoint", obj({{"label", JsonValue("before the raise")},
                                                       {"attribution", who("dee", "director")}}));
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                  who("dee", "director")));
  h.refused("doc.rollback_to",
            obj({{"checkpoint", at(before, "id")}, {"attribution", who("dee", "director")}}));
  // A dry run is refused the same way: it reports what the rollback would do, and it would not.
  h.refused("doc.rollback_to", obj({{"checkpoint", at(before, "id")},
                                    {"dry_run", JsonValue(true)},
                                    {"attribution", who("dee", "director")}}));
  h.person();
  const JsonValue back = h.ok("doc.rollback_to", obj({{"checkpoint", at(before, "id")}}));
  CHECK(at(back, "committed").as_bool());
  CHECK(h.composed(k_cube) == canon(k_mild));
}

TEST_CASE("content classes: a rollback that lowers a class only over two layers together") {
  if (!have_git()) return;
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  (void)h.ok("doc.add_layer", obj({{"name", JsonValue("over")}, {"edit", JsonValue(false)}}));
  const JsonValue before = h.ok("doc.checkpoint", obj({{"label", JsonValue("before the raises")},
                                                       {"attribution", who("dee", "director")}}));
  // Raised in both layers: either one put back alone leaves the other's `graphic` standing.
  const char* const layers[] = {"", "over"};
  for (const char* layer : layers)
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                    who("dee", "director"), layer));
  const u32 position = h.s().undo_position();
  JsonValue error;
  CHECK(h.fails("doc.rollback_to",
                obj({{"checkpoint", at(before, "id")}, {"attribution", who("dee", "director")}}),
                &error) == codes::k_forbidden);
  CHECK(reason_of(error) == "content class");
  // The layer that had landed was taken back: the document is what it was.
  CHECK(h.s().undo_position() == position);
  CHECK(h.composed(k_cube) == canon(k_graphic));
  h.person();
  (void)h.ok("doc.rollback_to", obj({{"checkpoint", at(before, "id")}}));
  CHECK(h.composed(k_cube) == canon(k_mild));
}

// The same rollback, for what it leaves and who is told: its first layer commits before the second
// is refused, so the host's observer (roadmap D35) hears a commit and its undo for a call that
// answered 1008, and the class is never lower at either. Checking the whole rollback before its
// first commit, so that nobody is told anything, is roadmap C83.
TEST_CASE("content classes: a rollback refused at its second layer leaves the document as it was") {
  if (!have_git()) return;
  struct Seen {
    std::vector<std::string> told;
    static void committed(void* context, const Session& session, std::string_view action,
                          u32 index) {
      const JsonValue* v = session.document().property(k_cube, "content_classes");
      static_cast<Seen*>(context)->told.push_back(std::string(action) + " " +
                                                  std::to_string(index) + " " +
                                                  (v != nullptr ? write_json(*v) : "none"));
    }
  } seen;
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "mild");
  (void)h.ok("doc.add_layer", obj({{"name", JsonValue("over")}, {"edit", JsonValue(false)}}));
  const JsonValue before = h.ok("doc.checkpoint", obj({{"label", JsonValue("before the raises")},
                                                       {"attribution", who("dee", "director")}}));
  const char* const layers[] = {"", "over"};
  for (const char* layer : layers)
    (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("violence", "graphic"))}),
                                    who("dee", "director"), layer));
  // Every layer's canonical text, in the stack's order.
  const auto texts = [&h] {
    const doc::Document& d = h.s().document();
    std::vector<std::string> out;
    for (u32 i = 0; i < d.layer_count(); ++i)
      out.push_back(d.layer(i).to_json_text());
    return out;
  };
  const std::vector<std::string> was = texts();
  REQUIRE(was.size() == 2);
  const u32 position = h.s().undo_position();

  h.sessions.set_commit_observer(CommitObserver{&seen, &Seen::committed});
  JsonValue error;
  CHECK(h.fails("doc.rollback_to",
                obj({{"checkpoint", at(before, "id")}, {"attribution", who("dee", "director")}}),
                &error) == codes::k_forbidden);
  h.sessions.set_commit_observer({});
  CHECK(reason_of(error) == "content class");
  CHECK(texts() == was);
  CHECK(h.s().undo_position() == position);
  CHECK(h.composed(k_cube) == canon(k_graphic));
  // One commit and its undo, of one patch, and the class as high at each as before the call.
  const std::string one = " " + std::to_string(position) + " " + canon(k_graphic);
  CHECK(seen.told == std::vector<std::string>{"commit" + one, "undo" + one});
}

TEST_CASE("content classes: a promotion of a proposal carrying a lowering") {
  test::TempDir tmp("protocol_classes");
  Host h;
  place_cube(h, tmp, "graphic");
  const std::string base = h.s().document().layer(0).name();
  // A person writes the lowering into a proposal of their own: allowed, they are a person.
  h.person();
  h.propose("low", base, JsonValue());
  (void)h.ok("doc.apply",
             obj({{"commands", list({cmd_set_class(k_cube, levels("violence", "mild"))})},
                  {"layer", JsonValue("low")}}));
  h.stdio();
  // Whoever promotes it answers for where it lands: the accepted layers' class would fall.
  h.refused("doc.promote",
            obj({{"proposal", JsonValue("low")}, {"attribution", who("dee", "director")}}));
  // A dry run commits nothing and is answered.
  const JsonValue dry = h.ok("doc.promote", obj({{"proposal", JsonValue("low")},
                                                 {"dry_run", JsonValue(true)},
                                                 {"attribution", who("dee", "director")}}));
  CHECK_FALSE(at(dry, "promoted").as_bool());
  // The target still says `graphic`: nothing of the promotion landed.
  const JsonValue* target =
      h.s().document().layer(0).find(k_cube)->properties.find_value("content_classes");
  REQUIRE(target != nullptr);
  CHECK(write_json(*target) == canon(k_graphic));
  h.person();
  const JsonValue promoted = h.ok("doc.promote", obj({{"proposal", JsonValue("low")}}));
  CHECK(at(promoted, "promoted").as_bool());
  CHECK(h.composed(k_cube) == canon(k_mild));
}

TEST_CASE("content classes: a category whose ladder the host has not met is ordered by name") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  CHECK_FALSE(h.s().holds_classes());
  (void)h.ok("doc.apply", h.apply(list({cmd_create(k_cube)}), who("dee", "director")));
  CHECK_FALSE(h.s().holds_classes());
  // Nothing to something is a raise with no ladder at all.
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("fixture_glow", "dim"))}),
                                  who("dee", "director")));
  CHECK(h.s().holds_classes());
  // `dim` to `bright` cannot be shown to be a raise, so it is refused; so is the fall it might be.
  h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("fixture_glow", "bright"))}),
                                 who("dee", "director")));
  // A container that records the ladder teaches the session, and the same raise is then allowed.
  content_class::Categories table;
  std::string error;
  REQUIRE_MESSAGE(
      table.add_json(R"({"categories":[{"name":"fixture_glow","levels":["none","dim","bright"]}]})",
                     error),
      error);
  content_class::ContentClasses dim;
  dim.levels[static_cast<u32>(table.find("fixture_glow"))] = 1;
  geometry::ClusterFileData container;
  content_class::encode_classes(table, dim, nullptr, container.content_classes);
  REQUIRE(io::make_directories(tmp.file("doc/props")) == io::Status::Ok);
  REQUIRE_MESSAGE(
      geometry::write_cluster_file(tmp.file("doc/props/glow.clusters"), container, &error), error);
  const JsonValue placed =
      h.ok("doc.place_asset",
           obj({{"asset", JsonValue("props/glow.clusters")},
                {"placements",
                 list({obj({{"id", JsonValue(hex(k_other))}, {"name", JsonValue("glow")}})})},
                {"attribution", who("dee", "director")}}));
  CHECK(at(placed, "kind").as_string() == "clusters");
  // The record carries its container's class, by name.
  CHECK(h.composed(k_other) == canon(R"({"levels":{"fixture_glow":"dim"}})"));
  REQUIRE(h.s().categories().find("fixture_glow") >= 0);
  (void)h.ok("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("fixture_glow", "bright"))}),
                                  who("dee", "director")));
  h.refused("doc.apply", h.apply(list({cmd_set_class(k_cube, levels("fixture_glow", "dim"))}),
                                 who("dee", "director")));
}

TEST_CASE("content classes: a placed cube's record carries its asset's class") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  REQUIRE(io::make_directories(tmp.file("doc/props")) == io::Status::Ok);
  const char* gltf = R"({"asset":{"version":"2.0"}})";
  REQUIRE(io::write_file(tmp.file("doc/props/plain.gltf"), gltf) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("doc/props/cube.gltf"), gltf) == io::Status::Ok);
  // The sidecar a person or a game's tooling writes beside the cube: the schema's form, one level
  // for the whole asset and a higher one for one material, which the reader makes the asset's too.
  REQUIRE(io::write_file(tmp.file("doc/props/cube.provenance.json"),
                         R"({"schema":"engine.generation.provenance/1","name":"cube",)"
                         R"("content_classes":{"levels":{"violence":"mild"},)"
                         R"("materials":{"paint":{"levels":{"violence":"graphic"}}}}})") ==
          io::Status::Ok);
  const auto place = [&](const char* asset, Id128 id) {
    return obj({{"asset", JsonValue(asset)},
                {"placements", list({obj({{"id", JsonValue(hex(id))}, {"name", JsonValue("c")}})})},
                {"attribution", who("dee", "director")}});
  };
  // An asset that declares nothing: the record has no such property, as it never had.
  (void)h.ok("doc.place_asset", place("props/plain.gltf", k_other));
  CHECK(h.s().document().property(k_other, "content_classes") == nullptr);
  CHECK_FALSE(h.s().holds_classes());
  (void)h.ok("doc.place_asset", place("props/cube.gltf", k_cube));
  CHECK(
      h.composed(k_cube) ==
      canon(
          R"({"levels":{"violence":"graphic"},"materials":{"paint":{"levels":{"violence":"graphic"}}}})"));
  CHECK(h.s().holds_classes());
  // The record validates as its type's version 2.
  const JsonValue validation = h.ok("doc.validate", JsonValue::object());
  CHECK(at(validation, "diagnostics").size() == 0);

  // Reads report it: the composed properties of a description and a query's fields.
  const JsonValue described =
      h.ok("doc.describe", obj({{"id", JsonValue(hex(k_cube))}, {"detail", JsonValue("Full")}}));
  CHECK(write_json(at(at(at(described, "records")[0], "properties"), "content_classes")) ==
        h.composed(k_cube));
  const JsonValue rows =
      h.ok("doc.query", obj({{"filter", obj({{"property", JsonValue("content_classes")},
                                             {"exists", JsonValue(true)}})},
                             {"fields", list({JsonValue("content_classes")})}}));
  REQUIRE(at(rows, "rows").size() == 1);
  CHECK(write_json(at(at(at(rows, "rows")[0], "fields"), "content_classes")) == h.composed(k_cube));

  // Whoever placed it may not take the placement back: that is a person's edit.
  h.refused("doc.undo", obj({{"attribution", who("dee", "director")}}));

  // A sidecar that cannot be read places nothing: a class nobody could read is never `none`.
  REQUIRE(io::write_file(tmp.file("doc/props/odd.gltf"), gltf) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("doc/props/odd.provenance.json"),
                         R"({"content_classes":{"levels":{"fixture_unknown":"dim"}}})") ==
          io::Status::Ok);
  JsonValue error;
  const u32 patches = h.journal();
  CHECK(h.fails("doc.place_asset", place("props/odd.gltf", Id128::from_parts(0xC63, 3)), &error) ==
        codes::k_invalid_argument);
  CHECK(reason_of(error) == "content class");
  CHECK(h.journal() == patches);

  // A session opened later finds the class in what it loads, with no command to tell it.
  Host second;
  second.open(tmp.file("doc"), false);
  CHECK(second.s().holds_classes());
}

TEST_CASE("content classes: a blob's class is kept beside it, joined and never lowered") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  REQUIRE(io::make_directories(tmp.file("doc/a")) == io::Status::Ok);
  REQUIRE(io::make_directories(tmp.file("doc/b")) == io::Status::Ok);
  const char* bytes = "sixteen bytes of a cube's grid";
  REQUIRE(io::write_file(tmp.file("doc/a/grid.bin"), bytes) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("doc/b/grid.bin"), bytes) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("doc/a/grid.provenance.json"),
                         R"({"content_classes":{"violence":"mild"}})") == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("doc/b/grid.provenance.json"),
                         R"({"content_classes":{"levels":{"violence":"graphic"}}})") ==
          io::Status::Ok);
  const auto put = [&](const char* path) {
    return h.ok("doc.put_blob",
                obj({{"path", JsonValue(path)}, {"attribution", who("des", "designer")}}));
  };
  RpcError error;
  content_class::ContentClasses kept;
  // The first put, by a path whose sidecar is the generation tools' flat map.
  const JsonValue first = put("a/grid.bin");
  const std::string name(at(at(first, "ref"), "blob").as_string());
  REQUIRE(h.s().blob_classes(name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 1);
  // The same bytes from a second file that declares more: joined.
  const JsonValue second = put("b/grid.bin");
  CHECK(at(at(second, "ref"), "blob").as_string() == name);
  CHECK_FALSE(at(second, "created").as_bool());
  REQUIRE(h.s().blob_classes(name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 2);
  // Put again as less, and as nothing at all (inline, which has no sidecar): never lowered.
  (void)put("a/grid.bin");
  (void)h.ok("doc.put_blob",
             obj({{"data_base64", JsonValue("c2l4dGVlbiBieXRlcyBvZiBhIGN1YmUncyBncmlk")},
                  {"attribution", who("des", "designer")}}));
  REQUIRE(h.s().blob_classes(name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 2);
  // A second category, given by the session's own caller (the wire has no parameter for it yet),
  // joins beside the first.
  BlobResult result;
  content_class::ContentClasses more;
  more.levels[content_class::k_sexual] = 1;
  REQUIRE(h.s().put_blob(bytes, "", result, error, more));
  REQUIRE(h.s().blob_classes(name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 2);
  CHECK(kept.levels[content_class::k_sexual] == 1);
  // A blob no put gave a class has none, and nothing is kept beside it.
  REQUIRE(h.s().put_blob("other bytes", "", result, error));
  REQUIRE(h.s().blob_classes(result.ref.blob, kept, error));
  CHECK(content_class::is_none(kept));
  // The store lists blobs and nothing else: the kept class is not one.
  Vector<doc::StoredBlob> stored;
  std::string message;
  REQUIRE(doc::BlobStore::list(h.vfs, h.dir, stored, &message));
  CHECK(stored.size() == 2);
  // Another host reads what was kept.
  Host other;
  other.open(tmp.file("doc"), false);
  REQUIRE(other.s().blob_classes(name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 2);
  CHECK(kept.levels[content_class::k_sexual] == 1);
  // A sidecar that cannot be read refuses the put.
  REQUIRE(io::write_file(tmp.file("doc/b/grid.provenance.json"), "{not json") == io::Status::Ok);
  JsonValue refusal;
  CHECK(h.fails("doc.put_blob",
                obj({{"path", JsonValue("b/grid.bin")}, {"attribution", who("des", "designer")}}),
                &refusal) == codes::k_invalid_argument);
  CHECK(reason_of(refusal) == "content class");
  // A kept class that is there and empty was cut short: it is unreadable, never `none`, and a put
  // that declares a class is refused before its bytes are stored.
  const std::string_view fresh = "a second grid";
  const std::string fresh_name = doc::BlobStore::name_of(fresh);
  const std::string fresh_path = doc::BlobStore::path_of(tmp.file("doc"), fresh_name);
  REQUIRE(io::make_directories(std::string(io::parent_path(fresh_path))) == io::Status::Ok);
  REQUIRE(io::write_file(fresh_path + ".classes", "") == io::Status::Ok);
  CHECK_FALSE(h.s().blob_classes(fresh_name, kept, error));
  CHECK(kept.levels[content_class::k_violence] == 2);
  CHECK_FALSE(h.s().put_blob(fresh, "", result, error, more));
  CHECK_FALSE(io::exists(fresh_path));
}

namespace {

content_class::ContentClasses violence(u32 level) {
  content_class::ContentClasses c;
  c.levels[content_class::k_violence] = static_cast<u8>(level);
  return c;
}

// Another host's whole put, run by the first host's hook between its read of the class kept and
// its write of one. Two processes meeting there is a race no case can order; one put called inside
// the other is the same interleaving every time, with no thread and no wait.
struct PutBetween {
  Session* host = nullptr;
  std::string bytes;
  u32 level = 0;
  bool ran = false;
  bool stored = false;
  BlobResult result;
  RpcError error;
};

void put_between(void* context) {
  PutBetween& p = *static_cast<PutBetween*>(context);
  p.ran = true;
  p.stored = p.host->put_blob(p.bytes, "", p.result, p.error, violence(p.level));
}

// Windows makes one only with developer mode or elevation.
bool make_file_link(const std::string& target, const std::string& link) {
  std::error_code ec;
  std::filesystem::create_symlink(target, link, ec);
  return !ec;
}

#if ENGINE_PLATFORM_WINDOWS
std::wstring wide(const std::string& s) {
  std::wstring w(static_cast<usize>(MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                                        static_cast<int>(s.size()), nullptr, 0)),
                 L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(),
                      static_cast<int>(w.size()));
  for (wchar_t& c : w)
    if (c == L'/') c = L'\\';
  return w;
}

// A junction, which any user may make and whose target need not exist: an empty directory given a
// mount-point reparse point, as ledger_tests.cpp and the content build's cases make theirs.
bool make_junction(const std::string& target, const std::string& link) {
  if (!CreateDirectoryW(wide(link).c_str(), nullptr)) return false;
  const HANDLE h = CreateFileW(wide(link).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  const std::wstring print = wide(target);
  const std::wstring substitute = L"\\??\\" + print;
  const usize names = (substitute.size() + 1 + print.size() + 1) * sizeof(wchar_t);
  std::string buf(8 + 8 + names, '\0');
  const auto put16 = [&](usize offset, usize v) {
    buf[offset] = static_cast<char>(v & 0xFF);
    buf[offset + 1] = static_cast<char>((v >> 8) & 0xFF);
  };
  const u32 tag = 0xA0000003u;  // IO_REPARSE_TAG_MOUNT_POINT
  std::memcpy(buf.data(), &tag, 4);
  put16(4, 8 + names);                                   // ReparseDataLength
  put16(8, 0);                                           // SubstituteNameOffset
  put16(10, substitute.size() * sizeof(wchar_t));        // SubstituteNameLength
  put16(12, (substitute.size() + 1) * sizeof(wchar_t));  // PrintNameOffset
  put16(14, print.size() * sizeof(wchar_t));             // PrintNameLength
  std::memcpy(buf.data() + 16, substitute.c_str(), (substitute.size() + 1) * sizeof(wchar_t));
  std::memcpy(buf.data() + 16 + (substitute.size() + 1) * sizeof(wchar_t), print.c_str(),
              (print.size() + 1) * sizeof(wchar_t));
  DWORD returned = 0;
  const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(),
                                  static_cast<DWORD>(buf.size()), nullptr, 0, &returned, nullptr);
  CloseHandle(h);
  return ok != FALSE;
}
#endif

// The links that lead nowhere which this system lets a test make at a class's name.
struct DanglingForm {
  const char* name;
  bool (*make)(const std::string& target, const std::string& link);
};
const DanglingForm k_dangling_forms[] = {
    {"a symbolic link to a file that is not there", make_file_link},
#if ENGINE_PLATFORM_WINDOWS
    {"a junction to a directory that is not there", make_junction},
#endif
};

}  // namespace

TEST_CASE("content classes: two hosts putting the same bytes end at the higher class") {
  test::TempDir tmp("protocol_classes");
  Host a;
  a.open(tmp.file("doc"), true);
  Host b;
  b.open(tmp.file("doc"), false);
  b.s().set_blob_class_wait_for_test(0);
  // The lower first with the higher between, which is the order that lost it, then the other.
  for (const u32 first : {1u, 2u}) {
    CAPTURE(first);
    PutBetween between;
    between.host = &b.s();
    between.bytes = "a grid first put as level " + std::to_string(first);
    between.level = 3 - first;
    a.s().set_blob_class_hook_for_test(put_between, &between);
    BlobResult result;
    RpcError error;
    REQUIRE(a.s().put_blob(between.bytes, "", result, error, violence(first)));
    // The put that came between was refused, not answered ok and then written over, and what its
    // client reads names the lock by the document's shown path.
    REQUIRE(between.ran);
    CHECK_FALSE(between.stored);
    CHECK(between.error.code == codes::k_io_error);
    CHECK(between.error.message.find("tests://") != std::string::npos);
    CHECK(between.error.message.find(b.dir) == std::string::npos);
    // Made again it lands, and either host then reads the higher of the two.
    REQUIRE(b.s().put_blob(between.bytes, "", result, error, violence(between.level)));
    for (Host* h : {&a, &b}) {
      content_class::ContentClasses kept;
      REQUIRE(h->s().blob_classes(result.ref.blob, kept, error));
      CHECK(kept == violence(2));
    }
  }
}

TEST_CASE("content classes: a put that cannot look at or read the class kept is refused") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  const auto refused = [&](std::string_view bytes) {
    const std::string name = doc::BlobStore::name_of(bytes);
    content_class::ContentClasses kept;
    RpcError error;
    CHECK_FALSE(h.s().blob_classes(name, kept, error));
    CHECK(kept == content_class::unreadable(h.s().categories()));
    BlobResult result;
    error = RpcError{};
    CHECK_FALSE(h.s().put_blob(bytes, "", result, error, violence(1)));
    CHECK(error.code == codes::k_io_error);
    CHECK(error.message.find(name + "'s kept content class cannot be read") != std::string::npos);
    CHECK_FALSE(io::exists(doc::BlobStore::path_of(h.dir, name)));
  };
  // Something there that is not a file.
  const std::string_view first = "a grid whose class is a directory";
  const std::string first_class =
      doc::BlobStore::path_of(h.dir, doc::BlobStore::name_of(first)) + ".classes";
  REQUIRE(io::make_directories(first_class) == io::Status::Ok);
  refused(first);
  // A link that leads nowhere: `io::exists` answers false for it, as for any look that fails, and
  // a put that took that for "no class" would replace it with its own lower one.
  u32 made = 0;
  for (const DanglingForm& form : k_dangling_forms) {
    const std::string bytes = std::string("a grid whose class is ") + form.name;
    CAPTURE(bytes);
    const std::string kept_at =
        doc::BlobStore::path_of(h.dir, doc::BlobStore::name_of(bytes)) + ".classes";
    REQUIRE(io::make_directories(std::string(io::parent_path(kept_at))) == io::Status::Ok);
    if (!form.make(tmp.file("gone"), kept_at)) {
      MESSAGE("skipped: this process may not make " << form.name);
      continue;
    }
    ++made;
    refused(bytes);
    // The link is still there: nothing was written over it.
    std::error_code ec;
    CHECK_FALSE(std::filesystem::is_regular_file(std::filesystem::symlink_status(kept_at, ec)));
    CHECK_FALSE(ec);
  }
  // The junction on Windows and the symbolic link elsewhere need no privilege, so the look is
  // tested on every system the suite runs on.
  CHECK(made >= 1u);
}

TEST_CASE("content classes: a put whose class cannot be written stores no bytes") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  const std::string_view bytes = "a grid whose class has no room";
  const std::string path = doc::BlobStore::path_of(h.dir, doc::BlobStore::name_of(bytes));
  // After the read said there is no class, a directory takes the name the write renames onto.
  std::string in_the_way = path + ".classes";
  h.s().set_blob_class_hook_for_test(
      [](void* context) { (void)io::make_directories(*static_cast<std::string*>(context)); },
      &in_the_way);
  BlobResult result;
  RpcError error;
  CHECK_FALSE(h.s().put_blob(bytes, "", result, error, violence(2)));
  CHECK(error.code == codes::k_io_error);
  CHECK(error.message.find("could not be kept") != std::string::npos);
  CHECK_FALSE(io::exists(path));
}

TEST_CASE("content classes: a store made before the lock reads at the class it kept") {
  test::TempDir tmp("protocol_classes");
  Host h;
  h.open(tmp.file("doc"), true);
  // What such a store holds: the one class file beside the blob, and no lock beside the document.
  const std::string_view bytes = "a grid put long ago";
  const std::string name = doc::BlobStore::name_of(bytes);
  const std::string path = doc::BlobStore::path_of(h.dir, name);
  Vector<u8> record;
  content_class::encode_classes(content_class::Categories(), violence(2), nullptr, record);
  const std::string_view text(reinterpret_cast<const char*>(record.data()), record.size());
  REQUIRE(io::make_directories(std::string(io::parent_path(path))) == io::Status::Ok);
  REQUIRE(io::write_file(path + ".classes", text) == io::Status::Ok);
  REQUIRE_FALSE(io::exists(h.dir + "/blob_classes.lock"));
  content_class::ContentClasses kept;
  RpcError error;
  REQUIRE(h.s().blob_classes(name, kept, error));
  CHECK(kept == violence(2));
  // A put as less changes nothing in it; the lock is beside the document, not among the blobs.
  BlobResult result;
  REQUIRE(h.s().put_blob(bytes, "", result, error, violence(1)));
  std::string after;
  REQUIRE(io::read_file(path + ".classes", after) == io::Status::Ok);
  CHECK(after == text);
  CHECK(io::exists(h.dir + "/blob_classes.lock"));
}

TEST_CASE("content classes: the order of two classes") {
  const content_class::Categories table;  // the engine's three
  const auto read = [](const char* json) {
    JsonValue v;
    REQUIRE(parse_json(json, v).ok);
    RecordClass c;
    read_record_class(&v, c);
    return c;
  };
  std::string category;
  const RecordClass none = read("null");
  const RecordClass mild = read(k_mild);
  const RecordClass graphic = read(k_graphic);
  CHECK(none.none());
  CHECK_FALSE(class_falls(table, none, mild, category));
  CHECK_FALSE(class_falls(table, mild, graphic, category));
  CHECK_FALSE(class_falls(table, graphic, graphic, category));
  CHECK(class_falls(table, graphic, mild, category));
  CHECK(category == "violence");
  CHECK(class_falls(table, mild, none, category));
  // A material's level is the asset's too.
  const RecordClass by_material = read(
      R"({"levels":{"violence":"mild"},"materials":{"paint":{"levels":{"violence":"graphic"}}}})");
  CHECK_FALSE(class_falls(table, graphic, by_material, category));
  CHECK(class_falls(table, by_material, mild, category));
  // A level the ladder lacks is its top.
  CHECK_FALSE(class_falls(table, graphic, read(R"({"levels":{"violence":"worse"}})"), category));
  // A value that is not the form is a fall from a class and to one, and no change from itself;
  // `none` written out is none.
  CHECK(read(R"({"levels":{"violence":"none"}})").none());
  for (const char* odd :
       {R"("graphic")", R"({"violence":"graphic"})", R"({"levels":{"Violence":"mild"}})",
        R"({"levels":{"violence":2}})", R"({"materials":{"paint":{"violence":"mild"}}})"}) {
    const RecordClass unreadable = read(odd);
    CHECK(unreadable.unreadable);
    CHECK(class_falls(table, graphic, unreadable, category));
    CHECK(category == "violence");
    CHECK(class_falls(table, unreadable, graphic, category));
    CHECK(class_falls(table, unreadable, none, category));
    CHECK(class_falls(table, unreadable, read("7"), category));
    CHECK_FALSE(class_falls(table, unreadable, read(odd), category));
    CHECK_FALSE(class_falls(table, none, unreadable, category));
  }
  // With no ladder: a name gone is a fall, a name added is not.
  const RecordClass dim = read(R"({"levels":{"fixture_glow":"dim"}})");
  const RecordClass both = read(
      R"({"levels":{"fixture_glow":"dim"},"materials":{"m":{"levels":{"fixture_glow":"bright"}}}})");
  CHECK_FALSE(class_falls(table, dim, both, category));
  CHECK(class_falls(table, both, dim, category));
  CHECK(category == "fixture_glow");
}

// What the rule costs a write that touches no classified placement (docs/subsystems/protocol.md,
// "What the content-class rule costs"). The times are a measurement, reported and not asserted: a
// figure on a shared machine is a comparison between the rows of one run, never a cost. What is
// asserted is that every timed write is let through whole.
TEST_CASE("content classes: what the check costs a transaction that lowers nothing") {
  constexpr u32 k_records = 2000;
  constexpr u32 k_rounds = 5;
  const auto run = [&](bool classified, bool as_person) {
    test::TempDir tmp("protocol_classes_cost");
    Host h;
    h.open(tmp.file("doc"), true);
    Vector<doc::Command> create;
    for (u32 i = 0; i < k_records; ++i) {
      JsonValue value = JsonValue::object();
      value.set("name", JsonValue("cube"));
      value.set("mesh", JsonValue("props/cube.gltf"));
      create.push_back(doc::cmd_create(Id128::from_parts(0xC0, i + 1), "engine.scene.MeshPlacement",
                                       Id128{}, std::move(value)));
    }
    if (classified) {
      // One classified placement the timed writes never touch: the document holds a class, so
      // every command's record is asked for one.
      JsonValue value = JsonValue::object();
      JsonValue classes;
      REQUIRE(parse_json(k_mild, classes).ok);
      value.set("content_classes", std::move(classes));
      create.push_back(
          doc::cmd_create(k_cube, "engine.scene.MeshPlacement", Id128{}, std::move(value)));
    }
    Caller caller;
    caller.who.actor = "dee";
    caller.who.role = "director";
    caller.role = h.policy.find_role("director");
    if (as_person) caller.human_via = "person-at-desk";
    ApplyResult applied;
    RpcError error;
    REQUIRE(h.s().apply(std::span<const doc::Command>(create.data(), create.size()), caller, true,
                        "", applied, error));
    REQUIRE(h.s().holds_classes() == classified);
    f64 best = 1.0e30;
    for (u32 round = 0; round < k_rounds; ++round) {
      Vector<doc::Command> moves;
      for (u32 i = 0; i < k_records; ++i)
        moves.push_back(doc::cmd_set(Id128::from_parts(0xC0, i + 1), "yaw_deg",
                                     JsonValue(static_cast<f64>(round + 1))));
      const i64 start = time::monotonic_ns();
      REQUIRE(h.s().apply(std::span<const doc::Command>(moves.data(), moves.size()), caller, true,
                          "", applied, error));
      best = std::min(best, static_cast<f64>(time::monotonic_ns() - start) / 1.0e6);
      CHECK(applied.committed);
      CHECK(applied.applied == k_records);
    }
    CHECK(h.journal() == 1 + k_rounds);
    CHECK(h.composed(k_cube) == (classified ? canon(k_mild) : std::string("none")));
    return best;
  };
  const f64 unclassified = run(false, false);
  const f64 classified = run(true, false);
  const f64 person = run(true, true);
  MESSAGE("one transaction of " << k_records << " SetProperty commands, saved, best of " << k_rounds
                                << " (ms): a document holding no class " << unclassified
                                << "; holding one the write does not touch " << classified
                                << "; the same as a person " << person);
  CHECK(unclassified > 0);
}
