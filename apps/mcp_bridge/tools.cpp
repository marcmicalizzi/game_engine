// The curated tools of engine-mcp (docs/subsystems/apps.md, "engine-mcp"; plan 06 §6.3 and §6.9).
//
// Each tool is a schema builder and a runner. The builder starts from the input schema the host's
// own `schema.describe` generates for the protocol method's params type and says only what the
// protocol cannot: which fields the bridge fills or hides, which are required, the fields it adds
// (`load`, `cursor`, `detail`, `name`), and prose. The runner is the compound behaviour: filling
// attribution, paging, loading a scene once, writing bulk results into the workspace and returning
// their file:// URIs with a short summary.
#include "bridge.h"

#include <core/hash/base64.h>
#include <core/hash/sha256.h>
#include <core/ids/id128.h>
#include <core/json/json.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>

namespace engine::mcp {

namespace {

// ---- schema editing
// -------------------------------------------------------------------------------

JsonValue& props(JsonValue& schema) {
  JsonValue* p = schema.find("properties");
  if (p == nullptr || !p->is_object()) {
    schema.set("properties", JsonValue::object());
    p = schema.find("properties");
  }
  return *p;
}

JsonValue object_schema() {
  JsonValue s = JsonValue::object();
  s.set("type", JsonValue("object"));
  s.set("properties", JsonValue::object());
  s.set("additionalProperties", JsonValue(false));
  return s;
}

void drop(JsonValue& schema, std::string_view name) { props(schema).as_object().erase(name); }

// A required field has no default to state: the caller always sends it.
void require(JsonValue& schema, std::initializer_list<const char*> names) {
  JsonValue list = JsonValue::array();
  for (const char* n : names) {
    list.push_back(JsonValue(n));
    if (JsonValue* p = props(schema).find(n); p != nullptr && p->is_object()) {
      p->as_object().erase(std::string_view("default"));
    }
  }
  schema.set("required", std::move(list));
}

// Appends the bridge's sentence to what the schema already says about a field; the schema's own
// documentation comes first because it is the engine's.
void note(JsonValue& schema, std::string_view field, std::string_view text) {
  JsonValue* p = props(schema).find(field);
  if (p == nullptr) return;
  std::string d = text_of(*p, "description");
  if (!d.empty()) d.push_back(' ');
  d.append(text);
  p->set("description", JsonValue(d));
}

void set_default(JsonValue& schema, std::string_view field, JsonValue value) {
  if (JsonValue* p = props(schema).find(field); p != nullptr) p->set("default", std::move(value));
}

// Copies a generated property from one schema into another, optionally under another name.
bool copy_prop(const JsonValue& from, JsonValue& to, std::string_view name, std::string& error,
               std::string_view as = {}) {
  const JsonValue* p = from.find("properties");
  const JsonValue* field = p != nullptr ? p->find(name) : nullptr;
  if (field == nullptr) {
    error = "the host's schema has no field " + std::string(name);
    return false;
  }
  props(to).set(as.empty() ? name : as, *field);
  return true;
}

JsonValue prop(const char* type, std::string_view description) {
  JsonValue p = JsonValue::object();
  p.set("type", JsonValue(type));
  p.set("description", JsonValue(description));
  return p;
}

// `limit` and `cursor`, for a tool that pages a list.
void page_schema(JsonValue& schema, u32 default_limit, u32 max_limit, std::string_view what) {
  JsonValue limit =
      prop("integer", std::string("How many ") + std::string(what) + " to return at most (" +
                          std::to_string(max_limit) + " at most).");
  limit.set("minimum", JsonValue(u32{1}));
  limit.set("maximum", JsonValue(max_limit));
  limit.set("default", JsonValue(default_limit));
  props(schema).set("limit", std::move(limit));
  props(schema).set("cursor", prop("string",
                                   "Where to continue: the next_cursor a previous call "
                                   "of this tool returned. Omit it for the first page."));
}

// ---- argument reading ---------------------------------------------------------------------------

struct Page {
  u32 offset = 0;
  u32 limit = 0;
};

bool read_page(const JsonValue& args, u32 default_limit, u32 max_limit, Page& page,
               ToolOutcome& out) {
  u64 limit = default_limit;
  const JsonValue* given = args.find("limit");
  if ((given != nullptr && !given->get_u64(limit)) || limit == 0 || limit > max_limit) {
    fail(out, "limit must be an integer from 1 to " + std::to_string(max_limit),
         "Omit it for " + std::to_string(default_limit) + ".");
    return false;
  }
  page.limit = static_cast<u32>(limit);
  const std::string cursor = text_of(args, "cursor");
  page.offset = 0;
  if (!cursor.empty()) {
    const std::from_chars_result r =
        std::from_chars(cursor.data(), cursor.data() + cursor.size(), page.offset);
    if (r.ec != std::errc() || r.ptr != cursor.data() + cursor.size()) {
      fail(out, "cursor '" + cursor + "' is not one this tool returned",
           "Pass the next_cursor from the previous page, or omit cursor to start again.");
      return false;
    }
  }
  return true;
}

// Sets `next_cursor` when there is more after this page.
void finish_page(JsonValue& data, u32 offset, u64 returned, u64 total) {
  data.set("total", JsonValue(total));
  if (offset + returned < total) {
    data.set("next_cursor", JsonValue(std::to_string(offset + returned)));
  }
}

std::string range_text(u32 offset, u64 returned, u64 total) {
  if (returned == 0) return "none of " + std::to_string(total);
  return std::to_string(offset + 1) + "-" + std::to_string(offset + returned) + " of " +
         std::to_string(total);
}

std::string fixed(f64 value, int decimals) {
  char text[64];
  std::snprintf(text, sizeof(text), "%.*f", decimals, value);
  return text;
}

// A copy of the arguments without the fields the bridge consumes itself.
JsonValue without(const JsonValue& args, std::initializer_list<const char*> names) {
  JsonValue out = args;
  for (const char* n : names)
    out.as_object().erase(std::string_view(n));
  return out;
}

// ---- workspace
// ------------------------------------------------------------------------------------

std::filesystem::path native(std::string_view utf8) {
  return std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool workspace_dir(Bridge& b, std::string_view sub, std::string& dir, ToolOutcome& out) {
  dir = b.options().workspace;
  if (!sub.empty()) {
    dir.push_back('/');
    dir.append(sub);
  }
  std::error_code ec;
  std::filesystem::create_directories(native(dir), ec);
  if (ec) {
    fail(out, "cannot create the workspace directory " + dir + ": " + ec.message(),
         "Start engine-mcp with --workspace naming a directory it may write.");
    return false;
  }
  return true;
}

bool plain_name(std::string_view name) {
  if (name.empty() || name.size() > 100 || name.front() == '.') return false;
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.';
    if (!ok) return false;
  }
  return true;
}

// The base name a render tool writes under. A name the caller gives is used as given, so a
// "baseline" can be written again on purpose; a generated one is never a name whose result file
// already exists, so two captures in a row never overwrite each other.
bool output_name(const JsonValue& args, const std::string& dir, std::string_view stem,
                 std::string& name, ToolOutcome& out) {
  name = text_of(args, "name");
  if (!name.empty()) {
    if (!plain_name(name)) {
      fail(out, "name '" + name + "' is not a plain file name",
           "Use letters, digits, '-', '_' and '.', not starting with '.', or omit name.");
      return false;
    }
    return true;
  }
  for (u32 n = 1; n < 100000; ++n) {
    char candidate[64];
    std::snprintf(candidate, sizeof(candidate), "%.*s-%03u", static_cast<int>(stem.size()),
                  stem.data(), n);
    std::error_code ec;
    if (!std::filesystem::exists(native(dir + "/" + candidate + ".json"), ec)) {
      name = candidate;
      return true;
    }
  }
  fail(out, "no free name under " + dir, "Pass name, or clear out the workspace.");
  return false;
}

// Every file the bridge writes in its workspace is replaced by rename (`io::write_file_atomic`),
// never opened and truncated in place (roadmap T189): a link or a hard link someone left at the
// name is replaced, not written through to the file it leads to, and a reader sees the old file or
// the new one, never half of one. The directory is the caller's (`workspace_dir` makes it).
bool write_file(const std::string& path, std::string_view text, ToolOutcome& out) {
  const io::Status written = io::write_file_atomic(path, text);
  if (written == io::Status::PermissionDenied && io::exists(path)) {
    // The name is there and the rename over it was refused: on Windows, another program holds the
    // file open without sharing its deletion (a viewer, an editor). The file is replaced whole or
    // not at all, so it is left as it was; never written in place, which is the fault T189 closed.
    fail(out,
         "cannot replace " + path +
             ": permission denied; another program holds it open (or the file is read-only), "
             "and it was left as it was",
         "Close the program that has the file open, or name another output, and call again.");
    return false;
  }
  if (written != io::Status::Ok) {
    fail(out, "cannot write " + path + ": " + io::status_name(written),
         "Check that the workspace directory is writable.");
    return false;
  }
  return true;
}

bool write_json_file(const std::string& path, const JsonValue& value, ToolOutcome& out) {
  std::string text = write_json(value, JsonWriteOptions{.pretty = true});
  text.push_back('\n');
  return write_file(path, text, out);
}

void link(ToolOutcome& out, const std::string& uri, std::string name, std::string mime) {
  out.links.push_back(ToolOutcome::Link{uri, std::move(name), std::move(mime)});
}

std::string mime_of(std::string_view uri) {
  if (uri.ends_with(".png")) return "image/png";
  if (uri.ends_with(".json")) return "application/json";
  if (uri.ends_with(".jsonl")) return "application/jsonl";
  return "application/octet-stream";
}

// ---- attribution --------------------------------------------------------------------------------

// The attribution property of a mutating tool: engine.doc.Attribution as the host describes it,
// without the timestamp the host fills, with rationale required and the actor's default stated.
bool attribution_schema(Bridge& b, JsonValue& schema, std::string& error) {
  JsonValue apply;
  if (!b.schemas().params_schema("doc.apply", apply, error)) return false;
  if (!copy_prop(apply, schema, "attribution", error)) return false;
  JsonValue& a = *props(schema).find("attribution");
  drop(a, "timestamp_unix_ms");
  note(a, "actor",
       "Who is making the change. Defaults to '" + b.options().actor + "', the bridge's --actor.");
  // The role and the task have a default only when the bridge was started with one, and the
  // schema says so exactly then: a stated default is what the call will record.
  const BridgeOptions& o = b.options();
  std::string role = "The role the change is made in: environment, designer, qa, ...";
  if (!o.role.empty()) role += " Defaults to '" + o.role + "', the bridge's --role.";
  note(a, "role", role);
  std::string task = "The task id or short name the change belongs to.";
  if (!o.task.empty()) task += " Defaults to '" + o.task + "', the bridge's --task.";
  note(a, "task", task);
  note(a, "rationale",
       "Why the change is made, in a sentence. Required: a mutation without one "
       "is refused.");
  set_default(a, "actor", JsonValue(o.actor));
  if (!o.role.empty()) set_default(a, "role", JsonValue(o.role));
  if (!o.task.empty()) set_default(a, "task", JsonValue(o.task));
  JsonValue req = JsonValue::array();
  req.push_back(JsonValue("rationale"));
  a.set("required", std::move(req));
  a.set("description",
        JsonValue("Who made the change and why; recorded in the journal with the transaction "
                  "(plan 06 section 6.4)."));
  return true;
}

// The actor, the role and the task filled from --actor, --role and --task where the attribution
// leaves them out or blank. Under a role configuration the role is the bridge's, chosen when it
// was started: a call that names another is refused, since letting a model switch roles per call
// would make the configuration mean nothing (plan 06 §6.5).
bool fill_identity(Bridge& b, JsonValue& out, ToolOutcome& failure) {
  const BridgeOptions& o = b.options();
  const auto blank = [&](const char* key) {
    return text_of(out, key).find_first_not_of(" \t") == std::string::npos;
  };
  if (b.roles_loaded() && !b.role_name().empty() && !blank("role") &&
      text_of(out, "role") != b.role_name()) {
    fail(failure,
         "refused: this bridge runs in role '" + b.role_name() +
             "', and a call cannot name "
             "another ('" +
             text_of(out, "role") + "').",
         "Leave attribution.role out; the role configuration is chosen when the bridge is "
         "started (--role).");
    return false;
  }
  // A person's role is never forwarded, whatever the configuration: the host refuses it too, and
  // an agent's bridge is the cheapest place to say so.
  if (!blank("role") && b.is_human_role(text_of(out, "role"))) {
    fail(failure,
         "refused: role '" + text_of(out, "role") +
             "' is marked human in the host's roles file, and a bridge never calls as a person.",
         "Leave attribution.role out. A person closes their own review items over a credential "
         "the operator issued them.");
    return false;
  }
  if (blank("actor")) out.set("actor", JsonValue(o.actor));
  if (blank("role") && !b.role_name().empty()) out.set("role", JsonValue(b.role_name()));
  if (blank("role") && !o.role.empty()) out.set("role", JsonValue(o.role));
  if (blank("task") && !o.task.empty()) out.set("task", JsonValue(o.task));
  return true;
}

// The attribution a mutation is sent with: the caller's, with the actor, the role and the task
// filled from --actor, --role and --task where the caller left them out or blank, or a refusal
// that says what to add.
bool attribution(Bridge& b, const JsonValue& args, JsonValue& out, ToolOutcome& failure) {
  const JsonValue* given = args.find("attribution");
  if (given != nullptr && !given->is_object()) {
    fail(failure, "attribution must be an object",
         "Pass {\"rationale\": \"why\", \"task\": \"...\", \"role\": \"...\"}.");
    return false;
  }
  out = given != nullptr ? *given : JsonValue::object();
  std::string rationale = text_of(out, "rationale");
  while (!rationale.empty() && (rationale.back() == ' ' || rationale.back() == '\t'))
    rationale.pop_back();
  if (rationale.empty()) {
    fail(failure,
         "refused: this change has no rationale. Every transaction records who made it and why, "
         "and a change nobody can explain later cannot be reviewed or safely undone.",
         "Add attribution.rationale, one sentence saying why the change is made, and call "
         "again; attribution.task and attribution.role are worth filling too (actor defaults "
         "to '" +
             b.options().actor + "').");
    return false;
  }
  return fill_identity(b, out, failure);
}

// Sends commands as one doc.apply transaction and turns the ApplyResult into an outcome: a
// transaction that committed nothing is an error, with every diagnostic.
void commit(Bridge& b, const JsonValue& args, JsonValue commands, bool atomic, std::string what,
            ToolOutcome& out) {
  JsonValue attr;
  if (!attribution(b, args, attr, out)) return;
  JsonValue params = JsonValue::object();
  params.set("session", JsonValue(text_of(args, "session")));
  params.set("commands", std::move(commands));
  params.set("attribution", std::move(attr));
  params.set("atomic", JsonValue(atomic));
  const u64 transaction = uint_of(args, "transaction");
  if (transaction != 0) params.set("transaction", JsonValue(transaction));
  JsonValue r;
  if (!b.call("doc.apply", params, r, out)) return;
  std::string problems;
  const JsonValue* diagnostics = r.find("diagnostics");
  const usize count = diagnostics != nullptr ? diagnostics->size() : 0;
  for (usize i = 0; i < count; ++i) {
    problems +=
        "\n  " + text_of((*diagnostics)[i], "path") + ": " + text_of((*diagnostics)[i], "message");
  }
  if (transaction != 0) {
    // Staged, not committed: the transaction's commit is what lands it.
    if (uint_of(r, "applied") == 0) {
      fail(out,
           "Nothing was staged in transaction " + std::to_string(transaction) + ": " +
               std::to_string(count) + " problem(s)." + problems,
           "Fix what the diagnostics name; what the transaction already holds is unchanged.");
      out.data.set("result", r);
      return;
    }
    out.summary = what + ": staged in transaction " + std::to_string(transaction) + ", which now " +
                  "holds " + std::to_string(uint_of(r, "staged")) +
                  " command(s). Nothing is visible until commit lands them as one patch.";
    if (count > 0) out.summary += " Not staged:" + problems;
    out.data = r;
    return;
  }
  if (!bool_of(r, "committed")) {
    fail(out, "Nothing was committed: " + std::to_string(count) + " problem(s)." + problems,
         atomic ? "Fix what the diagnostics name. The transaction was atomic, so one failing "
                  "command rolled back all of them."
                : "Fix what the diagnostics name.");
    out.data.set("result", r);
    return;
  }
  out.summary = what + ": committed as journal patch " + std::to_string(uint_of(r, "patch_index")) +
                " (" + std::to_string(uint_of(r, "applied")) + " command(s) applied).";
  if (count > 0) out.summary += " Not applied:" + problems;
  out.data = r;
}

JsonValue command(const char* kind, std::string_view id) {
  JsonValue c = JsonValue::object();
  c.set("kind", JsonValue(kind));
  c.set("id", JsonValue(id));
  return c;
}

// ---- summaries ----------------------------------------------------------------------------------

std::string layers_text(const JsonValue& layers) {
  if (!layers.is_array() || layers.size() == 0) return "No layers.";
  std::string s = "Layers, weakest first:";
  for (usize i = 0; i < layers.size(); ++i) {
    const JsonValue& l = layers[i];
    s += (i == 0 ? " " : ", ") + text_of(l, "name") + " (" + text_of(l, "role") + ", " +
         std::to_string(uint_of(l, "records")) + " records";
    if (uint_of(l, "tiles") > 0) s += ", " + std::to_string(uint_of(l, "tiles")) + " tiles";
    if (bool_of(l, "is_edit")) s += ", edit layer";
    s += ")";
  }
  return s + ".";
}

std::string session_text(const JsonValue& info) {
  return "Session " + text_of(info, "session") + ": \"" + text_of(info, "name") + "\" at " +
         text_of(info, "path") + ". " +
         layers_text(info.find("layers") != nullptr ? *info.find("layers") : JsonValue()) +
         " Journal: " + std::to_string(uint_of(info, "journal_length")) +
         " patch(es), undo position " + std::to_string(uint_of(info, "undo_position")) + ".";
}

// ---- session tools
// --------------------------------------------------------------------------------

// Where a path the host resolves without a session starts (`protocol::client_base` with no session:
// `session.open`, `render.benchmark`'s camera path, `content.build`'s paths; protocol.md, "Where a
// relative path starts"). Never the directory engine-mcp started in, which the host does not know.
constexpr std::string_view k_host_relative_note =
    "A relative path starts at the host's own document (its --doc). A host engine-mcp starts has "
    "none unless --host-arg gives it one, so there a relative path is refused: name the place as "
    "<root>://<path> (workspace://, the bridge's workspace, is always a root of such a host) or as "
    "an absolute path under a root.";

bool schema_open_session(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("session.open", s, e)) return false;
  note(s, "path", k_host_relative_note);
  require(s, {"path"});
  return true;
}

void run_open_session(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.open", args, r, out)) return;
  out.summary = session_text(r);
  out.data = r;
}

bool schema_session_ref(Bridge& b, const char* method, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema(method, s, e)) return false;
  note(s, "session", "The session id open_session returned (\"s1\").");
  require(s, {"session"});
  return true;
}

bool schema_close_session(Bridge& b, JsonValue& s, std::string& e) {
  return schema_session_ref(b, "session.close", s, e);
}

void run_close_session(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.close", args, r, out)) return;
  // A close lets go of this client's hold (protocol.md, "Several clients, one host"): on a host
  // others use too, the session stays open for them.
  const JsonValue* closed = r.find("closed");
  out.summary = closed != nullptr && closed->is_bool() && !closed->as_bool()
                    ? "Let go of session " + text_of(r, "session") +
                          ": other clients of the host still hold it, so it stays open for them."
                    : "Closed session " + text_of(r, "session") +
                          ". Everything it committed is on disk; open_session opens it again.";
  out.data = r;
}

bool schema_list_sessions(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("session.list", s, e);
}

void run_list_sessions(Bridge& b, const JsonValue&, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.list", JsonValue(), r, out)) return;
  const JsonValue* list = r.find("sessions");
  const usize n = list != nullptr ? list->size() : 0;
  if (n == 0) {
    out.summary = "No open sessions; open_session opens one.";
  } else {
    out.summary = std::to_string(n) + " open session(s):";
    for (usize i = 0; i < n; ++i) {
      const JsonValue& s = (*list)[i];
      out.summary += "\n  " + text_of(s, "session") + " \"" + text_of(s, "name") + "\" at " +
                     text_of(s, "path");
    }
  }
  out.data = r;
}

// ---- layer tools
// ------------------------------------------------------------------------------------

bool schema_layers(Bridge& b, JsonValue& s, std::string& e) {
  return schema_session_ref(b, "doc.layers", s, e);
}

void run_layers_method(Bridge& b, const char* method, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call(method, args, r, out)) return;
  out.summary = layers_text(r.find("layers") != nullptr ? *r.find("layers") : JsonValue());
  out.data = r;
}

void run_layers(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_layers_method(b, "doc.layers", args, out);
}

bool schema_add_layer(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.add_layer", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "name", "The new layer's name, unique in the document.");
  require(s, {"session", "name"});
  return true;
}

void run_add_layer(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_layers_method(b, "doc.add_layer", args, out);
}

bool schema_set_edit_layer(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.set_edit_layer", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "layer", "The layer's name; layers lists them.");
  require(s, {"session", "layer"});
  return true;
}

void run_set_edit_layer(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_layers_method(b, "doc.set_edit_layer", args, out);
}

// ---- reading objects
// ------------------------------------------------------------------------------

constexpr u32 k_objects_default = 50;
constexpr u32 k_objects_max = 500;

JsonValue detail_prop(const char* summary_means, const char* default_value) {
  JsonValue d = prop("string", std::string("\"full\" or \"summary\": ") + summary_means);
  JsonValue values = JsonValue::array();
  values.push_back(JsonValue("full"));
  values.push_back(JsonValue("summary"));
  d.set("enum", std::move(values));
  d.set("default", JsonValue(default_value));
  return d;
}

bool read_detail(const JsonValue& args, const char* fallback, bool& summary, ToolOutcome& out) {
  const std::string detail = text_of(args, "detail", fallback);
  if (detail != "full" && detail != "summary") {
    fail(out, "detail must be \"full\" or \"summary\"; got '" + detail + "'", "");
    return false;
  }
  summary = detail == "summary";
  return true;
}

bool schema_objects(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.objects", s, e)) return false;
  drop(s, "offset");
  drop(s, "limit");
  note(s, "session", "The session id open_session returned.");
  note(s, "type", "list_schema lists the types.");
  page_schema(s, k_objects_default, k_objects_max, "objects");
  props(s).set(
      "detail",
      detail_prop("summary gives ids, types, parents and property names without values.", "full"));
  require(s, {"session"});
  return true;
}

void run_objects(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  Page page;
  bool summary = false;
  if (!read_page(args, k_objects_default, k_objects_max, page, out)) return;
  if (!read_detail(args, "full", summary, out)) return;
  // The protocol pages this one itself; the bridge's cursor is its offset.
  JsonValue params = without(args, {"cursor", "detail", "limit"});
  params.set("offset", JsonValue(page.offset));
  params.set("limit", JsonValue(page.limit));
  JsonValue r;
  if (!b.call("doc.objects", params, r, out)) return;
  JsonValue objects = r.find("objects") != nullptr ? *r.find("objects") : JsonValue::array();
  if (summary) {
    for (usize i = 0; i < objects.size(); ++i) {
      JsonValue& o = objects[i];
      JsonValue names = JsonValue::array();
      if (const JsonValue* p = o.find("properties"); p != nullptr && p->is_object()) {
        for (u32 k = 0; k < p->as_object().size(); ++k)
          names.push_back(JsonValue(p->as_object().key_at(k)));
      }
      o.as_object().erase(std::string_view("properties"));
      o.set("property_names", std::move(names));
    }
  }
  const u64 total = uint_of(r, "total");
  out.data = JsonValue::object();
  out.data.set("objects", objects);
  finish_page(out.data, page.offset, objects.size(), total);
  out.summary = "Objects " + range_text(page.offset, objects.size(), total) + ".";
  if (out.data.contains("next_cursor")) {
    out.summary += " More: pass cursor \"" + text_of(out.data, "next_cursor") + "\".";
  }
}

bool schema_get(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.get", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "id", "The object's id; objects lists them.");
  require(s, {"session", "id"});
  return true;
}

void run_get(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.get", args, r, out)) return;
  const JsonValue* p = r.find("properties");
  const std::string parent = text_of(r, "parent");
  const bool root = parent.find_first_not_of('0') == std::string::npos;
  out.summary = text_of(r, "type") + " " + text_of(r, "id") +
                (root ? std::string(" at the root") : ", parent " + parent) +
                ", defined in layer " + text_of(r, "defining_layer") + ", " +
                std::to_string(p != nullptr ? p->size() : 0) + " propert" +
                ((p != nullptr && p->size() == 1) ? "y." : "ies.");
  out.data = r;
}

// ---- mutations ----------------------------------------------------------------------------------

// The session and attribution every single-command mutation takes, and the Command fields it
// exposes, all as the host describes them.
bool mutation_schema(Bridge& b, JsonValue& s, std::initializer_list<const char*> command_fields,
                     std::string& e) {
  JsonValue apply;
  JsonValue cmd;
  if (!b.schemas().params_schema("doc.apply", apply, e)) return false;
  if (!b.schemas().type_schema("engine.doc.Command", cmd, e)) return false;
  s = object_schema();
  if (!copy_prop(apply, s, "session", e)) return false;
  note(s, "session", "The session id open_session returned.");
  for (const char* f : command_fields) {
    if (!copy_prop(cmd, s, f, e)) return false;
  }
  if (!copy_prop(apply, s, "transaction", e)) return false;
  note(s, "transaction",
       "An open transaction's id (begin_transaction): the change is staged there and lands with "
       "the rest at commit. Omit it to commit the change at once.");
  return attribution_schema(b, s, e);
}

bool schema_create_object(Bridge& b, JsonValue& s, std::string& e) {
  if (!mutation_schema(b, s, {"id", "type", "parent"}, e)) return false;
  JsonValue cmd;
  if (!b.schemas().type_schema("engine.doc.Command", cmd, e)) return false;
  if (!copy_prop(cmd, s, "value", e, "properties")) return false;
  note(s, "id",
       "The new object's id, 32 hex digits. Omit it and the bridge generates one and "
       "returns it.");
  note(s, "type",
       "The object's qualified schema type, e.g. engine.content.AssetProvenance; "
       "list_schema lists them and describe explains one.");
  note(s, "parent", "The parent object's id. Omit it for a root object.");
  props(s).find("properties")->set("type", JsonValue("object"));
  note(s, "properties", "Initial property values, keyed by field name of the type.");
  require(s, {"session", "type", "attribution"});
  return true;
}

void run_create_object(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string id = text_of(args, "id");
  if (id.empty()) {
    char hex[Id128::k_hex_length + 1];
    Id128::generate().to_hex(hex);
    id = hex;
  }
  JsonValue c = command("CreateObject", id);
  c.set("type", JsonValue(text_of(args, "type")));
  if (const JsonValue* parent = args.find("parent"); parent != nullptr) c.set("parent", *parent);
  if (const JsonValue* value = args.find("properties"); value != nullptr) c.set("value", *value);
  JsonValue commands = JsonValue::array();
  commands.push_back(std::move(c));
  commit(b, args, std::move(commands), true, "Created " + text_of(args, "type") + " " + id, out);
  if (!out.error) out.data.set("id", JsonValue(id));
}

bool schema_set_property(Bridge& b, JsonValue& s, std::string& e) {
  if (!mutation_schema(b, s, {"id", "name", "value"}, e)) return false;
  note(s, "id", "The object's id.");
  note(s, "name", "The property's name: a field of the object's type (describe lists them).");
  note(s, "value", "The new value, as JSON of the field's type.");
  require(s, {"session", "id", "name", "value", "attribution"});
  return true;
}

void run_set_property(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const std::string id = text_of(args, "id");
  JsonValue c = command("SetProperty", id);
  c.set("name", JsonValue(text_of(args, "name")));
  c.set("value", args.find("value") != nullptr ? *args.find("value") : JsonValue());
  JsonValue commands = JsonValue::array();
  commands.push_back(std::move(c));
  commit(b, args, std::move(commands), true, "Set " + text_of(args, "name") + " of " + id, out);
}

bool schema_reparent(Bridge& b, JsonValue& s, std::string& e) {
  if (!mutation_schema(b, s, {"id", "parent"}, e)) return false;
  note(s, "id", "The object to move.");
  note(s, "parent", "The new parent's id. Omit it to make the object a root.");
  require(s, {"session", "id", "attribution"});
  return true;
}

void run_reparent(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const std::string id = text_of(args, "id");
  JsonValue c = command("SetParent", id);
  if (const JsonValue* parent = args.find("parent"); parent != nullptr) c.set("parent", *parent);
  JsonValue commands = JsonValue::array();
  commands.push_back(std::move(c));
  const std::string parent = text_of(args, "parent");
  commit(b, args, std::move(commands), true,
         "Moved " + id + (parent.empty() ? std::string(" to the root") : " under " + parent), out);
}

bool schema_delete_object(Bridge& b, JsonValue& s, std::string& e) {
  if (!mutation_schema(b, s, {"id"}, e)) return false;
  note(s, "id", "The object to delete.");
  require(s, {"session", "id", "attribution"});
  return true;
}

void run_delete_object(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const std::string id = text_of(args, "id");
  JsonValue commands = JsonValue::array();
  commands.push_back(command("DeleteObject", id));
  commit(b, args, std::move(commands), true, "Deleted " + id, out);
}

bool schema_apply(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.apply", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "commands", "Applied in order to the edit layer, as one transaction.");
  drop(s, "attribution");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "commands", "attribution"});
  return true;
}

void run_apply(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const JsonValue* commands = args.find("commands");
  if (commands == nullptr || !commands->is_array() || commands->size() == 0) {
    fail(out, "commands must be a non-empty array",
         "Each command is {\"kind\": \"SetProperty\", \"id\": \"...\", \"name\": \"...\", "
         "\"value\": ...}; the kind enum in the input schema says which fields each kind reads.");
    return;
  }
  const u64 n = commands->size();
  commit(b, args, *commands, bool_of(args, "atomic", true),
         "Applied a transaction of " + std::to_string(n) + " command(s)", out);
}

// ---- undo, redo, journal
// ----------------------------------------------------------------------------

bool schema_step(Bridge& b, const char* method, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema(method, s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  require(s, {"session"});
  return true;
}

bool schema_undo(Bridge& b, JsonValue& s, std::string& e) {
  return schema_step(b, "doc.undo", s, e);
}
bool schema_redo(Bridge& b, JsonValue& s, std::string& e) {
  return schema_step(b, "doc.redo", s, e);
}

void run_step(Bridge& b, const char* method, const char* verb, const JsonValue& args,
              ToolOutcome& out) {
  JsonValue r;
  if (!b.call(method, args, r, out)) return;
  const u64 stepped = uint_of(r, "stepped");
  out.summary = stepped == 0 ? std::string("Nothing to ") + (verb[0] == 'U' ? "undo" : "redo") + "."
                             : std::string(verb) + " " + std::to_string(stepped) + " patch(es).";
  out.summary += " Journal position " + std::to_string(uint_of(r, "position")) + ".";
  out.data = r;
}

void run_undo(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_step(b, "doc.undo", "Undid", args, out);
}
void run_redo(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_step(b, "doc.redo", "Redid", args, out);
}

constexpr u32 k_journal_default = 20;
constexpr u32 k_journal_max = 200;

bool schema_journal(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.journal", s, e)) return false;
  drop(s, "offset");
  drop(s, "limit");
  note(s, "session", "The session id open_session returned.");
  page_schema(s, k_journal_default, k_journal_max, "patches");
  props(s).set("detail", detail_prop("summary gives each patch's layer, attribution and command "
                                     "counts; full adds the forward and inverse commands.",
                                     "summary"));
  require(s, {"session"});
  return true;
}

void run_journal(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  Page page;
  bool summary = true;
  if (!read_page(args, k_journal_default, k_journal_max, page, out)) return;
  if (!read_detail(args, "summary", summary, out)) return;
  JsonValue params = without(args, {"cursor", "detail", "limit"});
  params.set("offset", JsonValue(page.offset));
  params.set("limit", JsonValue(page.limit));
  JsonValue r;
  if (!b.call("doc.journal", params, r, out)) return;
  JsonValue patches = JsonValue::array();
  if (const JsonValue* list = r.find("patches"); list != nullptr) {
    for (usize i = 0; i < list->size(); ++i) {
      JsonValue p = (*list)[i];
      p.set("index", JsonValue(static_cast<u64>(page.offset + i)));
      if (summary) {
        const JsonValue* forward = p.find("forward");
        const JsonValue* inverse = p.find("inverse");
        p.set("forward_commands", JsonValue(static_cast<u64>(forward ? forward->size() : 0)));
        p.set("inverse_commands", JsonValue(static_cast<u64>(inverse ? inverse->size() : 0)));
        p.as_object().erase(std::string_view("forward"));
        p.as_object().erase(std::string_view("inverse"));
      }
      patches.push_back(std::move(p));
    }
  }
  const u64 total = uint_of(r, "total");
  out.data = JsonValue::object();
  out.data.set("patches", patches);
  out.data.set("position", JsonValue(uint_of(r, "position")));
  finish_page(out.data, page.offset, patches.size(), total);
  // Said as what an agent acts on: nothing yet, all applied, or how many an undo left to redo.
  const u64 position = uint_of(r, "position");
  if (total == 0) {
    out.summary = "The journal is empty: nothing has been committed.";
  } else {
    out.summary = "Journal patches " + range_text(page.offset, patches.size(), total) +
                  (position >= total
                       ? ", all applied."
                       : "; the first " + std::to_string(position) + " are applied and the last " +
                             std::to_string(total - position) + " were undone and can be redone.");
  }
}

// ---- diff, merge, validate
// ------------------------------------------------------------------------

constexpr u32 k_list_default = 100;
constexpr u32 k_list_max = 1000;

// Pages an array the protocol returns whole: the bridge's cursor over what one call answered.
void page_array(const JsonValue& all, const Page& page, const char* key, JsonValue& data) {
  JsonValue items = JsonValue::array();
  const u64 total = all.is_array() ? all.size() : 0;
  for (u64 i = page.offset; i < total && items.size() < page.limit; ++i)
    items.push_back(all[static_cast<usize>(i)]);
  const u64 returned = items.size();
  data.set(key, std::move(items));
  finish_page(data, page.offset, returned, total);
}

bool schema_diff(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.diff", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "from_layer", "The layer the commands start from.");
  note(s, "to_layer", "The layer the commands would produce.");
  page_schema(s, k_list_default, k_list_max, "commands");
  require(s, {"session", "from_layer", "to_layer"});
  return true;
}

// How many lines of the host's summary the tool's first line carries; the rest are in the data.
constexpr u32 k_diff_lines = 8;

// A layer's name as the first line writes it, by the rule the host's summary writes a type by
// (domain/protocol/src/diff_summary.h): bare when it is all letters, digits, `_` and `.`, else a
// JSON string, so that a name cannot pose as the tool's words.
std::string layer_word(const std::string& name) {
  for (const char c : name) {
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    if (!letter && !digit && c != '_' && c != '.')
      return write_json(JsonValue(name), JsonWriteOptions{.pretty = false});
  }
  return name;
}

// The first lines of a text, joined into one, and how many more there are. The host escapes a line
// end an author wrote and keeps their words in quotes, so every line, and every "; " outside
// quotes, is the summary's own.
std::string first_lines(std::string_view text, u32 most) {
  std::string joined;
  u32 lines = 0;
  while (!text.empty()) {
    const usize end = text.find('\n');
    if (lines < most) {
      if (lines > 0) joined += "; ";
      joined += text.substr(0, end);
    }
    ++lines;
    if (end == std::string_view::npos) break;
    text.remove_prefix(end + 1);
  }
  if (lines > most) joined += "; and " + std::to_string(lines - most) + " more in data.summary";
  return joined;
}

void run_diff(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  Page page;
  if (!read_page(args, k_list_default, k_list_max, page, out)) return;
  JsonValue r;
  if (!b.call("doc.diff", without(args, {"cursor", "limit"}), r, out)) return;
  const JsonValue all = r.find("commands") != nullptr ? *r.find("commands") : JsonValue::array();
  const JsonValue* said = r.find("summary");
  JsonValue summary = said != nullptr && said->is_object() ? *said : JsonValue::object();
  // The first line is the host's words and the same on every page; what the page holds is said on
  // a line of its own.
  const std::string words = text_of(summary, "text");
  out.summary = "From " + layer_word(text_of(args, "from_layer")) + " to " +
                layer_word(text_of(args, "to_layer")) + ", layer against layer: " +
                (words.empty() ? "the host gave no summary" : first_lines(words, k_diff_lines)) +
                ".";
  // The words are made from the groups and the changes, which are here whole.
  summary.as_object().erase(std::string_view("text"));
  out.data = JsonValue::object();
  out.data.set("summary", std::move(summary));
  page_array(all, page, "commands", out.data);
  const u64 total = all.size();
  if (total == 0) return;
  out.summary += "\nCommands " +
                 range_text(page.offset, out.data.find("commands")->size(), total) +
                 (out.data.contains("next_cursor")
                      ? "; more: pass cursor \"" + text_of(out.data, "next_cursor") + "\"."
                      : std::string("."));
}

bool schema_merge(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.merge", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  require(s, {"session", "base_layer", "ours_layer", "theirs_layer", "output_layer"});
  return true;
}

void run_merge(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.merge", args, r, out)) return;
  const JsonValue* conflicts = r.find("conflicts");
  const u64 n = conflicts != nullptr ? conflicts->size() : 0;
  out.summary = "Merged " + text_of(args, "ours_layer") + " and " + text_of(args, "theirs_layer") +
                " over " + text_of(args, "base_layer") + " into " + text_of(args, "output_layer") +
                ": " + std::to_string(uint_of(r, "applied_ours")) + " change(s) from ours, " +
                std::to_string(uint_of(r, "applied_theirs")) + " from theirs, " +
                std::to_string(n) + " conflict(s).";
  out.summary += bool_of(r, "committed")
                     ? " Committed as journal patch " + std::to_string(uint_of(r, "patch_index")) +
                           "; undo reverts it."
                     : " Nothing changed, so nothing was committed.";
  out.data = r;
}

bool schema_validate(Bridge& b, JsonValue& s, std::string& e) {
  if (!schema_session_ref(b, "doc.validate", s, e)) return false;
  page_schema(s, k_list_default, k_list_max, "diagnostics");
  return true;
}

void run_validate(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  Page page;
  if (!read_page(args, k_list_default, k_list_max, page, out)) return;
  JsonValue r;
  if (!b.call("doc.validate", without(args, {"cursor", "limit"}), r, out)) return;
  const JsonValue all =
      r.find("diagnostics") != nullptr ? *r.find("diagnostics") : JsonValue::array();
  out.data = JsonValue::object();
  out.data.set("ok", JsonValue(bool_of(r, "ok")));
  page_array(all, page, "diagnostics", out.data);
  out.summary =
      bool_of(r, "ok")
          ? "The document is valid."
          : std::to_string(all.size()) + " problem(s); showing " +
                range_text(page.offset, out.data.find("diagnostics")->size(), all.size()) + ".";
}

// ---- schema discovery
// ----------------------------------------------------------------------------

// Which tools call which protocol methods, for list_schema's catalogue.
JsonValue tools_calling(std::string_view method) {
  JsonValue names = JsonValue::array();
  for (const ToolDef& t : tool_table()) {
    std::string_view m = t.methods;
    while (!m.empty()) {
      const usize space = m.find(' ');
      if (m.substr(0, space) == method) {
        names.push_back(JsonValue(t.name));
        break;
      }
      if (space == std::string_view::npos) break;
      m.remove_prefix(space + 1);
    }
  }
  return names;
}

bool schema_describe(Bridge& b, JsonValue& s, std::string& e) {
  JsonValue described;
  if (!b.schemas().params_schema("schema.describe", described, e)) return false;
  s = object_schema();
  if (!copy_prop(described, s, "type", e)) return false;
  note(s, "type", "A qualified schema type, e.g. engine.doc.Command; list_schema lists them.");
  props(s).set("method", prop("string",
                              "A protocol method, e.g. doc.apply: its documentation and "
                              "its parameter and result types, described."));
  return true;
}

void run_describe(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const std::string type = text_of(args, "type");
  const std::string method = text_of(args, "method");
  if (type.empty() == method.empty()) {
    fail(out, "describe takes one of `type` and `method`",
         "type is a schema type such as engine.doc.Command; method is a protocol method such as "
         "doc.apply.");
    return;
  }
  const auto describe_one = [&](const std::string& name, JsonValue& d) {
    JsonValue params = JsonValue::object();
    params.set("type", JsonValue(name));
    JsonValue r;
    if (!b.call("schema.describe", params, r, out)) return false;
    d = r.find("description") != nullptr ? *r.find("description") : JsonValue();
    return true;
  };
  if (!type.empty()) {
    JsonValue d;
    if (!describe_one(type, d)) return;
    const JsonValue* fields = d.find("fields");
    const JsonValue* values = d.find("values");
    out.summary =
        type + ": " + text_of(d, "kind") + " version " + std::to_string(uint_of(d, "version")) +
        ", " +
        (fields != nullptr ? std::to_string(fields->size()) + " field(s)."
                           : std::to_string(values != nullptr ? values->size() : 0) + " value(s).");
    out.data = JsonValue::object();
    out.data.set("type", std::move(d));
    return;
  }
  const SchemaGen::Method* m = b.schemas().method(method);
  if (m == nullptr) {
    fail(out, "the host has no method " + method,
         "list_schema lists every method with the tools that call it.");
    return;
  }
  out.data = JsonValue::object();
  out.data.set("method", JsonValue(m->name));
  out.data.set("doc", JsonValue(m->doc));
  out.data.set("params_type", JsonValue(m->params_type));
  out.data.set("result_type", JsonValue(m->result_type));
  out.data.set("tools", tools_calling(m->name));
  JsonValue d;
  if (!m->params_type.empty()) {
    if (!describe_one(m->params_type, d)) return;
    out.data.set("params", std::move(d));
  }
  if (!m->result_type.empty()) {
    if (!describe_one(m->result_type, d)) return;
    out.data.set("result", std::move(d));
  }
  out.summary = m->name + ": " + m->doc + " Params " +
                (m->params_type.empty() ? std::string("none") : m->params_type) + ", result " +
                m->result_type + ".";
}

constexpr u32 k_types_default = 200;
constexpr u32 k_types_max = 1000;

bool schema_list_schema(Bridge&, JsonValue& s, std::string&) {
  s = object_schema();
  props(s).set("namespace",
               prop("string",
                    "Only types whose qualified name starts with this, e.g. engine.doc "
                    "or engine.content. Omit it for every type."));
  // No "default" member: the default depends on namespace, which a schema cannot say. The
  // catalogue is 30 KB with its documentation, and an agent narrowing the types to a namespace
  // was paying for it on every call (tools/mcp-check.ps1, 2026-10-10).
  props(s).set("methods", prop("boolean",
                               "Also list the protocol's methods, with the tools that call each "
                               "one (about 30 KB). Defaults to true when namespace is omitted "
                               "and false when it is given."));
  page_schema(s, k_types_default, k_types_max, "types");
  return true;
}

void run_list_schema(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  Page page;
  if (!read_page(args, k_types_default, k_types_max, page, out)) return;
  JsonValue r;
  if (!b.call("schema.types", JsonValue(), r, out)) return;
  const std::string ns = text_of(args, "namespace");
  JsonValue matching = JsonValue::array();
  if (const JsonValue* types = r.find("types"); types != nullptr) {
    for (usize i = 0; i < types->size(); ++i) {
      std::string_view name;
      if ((*types)[i].get_string(name) && name.starts_with(ns)) matching.push_back((*types)[i]);
    }
  }
  out.data = JsonValue::object();
  page_array(matching, page, "types", out.data);
  const u64 total = matching.size();
  out.summary = std::to_string(total) + " schema type(s)" +
                (ns.empty() ? std::string() : " under " + ns) + "; showing " +
                range_text(page.offset, out.data.find("types")->size(), total) + ".";
  if (bool_of(args, "methods", ns.empty())) {
    JsonValue methods = JsonValue::array();
    for (const SchemaGen::Method& m : b.schemas().methods()) {
      JsonValue o = JsonValue::object();
      o.set("name", JsonValue(m.name));
      o.set("doc", JsonValue(m.doc));
      o.set("params_type", JsonValue(m.params_type));
      o.set("result_type", JsonValue(m.result_type));
      o.set("tools", tools_calling(m.name));
      methods.push_back(std::move(o));
    }
    out.summary += " " + std::to_string(methods.size()) + " protocol method(s).";
    out.data.set("methods", std::move(methods));
  }
}

// ---- rendering
// -------------------------------------------------------------------------------------

// `scene` and `load`, which every tool that renders a loaded scene takes.
bool scene_schema(Bridge& b, JsonValue& s, std::string& e) {
  note(s, "scene",
       "A scene id an earlier capture, benchmark or evaluate returned (\"scene1\"). Omit it and "
       "give load instead. Scene ids live until unload releases them or the host exits; scenes "
       "lists them.");
  JsonValue load;
  if (!b.schemas().params_schema("render.load", load, e)) return false;
  load.set("description",
           JsonValue("What to render, loaded now and kept by the host: exactly one of mesh (a "
                     "glTF, GLB or .clusters file) and scene (a scene file), or neither for a "
                     "procedural scene. The same load twice is loaded once. settings are the "
                     "renderer's knobs, spelled as engine-view's flags."));
  props(s).set("load", std::move(load));
  return true;
}

void scene_data(ToolOutcome& out, const std::string& scene, const JsonValue& info, bool reused) {
  out.data.set("scene", JsonValue(scene));
  if (!info.is_null()) {
    JsonValue loaded = info;
    loaded.set("reused", JsonValue(reused));
    out.data.set("loaded", std::move(loaded));
  }
}

std::string scene_text(const std::string& scene, const JsonValue& info, bool reused) {
  if (info.is_null()) return "Scene " + scene + ".";
  return std::string(reused ? "Reused" : "Loaded") + " scene " + scene + " (" +
         std::to_string(uint_of(info, "instances")) + " instance(s), " +
         std::to_string(uint_of(info, "triangles")) + " triangles, " +
         std::to_string(uint_of(info, "clusters")) + " clusters; raster " +
         text_of(info, "raster") + ", shadows " + text_of(info, "shadows") + ", on " +
         text_of(info, "adapter") + ").";
}

// Files a result names by channel, as links and as a URI map.
void add_files(ToolOutcome& out, const JsonValue& files, std::string_view name) {
  if (!files.is_object()) return;
  for (u32 i = 0; i < files.as_object().size(); ++i) {
    std::string_view uri;
    if (!files.as_object().value_at(i).get_string(uri)) continue;
    link(out, std::string(uri), std::string(name) + " " + files.as_object().key_at(i),
         mime_of(uri));
  }
}

std::string files_text(const JsonValue& files) {
  std::string s;
  if (!files.is_object()) return s;
  for (u32 i = 0; i < files.as_object().size(); ++i) {
    std::string_view uri;
    if (!files.as_object().value_at(i).get_string(uri)) continue;
    s += "\n  " + files.as_object().key_at(i) + ": " + std::string(uri);
  }
  return s;
}

bool schema_capture(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("render.capture", s, e)) return false;
  drop(s, "out_dir");
  if (!scene_schema(b, s, e)) return false;
  note(s, "name",
       "Files land in <workspace>/captures. Omitted, the bridge picks capture-NNN, the "
       "first number not yet used there.");
  return true;
}

void run_capture(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string scene;
  JsonValue info;
  bool reused = false;
  if (!b.scene_for(args, scene, info, reused, out)) return;
  std::string dir;
  std::string name;
  if (!workspace_dir(b, "captures", dir, out)) return;
  if (!output_name(args, dir, "capture", name, out)) return;
  JsonValue params = without(args, {"load", "name"});
  params.set("scene", JsonValue(scene));
  params.set("out_dir", JsonValue(dir));
  params.set("name", JsonValue(name));
  JsonValue r;
  if (!b.call("render.capture", params, r, out)) return;
  const std::string result_path = dir + "/" + name + ".json";
  if (!write_json_file(result_path, r, out)) return;

  JsonValue files = r.find("files") != nullptr ? *r.find("files") : JsonValue::object();
  files.set("result", JsonValue(file_uri(result_path)));
  const JsonValue* stats = r.find("stats");
  const u64 width = uint_of(r, "width");
  const u64 height = uint_of(r, "height");
  const u64 covered = uint_of(r, "covered");
  out.data = JsonValue::object();
  scene_data(out, scene, info, reused);
  out.data.set("name", JsonValue(name));
  out.data.set("width", JsonValue(width));
  out.data.set("height", JsonValue(height));
  out.data.set("covered", JsonValue(covered));
  // The f64 position the frame was drawn from, as the host wrote it (T242): what the points of
  // `position_from_eye` are added to, so an agent that reads them needs no second file.
  if (const JsonValue* eye = r.find("eye"); eye != nullptr) out.data.set("eye", *eye);
  out.data.set("integrator", JsonValue(text_of(r, "integrator", "realtime")));
  if (stats != nullptr) {
    out.data.set("visible_pairs", JsonValue(uint_of(*stats, "visible_pairs")));
    out.data.set("shadow_casters", JsonValue(uint_of(*stats, "shadow_casters")));
  }
  if (text_of(r, "integrator") == "reference") {
    out.data.set("samples", JsonValue(uint_of(r, "samples")));
    out.data.set("seconds", JsonValue(real_of(r, "seconds")));
  }
  out.data.set("files", files);
  const f64 pixels = static_cast<f64>(width * height);
  out.summary = scene_text(scene, info, reused) + " Captured " + std::to_string(width) + "x" +
                std::to_string(height) + " as " + name + ": " +
                (stats != nullptr ? std::to_string(uint_of(*stats, "visible_pairs")) : "?") +
                " visible cluster pairs, " +
                fixed(pixels > 0 ? 100.0 * static_cast<f64>(covered) / pixels : 0.0, 1) +
                "% of pixels covered. Files (read them with your own tools):" + files_text(files);
  add_files(out, files, name);
}

// "Measured beside other work" when the harness's thresholds say so (docs/subsystems/bench.md):
// others above 10% of the CPU or the GPU above 20% busy at either end of the run.
std::string machine_text(const JsonValue& result) {
  const JsonValue* span = result.find("machine_state");
  if (span == nullptr || !span->is_object()) return {};
  bool busy = false;
  bool measured = false;
  for (const char* end : {"start", "end"}) {
    const JsonValue* m = span->find(end);
    if (m == nullptr) continue;
    const JsonValue* cpu = m->find("cpu_others_pct");
    const JsonValue* gpu = m->find("gpu_util_pct");
    f64 v = 0.0;
    if (cpu != nullptr && cpu->get_f64(v)) {
      measured = true;
      busy = busy || v > 10.0;
    }
    if (gpu != nullptr && gpu->get_f64(v)) {
      measured = true;
      busy = busy || v > 20.0;
    }
  }
  if (!measured) return " The machine's load could not be measured.";
  return busy ? " Other work was running on the machine (see machine_state): these numbers are "
                "upper bounds, not costs."
              : " The machine was quiet.";
}

bool schema_benchmark(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("render.benchmark", s, e)) return false;
  if (!scene_schema(b, s, e)) return false;
  props(s).set("name", prop("string",
                            "Base name of the files in <workspace>/benchmarks. "
                            "Omitted, the bridge picks benchmark-NNN."));
  note(s, "camera_path",
       std::string("With a path file, the flythrough summary is also written as <name>.jsonl. ") +
           std::string(k_host_relative_note));
  return true;
}

void run_benchmark(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string scene;
  JsonValue info;
  bool reused = false;
  if (!b.scene_for(args, scene, info, reused, out)) return;
  std::string dir;
  std::string name;
  if (!workspace_dir(b, "benchmarks", dir, out)) return;
  if (!output_name(args, dir, "benchmark", name, out)) return;
  JsonValue params = without(args, {"load", "name"});
  params.set("scene", JsonValue(scene));
  JsonValue r;
  if (!b.call("render.benchmark", params, r, out)) return;
  const std::string result_path = dir + "/" + name + ".json";
  if (!write_json_file(result_path, r, out)) return;
  JsonValue files = JsonValue::object();
  files.set("result", JsonValue(file_uri(result_path)));
  const JsonValue* flythrough = r.find("flythrough");
  if (flythrough != nullptr && flythrough->is_object()) {
    // The same last line engine-view's --benchmark file ends with, so one reader serves both.
    const std::string jsonl_path = dir + "/" + name + ".jsonl";
    std::string line = write_json(*flythrough, JsonWriteOptions{.pretty = false});
    line.push_back('\n');
    if (!write_file(jsonl_path, line, out)) return;
    files.set("flythrough", JsonValue(file_uri(jsonl_path)));
  }

  const JsonValue* stats = r.find("stats");
  const JsonValue* gpu = stats != nullptr ? stats->find("gpu_ms") : nullptr;
  out.data = JsonValue::object();
  scene_data(out, scene, info, reused);
  out.data.set("name", JsonValue(name));
  out.data.set("width", JsonValue(uint_of(r, "width")));
  out.data.set("height", JsonValue(uint_of(r, "height")));
  out.data.set("raster", JsonValue(text_of(r, "raster")));
  out.data.set("shadows", JsonValue(text_of(r, "shadows")));
  out.data.set("seconds", JsonValue(real_of(r, "seconds")));
  if (stats != nullptr) {
    out.data.set("frames", JsonValue(uint_of(*stats, "frames")));
    out.data.set("cpu_ms_per_frame", JsonValue(real_of(*stats, "cpu_ms_per_frame")));
    out.data.set("visible_pairs", JsonValue(uint_of(*stats, "visible_pairs")));
    if (gpu != nullptr) out.data.set("gpu_ms", *gpu);
  }
  if (const JsonValue* m = r.find("machine_state"); m != nullptr) out.data.set("machine_state", *m);
  if (flythrough != nullptr && flythrough->is_object()) {
    JsonValue f = JsonValue::object();
    // `reconstruction` and `reconstructed` with them (ADR-0064): a run that was not a native
    // measurement has a null `gpu_ms`, and its client has to see why and where the times went.
    for (const char* key : {"frames", "repeats", "deterministic", "gpu_ms", "visible_pairs",
                            "reconstruction", "reconstructed"}) {
      if (const JsonValue* v = flythrough->find(key); v != nullptr) f.set(key, *v);
    }
    out.data.set("flythrough", std::move(f));
  }
  out.data.set("files", files);

  std::string passes;
  if (gpu != nullptr && gpu->is_object()) {
    for (const char* pass : {"cull", "hw", "sw", "hiz", "resolve", "rt", "deform", "trace"}) {
      const f64 ms = real_of(*gpu, pass);
      if (ms > 0.0) passes += std::string(passes.empty() ? "" : ", ") + pass + " " + fixed(ms, 3);
    }
  }
  out.summary = scene_text(scene, info, reused) + " Benchmarked " +
                std::to_string(uint_of(r, "width")) + "x" + std::to_string(uint_of(r, "height")) +
                ", " + (stats != nullptr ? std::to_string(uint_of(*stats, "frames")) : "?") +
                " frames: GPU " + (gpu != nullptr ? fixed(real_of(*gpu, "total"), 3) : "?") +
                " ms a frame" + (passes.empty() ? "" : " (" + passes + ")") + ", CPU " +
                (stats != nullptr ? fixed(real_of(*stats, "cpu_ms_per_frame"), 3) : "?") +
                " ms a frame, " +
                (stats != nullptr ? std::to_string(uint_of(*stats, "visible_pairs")) : "?") +
                " visible cluster pairs." + machine_text(r) + " Files:" + files_text(files);
  add_files(out, files, name);
}

bool schema_compare(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("render.compare", s, e)) return false;
  drop(s, "flip_out");
  note(s, "a", "An image path, or a file:// URI another tool returned.");
  note(s, "b", "The image to compare against, the same way.");
  JsonValue heatmap = prop("boolean",
                           "Write the per-pixel FLIP error as a heat map PNG into "
                           "<workspace>/compares.");
  heatmap.set("default", JsonValue(true));
  props(s).set("heatmap", std::move(heatmap));
  props(s).set("name", prop("string",
                            "Base name of the files in <workspace>/compares. Omitted, "
                            "the bridge picks compare-NNN."));
  require(s, {"a", "b"});
  return true;
}

std::string metrics_text(const JsonValue& m) {
  if (bool_of(m, "identical")) return "identical images (FLIP 0, SSIM 1)";
  const JsonValue* psnr = m.find("psnr");
  f64 p = 0.0;
  return "FLIP mean " + fixed(real_of(m, "flip_mean"), 4) + " (p95 " +
         fixed(real_of(m, "flip_p95"), 4) + ", max " + fixed(real_of(m, "flip_max"), 4) +
         "), PSNR " + (psnr != nullptr && psnr->get_f64(p) ? fixed(p, 2) + " dB" : "n/a") +
         ", SSIM " + fixed(real_of(m, "ssim"), 5);
}

void run_compare(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string dir;
  std::string name;
  if (!workspace_dir(b, "compares", dir, out)) return;
  if (!output_name(args, dir, "compare", name, out)) return;
  JsonValue params = without(args, {"heatmap", "name"});
  params.set("a", JsonValue(path_of_uri(text_of(args, "a"))));
  params.set("b", JsonValue(path_of_uri(text_of(args, "b"))));
  const std::string flip_path = dir + "/" + name + ".flip.png";
  if (bool_of(args, "heatmap", true)) params.set("flip_out", JsonValue(flip_path));
  JsonValue r;
  if (!b.call("render.compare", params, r, out)) return;
  const std::string result_path = dir + "/" + name + ".json";
  if (!write_json_file(result_path, r, out)) return;
  JsonValue files = JsonValue::object();
  // The host answers the heat map in its roots' portable form (workspace://...); the agent is given
  // the file the bridge asked for, as a file:// URI like every other file a tool returns.
  if (!text_of(r, "flip_image").empty()) files.set("flip", JsonValue(file_uri(flip_path)));
  files.set("result", JsonValue(file_uri(result_path)));
  out.data = r;
  out.data.set("name", JsonValue(name));
  out.data.set("files", files);
  out.summary = std::to_string(uint_of(r, "width")) + "x" + std::to_string(uint_of(r, "height")) +
                ": " + metrics_text(r) + ". Files:" + files_text(files);
  add_files(out, files, name);
}

bool schema_evaluate(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("render.evaluate", s, e)) return false;
  drop(s, "out_dir");
  if (!scene_schema(b, s, e)) return false;
  note(s, "name",
       "Files land in <workspace>/evaluations. Omitted, the bridge picks "
       "evaluate-NNN.");
  return true;
}

void run_evaluate(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string scene;
  JsonValue info;
  bool reused = false;
  if (!b.scene_for(args, scene, info, reused, out)) return;
  std::string dir;
  std::string name;
  if (!workspace_dir(b, "evaluations", dir, out)) return;
  if (!output_name(args, dir, "evaluate", name, out)) return;
  JsonValue params = without(args, {"load", "name"});
  params.set("scene", JsonValue(scene));
  params.set("out_dir", JsonValue(dir));
  params.set("name", JsonValue(name));
  JsonValue r;
  if (!b.call("render.evaluate", params, r, out)) return;
  const std::string result_path = dir + "/" + name + ".json";
  if (!write_json_file(result_path, r, out)) return;
  JsonValue files = r.find("files") != nullptr ? *r.find("files") : JsonValue::object();
  files.set("result", JsonValue(file_uri(result_path)));
  out.data = JsonValue::object();
  scene_data(out, scene, info, reused);
  out.data.set("name", JsonValue(name));
  for (const char* key : {"width", "height", "full", "direct", "samples", "reference_seconds",
                          "realtime_seconds", "machine_state"}) {
    if (const JsonValue* v = r.find(key); v != nullptr) out.data.set(key, *v);
  }
  out.data.set("files", files);
  const JsonValue* full = r.find("full");
  const JsonValue* direct = r.find("direct");
  out.summary = scene_text(scene, info, reused) + " Real-time against the reference (" +
                std::to_string(uint_of(r, "samples")) +
                " samples a pixel): " + (full != nullptr ? metrics_text(*full) : std::string("?")) +
                ".";
  if (direct != nullptr && direct->is_object()) {
    out.summary += " Against the direct-light reference: " + metrics_text(*direct) +
                   "; the gap between the two is the indirect light the real-time path lacks.";
  }
  out.summary += machine_text(r) + " Files:" + files_text(files);
  add_files(out, files, name);
}

// ---- the scenes the host holds ------------------------------------------------------------------
//
// render.load keeps a scene until render.unload releases it or the host exits, and the render
// tools load one per distinct `load`, so a long session that looks at many assets holds all of
// them — GPU buffers included — unless the agent lets them go. `scenes` is what it looks at to
// decide, and `unload` is the letting go.

std::string mib_text(u64 bytes) { return fixed(static_cast<f64>(bytes) / (1024.0 * 1024.0), 1); }

// "GPU memory 312.0 -> 280.5 MiB", or nothing when the host could not say.
std::string memory_change_text(const JsonValue& r, const char* before, const char* after,
                               const char* what) {
  const JsonValue* b = r.find(before);
  const JsonValue* a = r.find(after);
  u64 from = 0;
  u64 to = 0;
  if (b == nullptr || a == nullptr || !b->get_u64(from) || !a->get_u64(to)) return {};
  return std::string(what) + " " + mib_text(from) + " -> " + mib_text(to) + " MiB";
}

bool schema_unload(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("render.unload", s, e)) return false;
  note(s, "scene",
       "A scene id a render tool returned (\"scene1\"); scenes lists the ones the host holds.");
  require(s, {"scene"});
  return true;
}

void run_unload(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const std::string scene = text_of(args, "scene");
  JsonValue r;
  if (!b.call("render.unload", args, r, out)) {
    // Not held any more, whatever the reason: a later `load` of it must load it again.
    if (out.data.find("error") != nullptr && uint_of(*out.data.find("error"), "code") == 1003)
      b.forget_scene(scene);
    return;
  }
  b.forget_scene(scene);
  std::string released = bool_of(r, "gpu_scene")
                             ? std::string("its GPU scene and renderer") +
                                   (bool_of(r, "reference") ? " and reference path tracer" : "") +
                                   ", " + std::to_string(uint_of(r, "textures")) + " texture(s)"
                             : std::string("host memory only (it was never drawn)");
  std::string memory;
  for (const std::string& part :
       {memory_change_text(r, "host_heap_bytes_before", "host_heap_bytes_after", "host heap"),
        memory_change_text(r, "gpu_used_bytes_before", "gpu_used_bytes_after",
                           "GPU memory of this process")}) {
    if (part.empty()) continue;
    memory += (memory.empty() ? "" : ", ") + part;
  }
  out.summary = "Unloaded " + text_of(r, "scene") + " (" + std::to_string(uint_of(r, "meshes")) +
                " mesh(es), " + std::to_string(uint_of(r, "instances")) + " instance(s), " +
                std::to_string(uint_of(r, "triangles")) + " triangles): released " + released +
                "." + (memory.empty() ? "" : " " + memory + ".") + " " +
                std::to_string(uint_of(r, "scenes_left")) +
                " scene(s) still loaded. The id names nothing now.";
  out.data = r;
}

bool schema_scenes(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("render.scenes", s, e);
}

void run_scenes(Bridge& b, const JsonValue&, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("render.scenes", JsonValue(), r, out)) return;
  // Each scene the bridge loaded carries the `load` it was loaded with, which is what an agent
  // would pass to get it back after an unload.
  std::string lines;
  if (JsonValue* list = r.find("scenes"); list != nullptr && list->is_array()) {
    for (usize i = 0; i < list->size(); ++i) {
      JsonValue& entry = (*list)[i];
      const std::string id = text_of(entry, "scene");
      if (const JsonValue* load = b.load_of(id); load != nullptr) entry.set("load", *load);
      lines += "\n  " + id + ": " + text_of(entry, "kind") + " " + text_of(entry, "source") + ", " +
               std::to_string(uint_of(entry, "triangles")) + " triangles, " +
               std::to_string(uint_of(entry, "clusters")) + " clusters; ";
      if (bool_of(entry, "built")) {
        lines += "built " + std::to_string(uint_of(entry, "width")) + "x" +
                 std::to_string(uint_of(entry, "height")) + " (" + text_of(entry, "raster") +
                 ", shadows " + text_of(entry, "shadows") + ")";
        if (uint_of(entry, "texture_bytes") > 0)
          lines += ", textures " + mib_text(uint_of(entry, "texture_bytes")) + " MiB";
        if (uint_of(entry, "textures_shared") > 0)
          lines += " (" + std::to_string(uint_of(entry, "textures_shared")) +
                   " shared between meshes, " + mib_text(uint_of(entry, "texture_bytes_saved")) +
                   " MiB not uploaded again)";
        if (uint_of(entry, "rt_bytes") > 0)
          lines += ", ray tracing " + mib_text(uint_of(entry, "rt_bytes")) + " MiB";
        if (bool_of(entry, "reference")) lines += ", with the reference path tracer";
      } else {
        lines += "not drawn yet (host memory only)";
      }
      // W186: where on the Earth a scene file says it is, by its systems' names (the JSON has all).
      if (const JsonValue* geo = entry.find("georeference"); geo != nullptr && geo->is_object())
        lines += "; on the map " + text_of(*geo, "horizontal_crs") + ", heights " +
                 text_of(*geo, "vertical_crs");
    }
  }
  const JsonValue* list = r.find("scenes");
  const usize count = list != nullptr ? list->size() : 0;
  out.summary = std::to_string(count) + " scene(s) loaded" +
                (text_of(r, "adapter").empty() ? std::string() : " on " + text_of(r, "adapter")) +
                "; host heap " + mib_text(uint_of(r, "host_heap_bytes")) + " MiB";
  if (const JsonValue* used = r.find("gpu_used_bytes"); used != nullptr && !used->is_null()) {
    out.summary += ", GPU memory of this process " + mib_text(uint_of(r, "gpu_used_bytes")) +
                   " of " + mib_text(uint_of(r, "gpu_budget_bytes")) + " MiB available";
  }
  out.summary += "." + lines;
  if (count > 0) out.summary += "\nunload releases one.";
  out.data = r;
}

// ---- machine and host
// -------------------------------------------------------------------------------

bool schema_adapters(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("gpu.adapters", s, e);
}

void run_adapters(Bridge& b, const JsonValue&, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("gpu.adapters", JsonValue(), r, out)) return;
  std::string dir;
  if (!workspace_dir(b, "", dir, out)) return;
  const std::string report = dir + "/adapters.json";
  if (!write_json_file(report, r, out)) return;
  JsonValue adapters = JsonValue::array();
  const JsonValue* list = r.find("adapters");
  std::string lines;
  for (usize i = 0; list != nullptr && i < list->size(); ++i) {
    const JsonValue& a = (*list)[i];
    const JsonValue verdict = a.find("verdict") != nullptr ? *a.find("verdict") : JsonValue();
    JsonValue o = JsonValue::object();
    for (const char* key :
         {"name", "vendor", "type", "api_version", "driver_name", "driver_info", "tier"}) {
      if (const JsonValue* v = a.find(key); v != nullptr) o.set(key, *v);
    }
    o.set("device_local_mib", JsonValue(uint_of(a, "device_local_bytes") / (1024u * 1024u)));
    JsonValue v = JsonValue::object();
    for (const char* key : {"tier", "usable", "blocking", "degraded"}) {
      if (const JsonValue* x = verdict.find(key); x != nullptr) v.set(key, *x);
    }
    o.set("verdict", std::move(v));
    adapters.push_back(std::move(o));
    lines +=
        "\n  " + text_of(a, "name") + " (" + text_of(a, "type") + ", Vulkan " +
        text_of(a, "api_version") + "): " +
        (bool_of(verdict, "usable") ? "the renderer runs here at tier " + text_of(verdict, "tier")
                                    : std::string("the renderer cannot run here"));
    for (const char* key : {"blocking", "degraded"}) {
      const JsonValue* reasons = verdict.find(key);
      for (usize k = 0; reasons != nullptr && k < reasons->size(); ++k) {
        std::string_view reason;
        if ((*reasons)[k].get_string(reason)) lines += "\n    " + std::string(reason);
      }
    }
  }
  out.data = JsonValue::object();
  out.data.set("available", JsonValue(bool_of(r, "available")));
  if (!text_of(r, "error").empty()) out.data.set("error", JsonValue(text_of(r, "error")));
  out.data.set("adapters", adapters);
  out.data.set("report", JsonValue(file_uri(report)));
  if (!bool_of(r, "available") || adapters.size() == 0) {
    out.summary = "No GPU on this machine: " + text_of(r, "error", "no Vulkan device") +
                  ". Render tools will answer the same; document tools work.";
  } else {
    out.summary = std::to_string(adapters.size()) + " Vulkan device(s):" + lines;
  }
  out.summary += "\nFull report: " + file_uri(report);
  link(out, file_uri(report), "adapters report", "application/json");
}

bool schema_displays(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("gpu.displays", s, e);
}

// E39's first measurement (docs/experiments/hdr-output-proposal.md): what Windows reports for
// each output — whether "Use HDR" is on, the luminances, the SDR white level — and the formats and
// colour spaces a window on it is offered. Read-only like `adapters`, and like it the whole result
// goes to a file in the workspace, since it is what somebody sends back from a machine.
void run_displays(Bridge& b, const JsonValue&, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("gpu.displays", JsonValue(), r, out)) return;
  std::string dir;
  if (!workspace_dir(b, "", dir, out)) return;
  const std::string report = dir + "/displays.json";
  if (!write_json_file(report, r, out)) return;
  const JsonValue* list = r.find("outputs");
  std::string lines;
  usize count = 0;
  for (usize i = 0; list != nullptr && i < list->size(); ++i) {
    const JsonValue& o = (*list)[i];
    ++count;
    lines += "\n  " + text_of(o, "name") + " on " + text_of(o, "adapter") + ": " +
             std::to_string(uint_of(o, "bits_per_color")) + " bits a colour, HDR " +
             (bool_of(o, "hdr") ? "on" : "off") + " (" + text_of(o, "color_space") + "), " +
             fixed(real_of(o, "min_luminance"), 4) + " / " + fixed(real_of(o, "max_luminance"), 0) +
             " / " + fixed(real_of(o, "max_full_frame_luminance"), 0) +
             " nits (minimum, peak, full frame), SDR white " +
             fixed(real_of(o, "sdr_white_nits"), 0) + " nits";
    const JsonValue* surfaces = o.find("surfaces");
    for (usize s = 0; surfaces != nullptr && s < surfaces->size(); ++s) {
      const JsonValue& offers = (*surfaces)[s];
      const JsonValue* formats = offers.find("formats");
      std::string hdr_offers;
      for (usize f = 0; formats != nullptr && f < formats->size(); ++f) {
        const std::string space = text_of((*formats)[f], "color_space");
        if (space == "srgb_nonlinear") continue;
        hdr_offers +=
            (hdr_offers.empty() ? "" : ", ") + text_of((*formats)[f], "format") + " " + space;
      }
      lines += "\n    a window there on " + text_of(offers, "adapter") + " is offered " +
               (hdr_offers.empty() ? std::string("sRGB formats only") : hdr_offers);
    }
  }
  out.data = r;
  out.data.set("report", JsonValue(file_uri(report)));
  if (!bool_of(r, "available")) {
    out.summary =
        "The display probe cannot run here: " + text_of(r, "error", "no reason given") + ".";
  } else {
    out.summary = std::to_string(count) + " display output(s):" + lines;
  }
  out.summary += "\nFull report: " + file_uri(report);
  link(out, file_uri(report), "displays report", "application/json");
}

constexpr u32 k_logs_default = 100;
constexpr u32 k_logs_max = 2000;

i32 level_rank(std::string_view level) {
  constexpr const char* k_levels[] = {"trace", "debug", "info", "warn", "error", "fatal"};
  for (i32 i = 0; i < 6; ++i) {
    if (level == k_levels[i]) return i;
  }
  return -1;
}

bool schema_get_logs(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("log.tail", s, e)) return false;
  set_default(s, "limit", JsonValue(k_logs_default));
  if (JsonValue* limit = props(s).find("limit"); limit != nullptr) {
    limit->set("maximum", JsonValue(k_logs_max));
  }
  note(s, "since", "Pass the `next` a previous call returned to read only what is new.");
  JsonValue level = prop("string",
                         "Drop records below this level. The host's ring keeps every "
                         "level from debug up.");
  JsonValue levels = JsonValue::array();
  for (const char* l : {"trace", "debug", "info", "warn", "error"})
    levels.push_back(JsonValue(l));
  level.set("enum", std::move(levels));
  level.set("default", JsonValue("trace"));
  props(s).set("min_level", std::move(level));
  props(s).set("category", prop("string",
                                "Keep only records whose category starts with this, "
                                "e.g. host.render."));
  return true;
}

void run_get_logs(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  const u64 limit = uint_of(args, "limit", k_logs_default);
  if (limit == 0 || limit > k_logs_max) {
    fail(out, "limit must be between 1 and " + std::to_string(k_logs_max), "");
    return;
  }
  const std::string min_level = text_of(args, "min_level", "trace");
  const i32 min_rank = level_rank(min_level);
  if (min_rank < 0) {
    fail(out, "min_level must be trace, debug, info, warn or error; got '" + min_level + "'", "");
    return;
  }
  JsonValue params = without(args, {"min_level", "category"});
  params.set("limit", JsonValue(limit));
  JsonValue r;
  if (!b.call("log.tail", params, r, out)) return;
  const std::string category = text_of(args, "category");
  JsonValue records = JsonValue::array();
  u64 read = 0;
  if (const JsonValue* all = r.find("records"); all != nullptr) {
    read = all->size();
    for (usize i = 0; i < all->size(); ++i) {
      const JsonValue& rec = (*all)[i];
      if (level_rank(text_of(rec, "level")) < min_rank) continue;
      if (!std::string_view(text_of(rec, "cat")).starts_with(category)) continue;
      records.push_back(rec);
    }
  }
  const u64 next = uint_of(r, "next");
  out.data = JsonValue::object();
  out.data.set("records", records);
  out.data.set("next", JsonValue(next));
  out.summary = std::to_string(records.size()) + " record(s) of " + std::to_string(read) +
                " read; pass since " + std::to_string(next) + " to continue.";
}

bool schema_host_info(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("engine.info", s, e);
}

void run_host_info(Bridge& b, const JsonValue&, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("engine.info", JsonValue(), r, out)) return;
  // engine.ping's uptime beside it: the liveness answer, which is the one thing engine.info lacks.
  JsonValue ping;
  if (!b.call("engine.ping", JsonValue(), ping, out)) return;
  const BridgeOptions& o = b.options();
  JsonValue bridge = JsonValue::object();
  bridge.set("workspace", JsonValue(o.workspace));
  bridge.set("workspace_uri", JsonValue(file_uri(o.workspace)));
  bridge.set("actor", JsonValue(o.actor));
  if (!o.role.empty()) bridge.set("role", JsonValue(o.role));
  if (!o.task.empty()) bridge.set("task", JsonValue(o.task));
  bridge.set("host_path", JsonValue(o.host_path));
  bridge.set("host_generation", JsonValue(b.host().generation()));
  bridge.set("call_timeout_seconds", JsonValue(static_cast<f64>(o.call_timeout_ms) / 1000.0));
  bridge.set("long_call_timeout_seconds",
             JsonValue(static_cast<f64>(o.long_call_timeout_ms) / 1000.0));
  bridge.set("protocol_version", JsonValue(b.protocol_version()));
  bridge.set("roles_loaded", JsonValue(b.roles_loaded()));
  if (b.roles_loaded()) {
    bridge.set("roles", JsonValue(o.roles));
    bridge.set("role_configuration", JsonValue(b.role_name()));
    bridge.set("tools_withheld", JsonValue(b.tools_withheld()));
  }
  out.data = JsonValue::object();
  if (ping.is_object()) r.set("uptime_seconds", JsonValue(real_of(ping, "uptime_seconds")));
  out.data.set("host", r);
  out.data.set("bridge", std::move(bridge));
  const auto deadline = [](u64 ms) {
    return ms == 0 ? std::string("none") : seconds_text(ms) + " s";
  };
  out.summary =
      "engine-host " + text_of(r, "version") + " (" + text_of(r, "build") + "), pid " +
      std::to_string(uint_of(r, "pid")) + ", generation " + std::to_string(b.host().generation()) +
      (ping.is_object() ? ", up " + fixed(real_of(ping, "uptime_seconds"), 1) + " s" : "") + ", " +
      std::to_string(uint_of(r, "methods")) + " methods. Workspace " + o.workspace +
      "; default actor '" + o.actor + "'" + (o.role.empty() ? "" : ", role '" + o.role + "'") +
      (o.task.empty() ? "" : ", task '" + o.task + "'") + "; deadlines " +
      deadline(o.call_timeout_ms) + " a call, " + deadline(o.long_call_timeout_ms) +
      " a render or build; MCP " + std::string(b.protocol_version()) + ".";
  if (b.roles_loaded()) {
    out.summary += b.role_name().empty()
                       ? " A role configuration is loaded; this bridge's calls name no role and "
                         "are not restricted."
                       : " Calls run in role '" + b.role_name() + "'; " +
                             std::to_string(b.tools_withheld()) +
                             " tool(s) it may not use are not offered.";
  }
}

// ---- the day-one operations (content.build, session.events, engine.budgets,
// session.run_headless, engine.run_tests) ------------------------------------------------------
//
// Thin on purpose: the host's results are already what an agent reads, so the bridge adds a
// summary line and keeps bulk out of the answer — a content build's per-output metrics go to the
// workspace as a file, since they are the one result here that grows with the input.

bool schema_build_content(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("content.build", s, e)) return false;
  note(s, "source",
       std::string("Every path (source, manifest, output) is admitted by the host's roots. ") +
           std::string(k_host_relative_note));
  props(s).set("name",
               prop("string",
                    "The whole result, metrics included, lands in "
                    "<workspace>/builds/<name>.json; omitted, the bridge picks build-NNN."));
  return true;
}

void run_build_content(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  std::string dir;
  std::string name;
  if (!workspace_dir(b, "builds", dir, out)) return;
  if (!output_name(args, dir, "build", name, out)) return;
  JsonValue r;
  if (!b.call("content.build", without(args, {"name"}), r, out)) return;
  const std::string result_path = dir + "/" + name + ".json";
  if (!write_json_file(result_path, r, out)) return;
  JsonValue outputs = JsonValue::array();
  std::string lines;
  if (const JsonValue* all = r.find("outputs"); all != nullptr) {
    for (usize i = 0; i < all->size(); ++i) {
      const JsonValue& o = (*all)[i];
      JsonValue row = JsonValue::object();
      for (const char* key : {"source", "path", "status", "clusters", "triangles", "bytes",
                              "build_ms", "rule", "error"}) {
        if (const JsonValue* v = o.find(key); v != nullptr) row.set(key, *v);
      }
      outputs.push_back(std::move(row));
      lines += "\n  " + text_of(o, "status") + ": " + text_of(o, "path") +
               (text_of(o, "status") == "failed"
                    ? " (" + text_of(o, "rule") + ": " + text_of(o, "error") + ")"
                    : "");
    }
  }
  out.data = JsonValue::object();
  for (const char* key : {"built", "skipped", "failed", "seconds", "ddc"}) {
    if (const JsonValue* v = r.find(key); v != nullptr) out.data.set(key, *v);
  }
  out.data.set("outputs", std::move(outputs));
  out.data.set("result", JsonValue(file_uri(result_path)));
  out.summary = std::to_string(uint_of(r, "built")) + " built, " +
                std::to_string(uint_of(r, "skipped")) + " skipped, " +
                std::to_string(uint_of(r, "failed")) + " failed:" + lines +
                "\nThe whole result, with every output's metrics: " + file_uri(result_path);
  link(out, file_uri(result_path), name + " result", "application/json");
}

bool schema_events(Bridge& b, JsonValue& s, std::string& e) {
  if (!schema_session_ref(b, "session.events", s, e)) return false;
  note(s, "cursor", "Pass the next a previous call returned; it is also what to poll with.");
  return true;
}

void run_events(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.events", args, r, out)) return;
  const JsonValue* events = r.find("events");
  out.summary = std::to_string(events != nullptr ? events->size() : 0) + " event(s)" +
                (bool_of(r, "more") ? ", more to read" : "") + "; the journal holds " +
                std::to_string(uint_of(r, "journal_total")) + " commit(s), the event log is " +
                text_of(r, "store_status") + ". Continue with cursor \"" + text_of(r, "next") +
                "\".";
  out.data = r;
}

bool schema_budgets(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("engine.budgets", s, e);
}

void run_budgets(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("engine.budgets", args, r, out)) return;
  const JsonValue* list = r.find("budgets");
  out.summary = std::to_string(list != nullptr ? list->size() : 0) + " budget(s):";
  for (usize i = 0; list != nullptr && i < list->size(); ++i) {
    const JsonValue& budget = (*list)[i];
    const auto amount = [&](const char* key) {
      const JsonValue* v = budget.find(key);
      return v == nullptr || v->is_null() ? std::string("-") : fixed(real_of(budget, key), 0);
    };
    out.summary += "\n  " + text_of(budget, "name") + " [" + text_of(budget, "scope") +
                   "]: " + amount("used") + " of " + amount("limit") + " " +
                   text_of(budget, "unit") + " (" + text_of(budget, "source") + " " +
                   text_of(budget, "key") + ")";
  }
  out.data = r;
}

// profile.* (roadmap A10; protocol.md, "profile.*: the frame capture over the protocol").
bool schema_profile_start(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("profile.start", s, e);
}

void run_profile_start(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("profile.start", args, r, out)) return;
  out.summary = "Frame capture " + std::to_string(uint_of(r, "capture")) + " running (" +
                std::to_string(uint_of(r, "capacity")) +
                " events); draw frames, then profile_stop with capture " +
                std::to_string(uint_of(r, "capture")) + ".";
  out.data = r;
}

bool schema_profile_report(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("profile.report", s, e);
}

// The report's summary: the frame, then each list's largest series by median and p99.
void profile_summary(const JsonValue& r, ToolOutcome& out) {
  out.summary = "Capture " + std::to_string(uint_of(r, "capture")) + ": " +
                std::to_string(uint_of(r, "frames")) + " frame(s) over " +
                fixed(real_of(r, "window_ms"), 1) + " ms";
  if (const JsonValue* frame = r.find("frame"))
    out.summary += ", frame median " + fixed(real_of(*frame, "median_ms"), 3) + " ms, p99 " +
                   fixed(real_of(*frame, "p99_ms"), 3) + " ms";
  out.summary += "; " + std::to_string(uint_of(r, "dropped_events")) + " event(s) dropped.";
  // A capture that filled says so first, in words, not only through the drop count.
  if (bool_of(r, "truncated"))
    out.summary +=
        " Truncated: the buffer filled " + fixed(real_of(r, "truncated_ms"), 1) +
        " ms into the capture" +
        (bool_of(r, "truncated_in_frame")
             ? ", during frame " + std::to_string(uint_of(r, "truncated_frame")) +
                   ", which is left out"
             : std::string()) +
        "; these numbers are over the whole frames before it. profile_start with a larger "
        "capacity to see further.";
  if (uint_of(r, "invalid_values") != 0)
    out.summary += " " + std::to_string(uint_of(r, "invalid_values")) +
                   " value(s) were not a time and are left out.";
  for (const char* list_name : {"gpu", "cpu", "zones"}) {
    const JsonValue* list = r.find(list_name);
    if (list == nullptr || list->size() == 0) continue;
    out.summary += std::string("\n  ") + list_name + ":";
    for (usize i = 0; i < list->size() && i < 8; ++i) {
      const JsonValue& s = (*list)[i];
      out.summary += " " + text_of(s, "name") + " " + fixed(real_of(s, "median_ms"), 3) + "/" +
                     fixed(real_of(s, "p99_ms"), 3) + " ms;";
    }
  }
  if (!text_of(r, "trace").empty()) out.summary += "\n  trace: " + text_of(r, "trace");
  out.data = r;
}

void run_profile_report(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("profile.report", args, r, out)) return;
  profile_summary(r, out);
}

bool schema_profile_stop(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("profile.stop", s, e);
}

void run_profile_stop(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("profile.stop", args, r, out)) return;
  profile_summary(r, out);
}

bool schema_run_headless(Bridge& b, JsonValue& s, std::string& e) {
  return schema_session_ref(b, "session.run_headless", s, e);
}

void run_run_headless(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.run_headless", args, r, out)) return;
  const JsonValue* predicate = r.find("predicate");
  out.summary = "Ran " + std::to_string(uint_of(r, "ticks")) + " tick(s), " +
                fixed(real_of(r, "game_seconds"), 3) + " game seconds, in " +
                fixed(real_of(r, "wall_ms"), 1) + " ms; stopped on " + text_of(r, "stopped") +
                (predicate != nullptr && !predicate->is_null()
                     ? std::string(", until is ") + (bool_of(r, "predicate") ? "true" : "false")
                     : std::string()) +
                ". The " + text_of(r, "world") + " world is at tick " +
                std::to_string(uint_of(r, "tick")) + "; " +
                std::to_string(uint_of(r, "materialized")) +
                " entities are materialized from the document, and " +
                std::to_string(uint_of(r, "write_backs")) + " write-back commit(s) wrote " +
                std::to_string(uint_of(r, "written_fields")) + " field(s) back to it.";
  out.data = r;
}

// ---- save and load (session.state_hash, session.save_game, session.load_game) -----------------
// docs/subsystems/world.md, "Save and load". Thin, like the rest: the host's results are what an
// agent reads, and the bridge adds a line saying what to do next.

bool schema_state_hash(Bridge& b, JsonValue& s, std::string& e) {
  return schema_session_ref(b, "session.state_hash", s, e);
}

void run_state_hash(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.state_hash", args, r, out)) return;
  out.summary =
      "State hash " + text_of(r, "hash") + " at tick " + std::to_string(uint_of(r, "tick")) +
      ": document " + text_of(r, "document") + " (" + std::to_string(uint_of(r, "records")) +
      " records), events " + text_of(r, "events") + " (" +
      std::to_string(uint_of(r, "event_count")) + "), projections " + text_of(r, "projections") +
      " (" + std::to_string(uint_of(r, "projection_count")) + "), snapshots " +
      text_of(r, "snapshots") + " (" + std::to_string(uint_of(r, "snapshot_count")) +
      "); the store is " + text_of(r, "store") +
      ". Two runs of a world agree on it exactly when they left the same persistent state.";
  out.data = r;
}

bool schema_save_game(Bridge& b, JsonValue& s, std::string& e) {
  if (!schema_session_ref(b, "session.save_game", s, e)) return false;
  note(s, "path",
       "A new or empty directory under a writable root of the host, outside the open document but "
       "its out/. A relative path starts at the session's document directory; workspace://<path> "
       "names one in the bridge's workspace when engine-mcp started the host.");
  require(s, {"session", "path"});
  return true;
}

bool spawned_host_roots(const BridgeOptions& options, io::Roots& roots);

// A path the host answered (`<root>://<relative>`) as the file it names on this machine, through
// the roots of a host this bridge started (`spawned_host_roots`), and only when that file is there:
// a link the bridge hands a client must open. Empty when attached (an attached host's roots are its
// operator's), when no root of the bridge's holds the path, and when nothing is there.
std::string answered_file(const BridgeOptions& options, const std::string& answered) {
  if (options.connect_port != 0 || answered.empty()) return {};
  io::Roots roots;
  io::Admitted at;
  io::Refusal refused = io::Refusal::none;
  if (!spawned_host_roots(options, roots) ||
      !roots.admit(answered, {}, io::Access::read, at, refused)) {
    return {};
  }
  return io::exists(at.native) ? at.native : std::string();
}

void run_save_game(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.save_game", args, r, out)) return;
  const JsonValue* files = r.find("files");
  out.summary = "Saved tick " + std::to_string(uint_of(r, "tick")) + " to " + text_of(r, "path") +
                ": " + std::to_string(files != nullptr ? files->size() : 0) + " files, " +
                std::to_string(uint_of(r, "bytes")) + " bytes, state hash " +
                text_of(r, "state_hash") +
                (bool_of(r, "streamed")
                     ? ", the streamed world's " + std::to_string(uint_of(r, "tiles")) +
                           " tiles and " + std::to_string(uint_of(r, "observers")) + " observers" +
                           (bool_of(r, "player") ? " and its player's input" : "")
                     : std::string()) +
                ". load_game opens a new session on it and continues the run.";
  out.data = r;
  // The host answers the save's place portably (`<root>://<relative>`), which is no file:// path:
  // the link is the file it names here, or none (T189).
  const std::string save_json = answered_file(b.options(), text_of(r, "path") + "/save.json");
  if (!save_json.empty()) link(out, file_uri(save_json), "save.json", "application/json");
}

bool schema_load_game(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("session.load_game", s, e)) return false;
  note(s, "path", "The save's directory, the one holding its save.json.");
  note(s, "dir",
       "A new or empty directory the save's document and store are copied into; the new session "
       "works there and the save itself is never written.");
  require(s, {"path", "dir"});
  return true;
}

void run_load_game(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.load_game", args, r, out)) return;
  const JsonValue* steps = r.find("migrations");
  std::string migrated;
  for (usize i = 0; steps != nullptr && i < steps->size(); ++i)
    migrated += (i == 0 ? "" : ", ") + std::string((*steps)[i].as_string());
  out.summary =
      "Loaded into session " + text_of(r, "session") + " at tick " +
      std::to_string(uint_of(r, "tick")) + ", state hash " + text_of(r, "state_hash") +
      (migrated.empty()
           ? " (as saved)"
           : " (saved as " + text_of(r, "saved_state_hash") + "; migrated: " + migrated + ")") +
      ", " + std::to_string(uint_of(r, "materialized")) +
      " entities materialized. run_headless on the new session continues the run: " +
      (bool_of(r, "streamed") ? "declare no observers, and hand the player's log over again."
                              : "nothing needs declaring.");
  out.data = r;
}

bool schema_materialize(Bridge& b, JsonValue& s, std::string& e) {
  return schema_session_ref(b, "session.materialize", s, e);
}

void run_materialize(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("session.materialize", args, r, out)) return;
  std::string lines;
  if (const JsonValue* types = r.find("types"); types != nullptr) {
    for (usize i = 0; i < types->size(); ++i) {
      const JsonValue& t = (*types)[i];
      lines += "\n  " + text_of(t, "type") + ": " + std::to_string(uint_of(t, "materialized")) +
               " of " + std::to_string(uint_of(t, "records"));
      if (uint_of(t, "skipped") != 0) {
        lines += ", " + std::to_string(uint_of(t, "skipped")) + " skipped (" +
                 text_of(t, "reason") +
                 (text_of(t, "detail").empty() ? "" : ": " + text_of(t, "detail")) + ")";
      }
    }
  }
  out.summary = std::to_string(uint_of(r, "live")) + " entities materialized (" +
                std::to_string(uint_of(r, "created")) + " created, " +
                std::to_string(uint_of(r, "updated")) + " updated, " +
                std::to_string(uint_of(r, "dematerialized")) + " removed), " +
                std::to_string(uint_of(r, "skipped")) + " record(s) skipped." + lines;
  out.data = r;
}

bool schema_run_tests(Bridge& b, JsonValue& s, std::string& e) {
  return b.schemas().params_schema("engine.run_tests", s, e);
}

void run_run_tests(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("engine.run_tests", args, r, out)) return;
  // A host at version 1 of the result sends no outcome, and its `ok` says only that no error check
  // failed: that is not "OK" here. Nor is an `ok` beside any outcome but "pass".
  const std::string outcome = text_of(r, "outcome");
  std::string verdict = "FAILED";
  if (!bool_of(r, "ok")) {
    if (outcome == "not_checked") verdict = "NOT CHECKED";
  } else if (outcome == "pass") {
    verdict = "OK";
  } else if (outcome.empty()) {
    verdict = "OUTCOME NOT REPORTED";
  } else {
    verdict = "OUTCOME NOT UNDERSTOOD (" + outcome + ")";
  }
  out.summary = verdict + ": " + std::to_string(uint_of(r, "passed")) + " passed, " +
                std::to_string(uint_of(r, "failed")) + " failed (" +
                std::to_string(uint_of(r, "errors")) + " errors, " +
                std::to_string(uint_of(r, "warnings")) + " warnings), " +
                std::to_string(uint_of(r, "skipped")) + " skipped.";
  if (const JsonValue* checks = r.find("checks"); checks != nullptr) {
    for (usize i = 0; i < checks->size(); ++i) {
      const JsonValue& c = (*checks)[i];
      if (text_of(c, "verdict") != "fail") continue;
      out.summary += "\n  " + text_of(c, "id") + " (" + text_of(c, "severity") + ") " +
                     text_of(c, "subject") + ": " + text_of(c, "message");
    }
  }
  // Said beside a failure too: a body that failed one check may also not be checked whole.
  if (outcome.empty()) {
    out.summary += "\n  the host is an older one and reported no outcome: a tissue body it was "
                   "given may not have been checked whole";
  }
  const JsonValue* part = r.find("not_checked");
  if (part != nullptr && uint_of(*part, "regions") > 0) {
    out.summary += "\n  not checked, so neither passed nor failed: the thickness of " +
                   std::to_string(uint_of(*part, "regions")) + " of " +
                   std::to_string(uint_of(*part, "regions_total")) + " regions, " +
                   std::to_string(uint_of(*part, "nodes")) + " of " +
                   std::to_string(uint_of(*part, "nodes_total")) + " nodes:";
    const JsonValue* names = part->find("names");
    const JsonValue* reasons = part->find("reasons");
    for (usize i = 0; names != nullptr && reasons != nullptr && i < names->size(); ++i) {
      if (i >= reasons->size()) break;
      out.summary += (i == 0 ? " " : ", ") + std::string((*names)[i].as_string()) + " (" +
                     std::string((*reasons)[i].as_string()) + ")";
    }
  }
  out.data = r;
}

// ---- the table ----------------------------------------------------------------------------------

// ---- roles, leases and proposals (plan 06 §6.5)
// ------------------------------------------------------------

// The attribution property of a lease tool: the same generated type and defaults as a
// mutation's, with the rationale optional — a lease records who holds it and for which task.
bool identity_schema(Bridge& b, JsonValue& schema, std::string& error) {
  if (!attribution_schema(b, schema, error)) return false;
  JsonValue& a = *props(schema).find("attribution");
  a.as_object().erase(std::string_view("required"));
  if (JsonValue* r = props(a).find("rationale"); r != nullptr)
    r->set("description", JsonValue("Why, in a sentence. Optional for a lease."));
  a.set("description", JsonValue("Who holds the lease: the actor, the role and the task."));
  return true;
}

bool identity(Bridge& b, const JsonValue& args, JsonValue& out, ToolOutcome& failure) {
  const JsonValue* given = args.find("attribution");
  if (given != nullptr && !given->is_object()) {
    fail(failure, "attribution must be an object", "Pass {\"task\": \"...\"} or leave it out.");
    return false;
  }
  out = given != nullptr ? *given : JsonValue::object();
  return fill_identity(b, out, failure);
}

// Sends `args` to `method` with its attribution filled (a lease's) or required (a proposal's).
bool call_attributed(Bridge& b, const char* method, const JsonValue& args, bool rationale,
                     JsonValue& r, ToolOutcome& out) {
  JsonValue attr;
  if (!(rationale ? attribution(b, args, attr, out) : identity(b, args, attr, out))) return false;
  JsonValue params = args;
  params.set("attribution", std::move(attr));
  return b.call(method, params, r, out);
}

std::string lease_text(const JsonValue& l) {
  std::string s = "lease " + std::to_string(uint_of(l, "id")) + " on " + text_of(l, "layer") + ": ";
  const JsonValue* tiles = l.find("tiles");
  const JsonValue* types = l.find("object_types");
  if (tiles != nullptr && tiles->size() > 0) {
    s += "tiles";
    for (usize i = 0; i < tiles->size(); ++i) {
      const JsonValue& t = (*tiles)[i];
      s += std::string(i == 0 ? " " : ", ") + "(" + fixed(real_of(t, "x0"), 0) + ", " +
           fixed(real_of(t, "y0"), 0) + ")..(" + fixed(real_of(t, "x1"), 0) + ", " +
           fixed(real_of(t, "y1"), 0) + ")";
    }
  } else if (types != nullptr) {
    s += "types";
    for (usize i = 0; i < types->size(); ++i)
      s += (i == 0 ? " " : ", ") + std::string((*types)[i].as_string());
  }
  s += ", held by " + text_of(l, "actor");
  if (!text_of(l, "task").empty()) s += " for task " + text_of(l, "task");
  return s;
}

bool schema_acquire_lease(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("lease.acquire", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "layer",
       "The layer to lease: a feature layer, or the target your proposal promotes into (an edit "
       "in a proposal is covered by a lease on its target).");
  note(s, "tiles", "Give tiles or object_types, not both.");
  if (!identity_schema(b, s, e)) return false;
  require(s, {"session", "layer"});
  return true;
}

void run_acquire_lease(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "lease.acquire", args, false, r, out)) return;
  const f64 seconds = static_cast<f64>(static_cast<i64>(real_of(r, "expires_unix_ms")) -
                                       static_cast<i64>(real_of(r, "acquired_unix_ms"))) /
                      1000.0;
  out.summary = "Acquired " + lease_text(r) + ", for " + fixed(seconds, 0) +
                " s. renew_lease extends it; release_lease gives it back when the work is done.";
  out.data = r;
}

bool schema_renew_lease(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("lease.renew", s, e)) return false;
  note(s, "lease", "The id acquire_lease returned.");
  if (!identity_schema(b, s, e)) return false;
  require(s, {"session", "lease"});
  return true;
}

void run_renew_lease(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "lease.renew", args, false, r, out)) return;
  out.summary = "Renewed " + lease_text(r) + "; it now expires at " +
                std::to_string(static_cast<i64>(real_of(r, "expires_unix_ms"))) + " (unix ms).";
  out.data = r;
}

bool schema_release_lease(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("lease.release", s, e)) return false;
  note(s, "lease", "The id acquire_lease returned.");
  if (!identity_schema(b, s, e)) return false;
  require(s, {"session", "lease"});
  return true;
}

void run_release_lease(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "lease.release", args, false, r, out)) return;
  out.summary = "Released " + lease_text(r) + ".";
  out.data = r;
}

bool schema_leases(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("lease.list", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  require(s, {"session"});
  return true;
}

void run_leases(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("lease.list", args, r, out)) return;
  const JsonValue* list = r.find("leases");
  const usize n = list != nullptr ? list->size() : 0;
  out.summary = std::string(bool_of(r, "required") ? "Edits in this document need a lease. "
                                                   : "Edits in this document need no lease. ") +
                std::to_string(n) + " live lease(s)" + (n > 0 ? ":" : ".");
  const i64 now = static_cast<i64>(real_of(r, "now_unix_ms"));
  for (usize i = 0; i < n; ++i) {
    const JsonValue& l = (*list)[i];
    out.summary +=
        "\n  " + lease_text(l) + ", " +
        fixed(static_cast<f64>(static_cast<i64>(real_of(l, "expires_unix_ms")) - now) / 1000.0, 0) +
        " s left";
  }
  out.data = r;
}

bool schema_propose_layer(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.propose_layer", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "target", "layers lists the document's layers.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "name", "target", "attribution"});
  return true;
}

void run_propose_layer(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.propose_layer", args, true, r, out)) return;
  out.summary = "Proposal " + text_of(args, "name") + " over " + text_of(args, "target") +
                " is open and yours" +
                (bool_of(args, "edit", true) ? "; it is the edit layer, so the editing tools write "
                                               "to it"
                                             : "") +
                ". When the work is done, promote merges it into " + text_of(args, "target") +
                ". " + layers_text(r.find("layers") != nullptr ? *r.find("layers") : JsonValue());
  out.data = r;
}

bool schema_promote(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.promote", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "proposal", "The proposal layer's name; layers shows each proposal's owner and state.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "proposal", "attribution"});
  return true;
}

void run_promote(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.promote", args, true, r, out)) return;
  const JsonValue* conflicts = r.find("conflicts");
  const JsonValue* validation = r.find("validation");
  const usize nc = conflicts != nullptr ? conflicts->size() : 0;
  const usize nv = validation != nullptr ? validation->size() : 0;
  std::string details;
  for (usize i = 0; i < nc && i < 20; ++i) {
    const JsonValue& c = (*conflicts)[i];
    details += "\n  conflict " + text_of(c, "kind") + " on " + text_of(c, "object") +
               (text_of(c, "property").empty() ? "" : "." + text_of(c, "property"));
  }
  for (usize i = 0; i < nv && i < 20; ++i) {
    const JsonValue& d = (*validation)[i];
    details += "\n  " + text_of(d, "path") + ": " + text_of(d, "message");
  }
  if (nc + nv > 40) details += "\n  ... (the whole list is in the result)";
  const std::string times = " Merge " + fixed(real_of(r, "merge_ms"), 1) + " ms, validation " +
                            fixed(real_of(r, "validate_ms"), 1) + " ms, commit " +
                            fixed(real_of(r, "commit_ms"), 1) + " ms.";
  if (bool_of(r, "promoted")) {
    out.summary = "Promoted " + text_of(r, "proposal") + " into " + text_of(r, "target") + ": " +
                  std::to_string(uint_of(r, "records")) + " record(s) rewritten, " +
                  std::to_string(uint_of(r, "applied_proposal")) + " change(s) from the proposal" +
                  (nc > 0 ? ", " + std::to_string(nc) + " conflict(s) settled by prefer" : "") +
                  ". Journal patches " + std::to_string(uint_of(r, "patch_index")) + " and " +
                  std::to_string(uint_of(r, "cleared_patch_index")) +
                  " (undo with steps 2 takes it back); the proposal is empty and closed." + times +
                  details;
    out.data = r;
    return;
  }
  if (bool_of(r, "ok")) {
    out.summary = "Dry run: " + text_of(r, "proposal") + " would promote cleanly into " +
                  text_of(r, "target") + " (" + std::to_string(uint_of(r, "records")) +
                  " record(s)); nothing was committed." + times + details;
    out.data = r;
    return;
  }
  fail(out,
       "Not promoted: " + text_of(r, "refused") + " (" + std::to_string(nc) + " conflict(s), " +
           std::to_string(nv) + " new validation problem(s))." + details,
       nc > 0 ? "A person or a director decides: promote again with prefer \"Target\" (keep what "
                "the target has), \"Proposal\" or \"Base\"; validation problems need edits to the "
                "proposal."
              : "Change the proposal so the merged world validates, then promote again.");
  out.data.set("result", r);
}

// ---- a client's transactions (plan 06 §6.4) ---------------------------------------------------

std::string transaction_text(const JsonValue& t) {
  return "transaction " + std::to_string(uint_of(t, "id")) + " on " + text_of(t, "layer") + " (" +
         std::to_string(uint_of(t, "commands")) + " command(s) staged)";
}

bool schema_begin_transaction(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.begin", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "layer", "The layer every staged change edits; omit it for the edit layer.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "attribution"});
  return true;
}

void run_begin_transaction(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.begin", args, true, r, out)) return;
  out.summary = "Opened " + transaction_text(r) + ". Pass transaction " +
                std::to_string(uint_of(r, "id")) +
                " to create_object, set_property, reparent, delete_object or apply to stage a "
                "change; commit lands them all as one patch, rollback drops them all.";
  out.data = r;
}

bool schema_end_transaction(Bridge& b, const char* method, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema(method, s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "transaction", "The id begin_transaction returned.");
  if (!identity_schema(b, s, e)) return false;
  require(s, {"session", "transaction"});
  return true;
}

bool schema_commit(Bridge& b, JsonValue& s, std::string& e) {
  return schema_end_transaction(b, "doc.commit", s, e);
}

void run_commit(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.commit", args, false, r, out)) return;
  const std::string t = std::to_string(uint_of(args, "transaction"));
  if (bool_of(r, "committed")) {
    out.summary = "Committed transaction " + t + " as journal patch " +
                  std::to_string(uint_of(r, "patch_index")) + " (" +
                  std::to_string(uint_of(r, "applied")) +
                  " command(s)); one undo takes all of it back.";
    out.data = r;
    return;
  }
  std::string problems;
  const JsonValue* diagnostics = r.find("diagnostics");
  const usize count = diagnostics != nullptr ? diagnostics->size() : 0;
  for (usize i = 0; i < count && i < 20; ++i) {
    problems +=
        "\n  " + text_of((*diagnostics)[i], "path") + ": " + text_of((*diagnostics)[i], "message");
  }
  if (count == 0) {
    out.summary = "Transaction " + t + " held nothing; it is closed and nothing was journaled.";
    out.data = r;
    return;
  }
  fail(out,
       "Nothing landed: " + std::to_string(count) +
           " staged command(s) no longer apply (the document changed under them)." + problems,
       "The transaction is still open. rollback drops it; or roll back, read the objects again "
       "and stage the work anew.");
  out.data.set("result", r);
}

bool schema_rollback(Bridge& b, JsonValue& s, std::string& e) {
  return schema_end_transaction(b, "doc.rollback", s, e);
}

void run_rollback(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.rollback", args, false, r, out)) return;
  out.summary = "Rolled back " + transaction_text(r) + ": nothing it staged landed.";
  out.data = r;
}

bool schema_transactions(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.transactions", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  require(s, {"session"});
  return true;
}

void run_transactions(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.transactions", args, r, out)) return;
  const JsonValue* list = r.find("transactions");
  const usize n = list != nullptr ? list->size() : 0;
  out.summary = std::to_string(n) + " open transaction(s)" + (n > 0 ? ":" : ".");
  for (usize i = 0; i < n; ++i) {
    const JsonValue& t = (*list)[i];
    const JsonValue* who = t.find("attribution");
    out.summary += "\n  " + transaction_text(t) + ", opened by " +
                   (who != nullptr ? text_of(*who, "actor") : std::string());
  }
  out.data = r;
}

// ---- place_asset and instantiate_template (plan 06 §6.9) ---------------------------------------

bool schema_place_asset(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.place_asset", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "transaction",
       "An open transaction's id (begin_transaction) to stage the placements in.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "asset", "placements", "attribution"});
  return true;
}

bool schema_instantiate_template(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.instantiate_template", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "transaction", "An open transaction's id (begin_transaction) to stage the copy in.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "root", "attribution"});
  return true;
}

void run_placed(Bridge& b, const char* method, const char* verb, const JsonValue& args,
                ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, method, args, true, r, out)) return;
  const JsonValue* apply = r.find("apply");
  const JsonValue* ids = r.find("ids");
  const usize n = ids != nullptr ? ids->size() : 0;
  const bool staged = apply != nullptr && uint_of(*apply, "transaction") != 0;
  const bool landed = apply != nullptr &&
                      (bool_of(*apply, "committed") || (staged && uint_of(*apply, "applied") > 0));
  if (!landed) {
    std::string problems;
    const JsonValue* d = apply != nullptr ? apply->find("diagnostics") : nullptr;
    for (usize i = 0; d != nullptr && i < d->size() && i < 20; ++i)
      problems += "\n  " + text_of((*d)[i], "path") + ": " + text_of((*d)[i], "message");
    fail(out, std::string("Nothing was ") + (staged ? "staged:" : "committed:") + problems,
         "Fix what the diagnostics name; an id that already exists wants another seed.");
    out.data.set("result", r);
    return;
  }
  out.summary =
      std::string(verb) + " " + std::to_string(n) + " record(s)" +
      (staged ? ", staged in transaction " + std::to_string(uint_of(*apply, "transaction"))
              : ", committed as journal patch " + std::to_string(uint_of(*apply, "patch_index"))) +
      ". Their ids are in ids, in the order asked.";
  out.data = r;
}

void run_place_asset(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_placed(b, "doc.place_asset", "Placed", args, out);
}

void run_instantiate_template(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  run_placed(b, "doc.instantiate_template", "Copied", args, out);
}

// ---- describe_document (plan 06 §6.6's describe; `describe` is schema.describe's) ---------------

bool schema_describe_document(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.describe", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "id", "An object to describe; objects lists them. Give one of id, tile and region.");
  require(s, {"session"});
  return true;
}

void run_describe_document(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.describe", args, r, out)) return;
  // The host's own sentence, then what to ask for when the bounds left records out.
  out.summary = text_of(r, "summary");
  const std::string bound = text_of(r, "bound");
  if (bound == "max_records" || bound == "max_bytes")
    out.summary += " Raise " + bound + ", or describe a smaller part, to list the rest.";
  out.data = r;
}

// ---- query (plan 06 §6.6's structured query over the document) ---------------------------------

bool schema_query(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.query", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "after", "The next a call returned, to read the following page.");
  require(s, {"session"});
  return true;
}

void run_query(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.query", args, r, out)) return;
  const JsonValue* rows = r.find("rows");
  const usize n = rows != nullptr ? rows->size() : 0;
  out.summary = std::to_string(n) + " row(s) of " + std::to_string(uint_of(r, "candidates")) +
                " candidate(s), " + std::to_string(uint_of(r, "examined")) + " examined.";
  if (!bool_of(r, "complete"))
    out.summary += " The page ended at " + text_of(r, "bound") +
                   "; pass next as after to go on from " + text_of(r, "next") + ".";
  out.data = r;
}

// ---- blobs and checkpoints (roadmap D13, D14, A49; protocol.md, "Blobs and checkpoints") --------

// The attribution of a blob tool: the generated type and the flags' defaults, the rationale
// optional — a put or a collection changes no record, so there is no patch for it to explain.
bool who_schema(Bridge& b, JsonValue& s, std::string& e, std::string_view what) {
  if (!identity_schema(b, s, e)) return false;
  props(s).find("attribution")->set("description", JsonValue(what));
  return true;
}

std::string blob_text(const JsonValue& ref) {
  std::string s =
      "blob " + text_of(ref, "blob") + " (" + std::to_string(uint_of(ref, "size")) + " bytes";
  if (!text_of(ref, "media").empty()) s += ", " + text_of(ref, "media");
  return s + ")";
}

bool schema_put_blob(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.put_blob", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "path",
       "Give path or data_base64, not both. A file written elsewhere goes in by copying it under "
       "the document's directory first, which spares the base64 round trip.");
  note(s, "data_base64", "For bytes you hold yourself, a few megabytes at most.");
  if (!who_schema(b, s, e, "Who puts the bytes: the actor, the role and the task.")) return false;
  require(s, {"session"});
  return true;
}

void run_put_blob(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.put_blob", args, false, r, out)) return;
  const JsonValue* ref = r.find("ref");
  out.summary = std::string(bool_of(r, "created") ? "Stored " : "The store already held ") +
                blob_text(ref != nullptr ? *ref : JsonValue()) +
                ". Set ref, as it stands in the result, as (part of) a property's value with "
                "set_property or apply: an edit naming a blob the store lacks is refused, and "
                "collect_blobs removes one nothing names once it is older than min_age_s (an hour "
                "by default), so commit the reference soon.";
  out.data = r;
}

bool schema_read_blob(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.blob", s, e)) return false;
  // The bytes never come through the JSON line: the bridge copies the file (apps.md, "Blobs reach
  // an agent as a file").
  drop(s, "data");
  note(s, "session", "The session id open_session returned.");
  note(s, "blob", "The blob a BlobRef in a property names, or the name put_blob answered.");
  require(s, {"session", "blob"});
  return true;
}

// Whether the file at `path` is the blob: its length `size` and its SHA-256 `name`.
bool is_blob_file(const std::string& path, std::string_view name, u64 size) {
  std::error_code ec;
  if (std::filesystem::file_size(native(path), ec) != size || ec) return false;
  std::ifstream in(native(path), std::ios::binary);
  if (!in.good()) return false;
  Sha256 hash;
  std::string chunk(usize{1} << 20, '\0');
  while (in) {
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const usize got = static_cast<usize>(in.gcount());
    if (got == 0) break;
    hash.update(std::string_view(chunk.data(), got));
  }
  return !in.bad() && sha256_hex(hash.finish()) == name;
}

// Copies `from` to `to` through a sibling file renamed into place, hashing the bytes on the way,
// and keeps the copy only when its SHA-256 is `name` and its length `size`: the host checked the
// store's file, and this checks that the copy is that file. A `to` that is the blob already is
// left as it is — a reader may hold it open, which Windows will not replace under it.
bool copy_checked(const std::string& from, const std::string& to, std::string_view name, u64 size,
                  std::string& error) {
  if (is_blob_file(to, name, size)) return true;
  char unique[33] = {};
  Id128::generate().to_hex(unique);
  const std::string part = to + "." + std::string(unique, 32) + ".part";
  std::error_code ec;
  {
    std::ifstream in(native(from), std::ios::binary);
    std::ofstream file(native(part), std::ios::binary | std::ios::trunc);
    if (!in.good() || !file.good()) {
      error = in.good() ? "cannot write the copy" : "cannot read the store's file";
      file.close();
      std::filesystem::remove(native(part), ec);
      return false;
    }
    Sha256 hash;
    u64 length = 0;
    std::string chunk(usize{1} << 20, '\0');
    while (in) {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const usize got = static_cast<usize>(in.gcount());
      if (got == 0) break;
      hash.update(std::string_view(chunk.data(), got));
      file.write(chunk.data(), static_cast<std::streamsize>(got));
      length += got;
    }
    file.close();
    if (in.bad() || !file.good()) {
      error = "the copy failed part-way";
    } else if (length != size || sha256_hex(hash.finish()) != name) {
      error = "the store's file changed under the copy: its bytes no longer hash to the name";
    }
  }
  if (!error.empty()) {
    std::filesystem::remove(native(part), ec);
    return false;
  }
  std::filesystem::rename(native(part), native(to), ec);
  if (ec) {
    error = "cannot move the copy into place: " + ec.message();
    std::filesystem::remove(native(part), ec);
    return false;
  }
  return true;
}

// The roots of the host this bridge started, as it started it (`BridgeOptions::roots`): the
// workspace, always "workspace" and writable, and each forwarded `--root <name>=<dir>[:rw]`. A path
// the host answers is `<root>://<relative>`, and this is how the bridge finds the file it names,
// through the same checks the host made (protocol.md, "The host's file roots"). False for a spec
// the bridge cannot read back, and the caller then asks the host for the bytes instead.
bool spawned_host_roots(const BridgeOptions& options, io::Roots& roots) {
  if (roots.add("workspace", options.workspace, true, false) != io::Status::Ok) return false;
  for (const std::string& spec : options.roots) {
    const usize eq = spec.find('=');
    if (eq == std::string::npos) return false;
    std::string_view dir = std::string_view(spec).substr(eq + 1);
    const bool writable = dir.size() > 3 && dir.substr(dir.size() - 3) == ":rw";
    if (writable) dir.remove_suffix(3);
    if (roots.add(std::string_view(spec).substr(0, eq), dir, writable, false) != io::Status::Ok)
      return false;
  }
  return true;
}

// Writes `bytes` to `to` through a sibling file renamed into place, when they are the blob: its
// SHA-256 `name` and its length `size`. A `to` that is the blob already is left as it is.
bool write_checked(const std::string& bytes, const std::string& to, std::string_view name, u64 size,
                   std::string& error) {
  if (is_blob_file(to, name, size)) return true;
  if (bytes.size() != size || sha256_hex(sha256(bytes)) != name) {
    error = "the host's bytes do not hash to the name";
    return false;
  }
  char unique[33] = {};
  Id128::generate().to_hex(unique);
  const std::string part = to + "." + std::string(unique, 32) + ".part";
  std::error_code ec;
  {
    std::ofstream file(native(part), std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file.good()) {
      error = "cannot write the copy";
      std::filesystem::remove(native(part), ec);
      return false;
    }
  }
  std::filesystem::rename(native(part), native(to), ec);
  if (ec) {
    error = "cannot move the copy into place: " + ec.message();
    std::filesystem::remove(native(part), ec);
    return false;
  }
  return true;
}

void run_read_blob(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.blob", without(args, {"data"}), r, out)) return;
  const JsonValue* ref = r.find("ref");
  const std::string name = ref != nullptr ? text_of(*ref, "blob") : std::string();
  const u64 size = ref != nullptr ? uint_of(*ref, "size") : 0;
  const std::string source = text_of(r, "path");
  // The name becomes a file name in the workspace, so it is held to the store's form here too.
  bool plain = name.size() == 64;
  for (const char c : name)
    plain = plain && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
  if (!plain) {
    fail(out, "the host answered no blob name", "Rebuild engine-mcp and engine-host together.");
    return;
  }
  // The host answers the blob's place as `<root>://<relative>`. The bridge reads it through the
  // roots of a host it started; an attached host's roots are its operator's, and a path no root
  // of the bridge's holds is not opened at all: the bytes then come inline, checked the same way.
  std::string from;
  if (b.options().connect_port == 0 && !source.empty()) {
    io::Roots roots;
    io::Admitted at;
    io::Refusal refused = io::Refusal::none;
    if (spawned_host_roots(b.options(), roots) &&
        roots.admit(source, {}, io::Access::read, at, refused))
      from = at.native;
  }
  std::string dir;
  if (!workspace_dir(b, "blobs", dir, out)) return;
  std::string why;
  bool copied = false;
  if (!from.empty()) {
    copied = copy_checked(from, dir + "/" + name, name, size, why);
  } else {
    JsonValue inline_params = without(args, {"data"});
    inline_params.set("data", JsonValue(true));
    JsonValue with_bytes;
    if (!b.call("doc.blob", inline_params, with_bytes, out)) return;
    std::string bytes;
    if (!base64_decode(text_of(with_bytes, "data_base64"), bytes)) {
      why = "the host's bytes were not base64";
    } else {
      copied = write_checked(bytes, dir + "/" + name, name, size, why);
    }
  }
  if (!copied) {
    fail(out, "blob " + name + " was not copied into the workspace: " + why,
         "Read it again; if it keeps failing, validate the document and check the disk.");
    return;
  }
  // In the portable form, as the host names a path (host_info names the workspace's directory),
  // never by a path of the machine.
  const std::string file = "workspace://blobs/" + name;
  out.data = JsonValue::object();
  if (ref != nullptr) out.data.set("ref", *ref);
  out.data.set("file", JsonValue(file));
  out.summary = blob_text(ref != nullptr ? *ref : JsonValue()) +
                ", its bytes checked against its name, is at " + file +
                " (blobs/ under the workspace, whose directory host_info names). Read it with "
                "your own tools; the name is the bytes' SHA-256, so the same blob is always the "
                "same file.";
}

bool schema_collect_blobs(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.collect_blobs", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "dry_run", "Run it once with dry_run true to see what would go.");
  if (!who_schema(b, s, e, "Who collects: the actor, the role and the task.")) return false;
  require(s, {"session"});
  return true;
}

std::string names_text(const JsonValue* names, usize most) {
  std::string s;
  const usize n = names != nullptr ? names->size() : 0;
  for (usize i = 0; i < n && i < most; ++i) {
    std::string_view v;
    if ((*names)[i].get_string(v)) s += "\n  " + std::string(v);
  }
  if (n > most) s += "\n  ... (" + std::to_string(n - most) + " more in the result)";
  return s;
}

void run_collect_blobs(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.collect_blobs", args, false, r, out)) return;
  const JsonValue* removed = r.find("removed");
  const JsonValue* missing = r.find("missing");
  const usize n = removed != nullptr ? removed->size() : 0;
  const usize m = missing != nullptr ? missing->size() : 0;
  out.summary = std::string(bool_of(args, "dry_run") ? "Dry run: would remove " : "Removed ") +
                std::to_string(n) + " blob(s), " + std::to_string(uint_of(r, "removed_bytes")) +
                " bytes, of " + std::to_string(uint_of(r, "stored")) + " stored (" +
                std::to_string(uint_of(r, "stored_bytes")) + " bytes); " +
                std::to_string(uint_of(r, "referenced")) + " name(s) referenced, " +
                std::to_string(uint_of(r, "kept_young")) +
                " unreferenced kept for being younger than min_age_s." + names_text(removed, 20);
  if (m > 0)
    out.summary += "\n" + std::to_string(m) +
                   " referenced blob(s) are missing from the store; rollback_to a checkpoint "
                   "that holds them writes them back:" +
                   names_text(missing, 20);
  out.data = r;
}

std::string checkpoint_text(const JsonValue& c) {
  const std::string id = text_of(c, "id");
  const JsonValue* who = c.find("attribution");
  std::string s = "checkpoint " + id.substr(0, 12) + " \"" + text_of(c, "label") + "\"";
  if (who != nullptr) {
    s += " by " + text_of(*who, "actor");
    if (!text_of(*who, "rationale").empty()) s += " (" + text_of(*who, "rationale") + ")";
  }
  return s + ", journal " + std::to_string(uint_of(c, "undo_position")) + " of " +
         std::to_string(uint_of(c, "journal_length"));
}

bool schema_checkpoint(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.checkpoint", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "attribution"});
  return true;
}

void run_checkpoint(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.checkpoint", args, true, r, out)) return;
  out.summary = "Took " + checkpoint_text(r) + ": the document as saved, its layers and blobs. " +
                "rollback_to with checkpoint " + text_of(r, "id") +
                " makes the accepted layers what it holds again.";
  out.data = r;
}

bool schema_checkpoints(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.checkpoints", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  require(s, {"session"});
  return true;
}

void run_checkpoints(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!b.call("doc.checkpoints", args, r, out)) return;
  out.data = r;
  if (!bool_of(r, "available")) {
    out.summary = "Checkpoints are not available where the host runs: " + text_of(r, "git") +
                  ". They need git on its PATH (or ENGINE_GIT naming one); the document tools "
                  "still work.";
    return;
  }
  const JsonValue* list = r.find("checkpoints");
  const usize n = list != nullptr ? list->size() : 0;
  out.summary = n == 0 ? std::string("No checkpoints yet; checkpoint takes one.")
                       : std::to_string(n) + " checkpoint(s), newest first:";
  for (usize i = 0; i < n; ++i)
    out.summary += "\n  " + checkpoint_text((*list)[i]);
}

bool schema_rollback_to(Bridge& b, JsonValue& s, std::string& e) {
  if (!b.schemas().params_schema("doc.rollback_to", s, e)) return false;
  note(s, "session", "The session id open_session returned.");
  note(s, "checkpoint", "checkpoints lists the ids.");
  note(s, "dry_run", "Run it once with dry_run true to see what each layer would become.");
  if (!attribution_schema(b, s, e)) return false;
  require(s, {"session", "checkpoint", "attribution"});
  return true;
}

void run_rollback_to(Bridge& b, const JsonValue& args, ToolOutcome& out) {
  JsonValue r;
  if (!call_attributed(b, "doc.rollback_to", args, true, r, out)) return;
  const JsonValue* c = r.find("checkpoint");
  const std::string to = c != nullptr ? checkpoint_text(*c) : std::string("the checkpoint");
  const u64 patches = uint_of(r, "patches");
  if (bool_of(r, "dry_run")) {
    out.summary = "Dry run: rolling back to " + to +
                  " would change these layers; nothing was "
                  "committed.";
  } else {
    out.summary = "Rolled back to " + to + " as " + std::to_string(patches) + " journal patch(es)" +
                  (patches > 0 ? "; undo with steps " + std::to_string(patches) + " takes it back."
                               : ": the accepted layers already held it.");
  }
  if (const u64 restored = uint_of(r, "blobs_restored"); restored > 0)
    out.summary += " " + std::to_string(restored) + " collected blob(s) written back.";
  const JsonValue* layers = r.find("layers");
  for (usize i = 0; layers != nullptr && i < layers->size(); ++i) {
    const JsonValue& l = (*layers)[i];
    out.summary += "\n  " + text_of(l, "layer") + ": " + text_of(l, "action") + ", " +
                   std::to_string(uint_of(l, "records")) + " record(s)" +
                   (bool_of(l, "repartitioned") ? ", storage form put back" : "");
  }
  out.data = r;
}

constexpr ToolDef k_tools[] = {
    {"open_session", "Open a document",
     "Open a document directory and get the session id the document tools take. Pass create: "
     "true to make a new document (one base layer) where there is none. Opening a document this "
     "host already has open returns the same session.",
     "session.open", false, false, true, &schema_open_session, &run_open_session},
    {"close_session", "Close a document",
     "Close a session. Everything it committed is already on disk; this only releases the "
     "host's copy.",
     "session.close", false, false, true, &schema_close_session, &run_close_session},
    {"list_sessions", "List open documents",
     "The sessions this host has open: each document's path, name, layers, journal length and "
     "undo position.",
     "session.list", true, false, true, &schema_list_sessions, &run_list_sessions},
    {"layers", "List layers",
     "A document's layer stack, weakest first: each layer's role, record count and storage form, "
     "and which one edits go to.",
     "doc.layers", true, false, true, &schema_layers, &run_layers},
    {"add_layer", "Add a layer",
     "Append a layer on top of the stack, where it overrides everything below. It becomes the "
     "edit layer unless edit is false. A partition stores it as tile files.",
     "doc.add_layer", false, false, false, &schema_add_layer, &run_add_layer},
    {"set_edit_layer", "Choose the edit layer",
     "Choose the layer that create_object, set_property, reparent, delete_object and apply "
     "write to.",
     "doc.set_edit_layer", false, false, true, &schema_set_edit_layer, &run_set_edit_layer},
    {"objects", "List objects",
     "Live objects with their composed properties (every layer applied), filtered by type or "
     "parent, a page at a time: pass the next_cursor a call returned to get the next page. "
     "detail \"summary\" leaves the values out.",
     "doc.objects", true, false, true, &schema_objects, &run_objects},
    {"get", "Get an object",
     "One live object composed across the layers: its type, parent, every property, and the "
     "layer that defines it.",
     "doc.get", true, false, true, &schema_get, &run_get},
    {"create_object", "Create an object",
     "Create one object in the edit layer as one undoable transaction, with initial properties. "
     "The id is generated when omitted and returned. Needs attribution.rationale.",
     "doc.apply", false, false, false, &schema_create_object, &run_create_object},
    {"set_property", "Set a property",
     "Set one property of an object in the edit layer (an override, when a weaker layer defines "
     "the object) as one undoable transaction. Needs attribution.rationale.",
     "doc.apply", false, false, true, &schema_set_property, &run_set_property},
    {"reparent", "Move an object",
     "Put an object under another parent, or at the root when parent is omitted, as one undoable "
     "transaction. A move that would make a cycle is refused. Needs attribution.rationale.",
     "doc.apply", false, false, true, &schema_reparent, &run_reparent},
    {"delete_object", "Delete an object",
     "Delete an object as one undoable transaction: removed when the edit layer defines it, "
     "hidden by a tombstone when a weaker layer does. Needs attribution.rationale.",
     "doc.apply", false, true, true, &schema_delete_object, &run_delete_object},
    {"apply", "Apply commands",
     "Apply a batch of commands as one transaction: CreateObject, DeleteObject, SetProperty, "
     "ClearProperty, SetParent, RemoveRecord or RestoreRecord (the kind enum says what each "
     "reads). With atomic (the default) one failing command rolls back the batch and every "
     "diagnostic is reported. Needs attribution.rationale.",
     "doc.apply", false, true, false, &schema_apply, &run_apply},
    {"undo", "Undo",
     "Undo the last committed transactions (steps, default 1). Saved to disk at once; redo "
     "brings them back until the next commit.",
     "doc.undo", false, false, false, &schema_undo, &run_undo},
    {"redo", "Redo", "Redo transactions undone since the last commit.", "doc.redo", false, false,
     false, &schema_redo, &run_redo},
    {"journal", "Read the journal",
     "Committed transactions, oldest first, with who made each and why (actor, role, task, "
     "rationale), a page at a time. detail \"full\" adds each patch's forward and inverse "
     "commands.",
     "doc.journal", true, false, true, &schema_journal, &run_journal},
    {"diff", "Diff two layers",
     "The commands that would turn one layer into another: what the second says that the first "
     "does not, layer against layer and not as composed. The answer opens with what they change in "
     "words, records counted by kind of change, type and tile (one record under each kind that "
     "applies to it), with the first changed values in data.summary; what an author wrote stands "
     "in quotes there unless it is a plain word. The commands follow a page at a time.",
     "doc.diff", true, false, true, &schema_diff, &run_diff},
    {"merge_layers", "Merge layers",
     "Three-way structural merge, per object and per property: the changes ours and theirs each "
     "made from base, written into output_layer as one undoable transaction. Conflicts are "
     "reported rather than refused, and prefer says which side wins them. The host records its "
     "own attribution for a merge.",
     "doc.merge", false, true, false, &schema_merge, &run_merge},
    {"validate", "Validate the document",
     "Check every record against the schema registry — unknown types and properties, values of "
     "the wrong type, missing parents, cycles — and list the problems a page at a time.",
     "doc.validate", true, false, true, &schema_validate, &run_validate},
    {"describe", "Describe a type or method",
     "Explain a schema type (its fields with their types, defaults and documentation, or an "
     "enum's values) or a protocol method (its documentation and its parameter and result types, "
     "described).",
     "schema.describe", true, false, true, &schema_describe, &run_describe},
    {"list_schema", "List types and methods",
     "The schema types the engine knows — the object types create_object takes among them — "
     "filtered by namespace and a page at a time, and the protocol's method catalogue with the "
     "tools that call each method.",
     "schema.types engine.methods", true, false, true, &schema_list_schema, &run_list_schema},
    {"capture", "Capture a frame",
     "Render one frame offscreen into the workspace: color as PNG, and any of ids (the entity-ID "
     "buffer: instance, cluster and triangle per pixel), depth and normals, and to measure with, "
     "as raw f32: depth_m (metres along the view's axis) and position_from_eye (the point under "
     "the pixel from the result's eye). Give load (a mesh, a scene file or a procedural scene, "
     "with render settings) or the scene id an earlier render call returned; the same load twice "
     "is loaded once. Returns file:// URIs to read with your own tools, never pixels.",
     "render.load render.capture", false, false, true, &schema_capture, &run_capture},
    {"benchmark", "Benchmark a scene",
     "Render a scene for a number of frames with the camera still, or fly a camera path, and "
     "report GPU milliseconds per pass, CPU milliseconds per frame, visible cluster counts and "
     "what else the machine was doing. The whole result goes to <workspace>/benchmarks/"
     "<name>.json. Numbers taken beside other GPU work are upper bounds.",
     "render.load render.benchmark", false, false, false, &schema_benchmark, &run_benchmark},
    {"compare", "Compare two images",
     "The perceptual difference between two images — FLIP, the primary number, with PSNR and "
     "SSIM — and a FLIP heat map in the workspace. Takes paths or the file:// URIs other tools "
     "returned. Needs no GPU.",
     "render.compare", false, false, true, &schema_compare, &run_compare},
    {"evaluate", "Evaluate against the reference",
     "Render the same frame through the real-time path and the reference path tracer, compare "
     "them, and write both pictures and the heat maps into the workspace: the accept-or-reject "
     "measurement of plan 04 section 4.8 in one call. Needs a GPU with cluster acceleration "
     "structures (NVIDIA RTX).",
     "render.load render.evaluate", false, false, false, &schema_evaluate, &run_evaluate},
    {"scenes", "List loaded scenes",
     "The scenes the host holds for the render tools: each id with what it was loaded from (and "
     "the load that made it), its counts, whether it has been drawn and at what size, and what "
     "this process uses of the GPU's memory. A scene stays loaded until unload releases it.",
     "render.scenes", true, false, true, &schema_scenes, &run_scenes},
    {"unload", "Unload a scene",
     "Release a scene the render tools loaded: its GPU buffers, textures, acceleration "
     "structures, renderer and host memory. The id names nothing afterwards, and the same load "
     "given to a render tool loads it again. Use it in a long session that looks at many scenes.",
     "render.unload", false, true, true, &schema_unload, &run_unload},
    {"get_logs", "Read the host's log",
     "Log records from the host's ring, oldest first, from a sequence number on; pass the "
     "returned next as since to continue. Filter by minimum level and category.",
     "log.tail", true, false, true, &schema_get_logs, &run_get_logs},
    {"adapters", "List GPUs",
     "The machine's Vulkan devices and whether the renderer can run on each: its tier, and what "
     "blocks or degrades it. The full requirements report goes to <workspace>/adapters.json.",
     "gpu.adapters", true, false, true, &schema_adapters, &run_adapters},
    {"displays", "List display outputs",
     "Every display output Windows reports, with whether HDR is on, its minimum, peak and "
     "full-frame luminance, the SDR white level, and the formats and colour spaces a window on it "
     "is offered (HDR10, scRGB). Shows no window and changes no display setting. The full result "
     "goes to <workspace>/displays.json.",
     "gpu.displays", true, false, true, &schema_displays, &run_displays},
    {"host_info", "About the host",
     "What the bridge is talking to: the engine-host's version, build, process id, uptime, "
     "generation and method count, the workspace directory, the default attribution, the call "
     "deadlines, and the MCP version agreed.",
     "engine.info engine.ping", true, false, true, &schema_host_info, &run_host_info},
    {"build_content", "Build content",
     "Build a glTF/GLB file or a manifest into .clusters containers with the derived-data cache "
     "and the identity skip; metrics go to <workspace>/builds.",
     "content.build", false, false, true, &schema_build_content, &run_build_content},
    {"events", "Read events",
     "What happened to a document, a page at a time: its journal's commits with attribution and, "
     "when there is one, the world's event log.",
     "session.events", true, false, true, &schema_events, &run_events},
    {"budgets", "Read budgets",
     "The budgets the engine knows and what uses them (renderer, audio, memory, GPU), by stable "
     "name, with limit, use, unit and source.",
     "engine.budgets", true, false, true, &schema_budgets, &run_budgets},
    {"profile_start", "Start profiling",
     "Start the host's frame capture: every frame it draws from now on (capture, benchmark), "
     "its GPU passes, CPU spans and zones, until profile_stop.",
     "profile.start", false, false, false, &schema_profile_start, &run_profile_start},
    {"profile_report", "Read the frame report",
     "The running or last frame capture's report: per GPU pass, CPU span and zone, median, p95, "
     "p99 and max ms a frame over a window, bounded by max_series; out_dir writes the trace.",
     "profile.report", false, false, true, &schema_profile_report, &run_profile_report},
    {"profile_stop", "Stop profiling",
     "Stop the frame capture and return its report; out_dir writes the trace for Perfetto.",
     "profile.stop", false, false, false, &schema_profile_stop, &run_profile_stop},
    {"run_headless", "Run headless",
     "Materialize the session's document into its runtime world and step it at the fixed step "
     "with no rendering, for game seconds or until a predicate over document properties and live "
     "components holds; what systems change in writable fields is committed back.",
     "session.run_headless", false, false, false, &schema_run_headless, &run_run_headless},
    {"materialize", "Materialize",
     "Materialize the session's document into its runtime world now and report which record "
     "types mapped, what became an entity, what was skipped and why, and every mapping.",
     "session.materialize", false, false, true, &schema_materialize, &run_materialize},
    {"state_hash", "Hash the world's state",
     "The persistent-state hash of a session's world: its clock, its document's live records and "
     "its store's events, projections and snapshots, as one number and its parts. Two runs of a "
     "world agree on it exactly when they left the same persistent state: what a replay compares.",
     "session.state_hash", true, false, true, &schema_state_hash, &run_state_hash},
    {"save_game", "Save the world",
     "Save a session's running world into a new directory: its document, a backup of its store, "
     "its clock, the streamed world's observers and tiles, the player's input so far, and a "
     "save.json naming and hashing every file. Changes nothing in the session.",
     "session.save_game", false, false, false, &schema_save_game, &run_save_game},
    {"load_game", "Load a saved world",
     "Open a new session on a save, copied into a new directory, with the world at the save's "
     "tick so run_headless continues the run. Refuses a save newer than this engine or whose "
     "files do not match its manifest, naming what is wrong; migrates an older one.",
     "session.load_game", false, false, false, &schema_load_game, &run_load_game},
    {"run_tests", "Run the engine's checks",
     "Run the document, tissue and content validators that are safe inside the host and get one "
     "structured report. It is OK, FAILED or NOT CHECKED: the last means no error check failed but "
     "a part of the tissue could not be checked, which is not a pass; not_checked names each "
     "region and why. An outcome an older host did not report, or one this tool does not "
     "understand, is said and is not a pass either.",
     "engine.run_tests", true, false, true, &schema_run_tests, &run_run_tests},
    {"acquire_lease", "Acquire a lease",
     "Claim tiles (or object types) of a layer for a time before editing them. Refused at once, "
     "naming the holder, when another agent's live lease overlaps: that is the point, a conflict "
     "found before the work rather than at its merge. A document that requires leases refuses an "
     "edit no lease of yours covers.",
     "lease.acquire", false, false, false, &schema_acquire_lease, &run_acquire_lease},
    {"renew_lease", "Renew a lease",
     "Extend a lease you hold by a new time to live from now, before it expires.", "lease.renew",
     false, false, true, &schema_renew_lease, &run_renew_lease},
    {"release_lease", "Release a lease",
     "Give back a lease you hold, so that others can take those tiles or types.", "lease.release",
     false, false, true, &schema_release_lease, &run_release_lease},
    {"leases", "List leases",
     "Every live lease of a document — who holds which tiles or types of which layer, for which "
     "task, until when — and whether edits there require one. Visible to everyone.",
     "lease.list", true, false, true, &schema_leases, &run_leases},
    {"propose_layer", "Open a proposal layer",
     "Open a layer of your own over a target layer and make it the edit layer: your work lands "
     "there, readable by everyone and writable by you alone, until promote merges it into the "
     "target. Reopens a closed proposal of yours by name.",
     "doc.propose_layer", false, false, false, &schema_propose_layer, &run_propose_layer},
    {"promote", "Promote a proposal",
     "Merge a proposal into its target by structural three-way merge, validate the merged world "
     "first, and commit it as one journaled promotion; refused, with every conflict and new "
     "validation problem, unless prefer settles the conflicts. dry_run reports without "
     "committing. A role whose work needs review cannot promote.",
     "doc.promote", false, false, false, &schema_promote, &run_promote},
    {"begin_transaction", "Begin a transaction",
     "Open a transaction on a layer: changes made with its id are checked and staged, invisible "
     "to everyone, and land together as one undoable patch at commit or vanish together at "
     "rollback. It lapses (rolled back) after ttl_seconds without a change. Needs "
     "attribution.rationale, which the patch records.",
     "doc.begin", false, false, false, &schema_begin_transaction, &run_begin_transaction},
    {"commit", "Commit a transaction",
     "Land everything a transaction staged as one journal patch. When a staged change no longer "
     "applies, or a lease or role now refuses it, nothing lands and the transaction stays open.",
     "doc.commit", false, false, false, &schema_commit, &run_commit},
    {"rollback", "Roll back a transaction",
     "Drop an open transaction and everything it staged; the document does not change.",
     "doc.rollback", false, true, false, &schema_rollback, &run_rollback},
    {"transactions", "List transactions",
     "The document's open transactions: who opened each, on which layer, how much it holds and "
     "when it lapses.",
     "doc.transactions", true, false, true, &schema_transactions, &run_transactions},
    {"place_asset", "Place an asset",
     "Place a mesh (.gltf, .glb or .clusters, checked to exist and read as one) any number of "
     "times as engine.scene.MeshPlacement records in one undoable transaction, or staged into an "
     "open one. Ids are generated from seed when omitted. Needs attribution.rationale.",
     "doc.place_asset", false, false, false, &schema_place_asset, &run_place_asset},
    {"instantiate_template", "Instantiate a template",
     "Copy an object and its live descendants under fresh ids, every world position moved by "
     "offset, with a TemplateOrigin record of which copy came from which source. The copy is "
     "not live: editing the template later changes nothing here. Needs attribution.rationale.",
     "doc.instantiate_template", false, false, false, &schema_instantiate_template,
     &run_instantiate_template},
    {"describe_document", "Describe part of a document",
     "Before editing: one object (with its children, or its whole subtree at detail Full), one "
     "tile, or a rectangle of tiles, as a sentence, counts by type and the records (id, type, "
     "name, parent, place, child count; properties at Full), bounded by max_records and "
     "max_bytes with what was left out counted. describe explains schema types instead.",
     "doc.describe", true, false, true, &schema_describe_document, &run_describe_document},
    {"query", "Query the document",
     "The live records that pass a structured filter — type patterns, property tests (equals, "
     "at_least, at_most, prefix, exists; name[i] for an array element), parent, and all, any, "
     "not — narrowed by parent or region, in id order a page at a time with the fields asked "
     "for. Bounded by max_rows, max_examined, max_ms and max_bytes; pass next as after to go "
     "on.",
     "doc.query", true, false, true, &schema_query, &run_query},
    {"put_blob", "Store a blob",
     "Put bytes in the document's blob store, named by their SHA-256, from a file under the "
     "document's directory (path, relative to it) or inline (data_base64), and get the BlobRef a "
     "property holds instead of the bytes. Putting bytes the store holds already changes nothing.",
     "doc.put_blob", false, false, true, &schema_put_blob, &run_put_blob},
    {"read_blob", "Read a blob",
     "Copy a blob out of the document's store into the workspace as blobs/<name>, its bytes "
     "checked against its name, and say where; the bytes never come back inline, whatever their "
     "size.",
     "doc.blob", true, false, true, &schema_read_blob, &run_read_blob},
    {"collect_blobs", "Collect unused blobs",
     "Remove the blobs nothing can bring back — no layer, no journal patch (undo history or redo "
     "tail), no open proposal's merge base and no open transaction names them — once older than "
     "min_age_s; dry_run reports without removing. Names referenced blobs the store lacks.",
     "doc.collect_blobs", false, true, true, &schema_collect_blobs, &run_collect_blobs},
    {"checkpoint", "Take a checkpoint",
     "Save the document and commit it — manifest, layers and blobs — to its directory's own git "
     "repository, labelled, with who took it and why; rollback_to returns to it. Needs git where "
     "the host runs. Needs attribution.rationale.",
     "doc.checkpoint", false, false, false, &schema_checkpoint, &run_checkpoint},
    {"checkpoints", "List checkpoints",
     "The document's checkpoints, newest first: each id, label, who took it and why, and the "
     "journal's position then; or why checkpoints are not available here.",
     "doc.checkpoints", true, false, true, &schema_checkpoints, &run_checkpoints},
    {"rollback_to", "Roll back to a checkpoint",
     "Make every accepted layer what a checkpoint held, as one journaled, undoable patch per "
     "layer it changes, each checked against the role and the leases before any lands; open "
     "proposals are kept. dry_run reports without committing. Needs attribution.rationale.",
     "doc.rollback_to", false, true, true, &schema_rollback_to, &run_rollback_to},
};

}  // namespace

std::span<const ToolDef> tool_table() noexcept { return {k_tools, std::size(k_tools)}; }

}  // namespace engine::mcp
