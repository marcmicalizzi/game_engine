#pragma once

// A placement record's content class, and the rule a transaction is held to over it (roadmap C63;
// docs/content-classes.md, "Where a class is declared, and by whom"; ADR-0073 decision 2).
//
// A `engine.scene.MeshPlacement` record may carry `content_classes`, the provenance sidecar's
// schema form: category name to level name, for the whole asset and per material. It raises the
// class of the mesh the record places and never lowers it, so what a transaction is checked for is
// a **fall** of the composed value: any category lower after the transaction than before it. Only
// a caller a credential made a person (`Caller::human_via`, policy.h) may make one.
//
// **Why the comparison is by name.** A record holds names, and a host is given no categories
// file: it knows the engine's three ladders and whatever ladders the data it read brought
// (`content_class::Categories::learn`). So a category whose ladder the session's table holds is
// ordered by it (a level the ladder lacks is its top, as everywhere), and one it does not hold is
// ordered only as far as a name allows without a ladder: nothing to something is a rise, the same
// names are no change, and any name gone is a fall, because it cannot be shown not to be one. A
// misspelt or unknown category therefore narrows what an agent may do and never widens it.

#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/doc/document.h>
#include <foundation/content_class/content_class.h>

#include <string>
#include <string_view>

namespace engine::protocol {

inline constexpr std::string_view k_content_classes_property = "content_classes";
inline constexpr std::string_view k_mesh_placement_type = "engine.scene.MeshPlacement";

// What one composed `content_classes` says, as the fall check orders it: per category, by name,
// every level above `none` the value gives it (the asset's and each material's, since v0 decides
// per mesh and a class declared on a material is the asset's too), sorted, each once. Cold data:
// built only for a placement that carries a class.
struct RecordClass {
  struct Category {
    std::string name;
    Vector<std::string> levels;
  };
  Vector<Category> categories;  // sorted by name
  // The value is there and is not the schema's form (not an object, a member that is not
  // `levels` or `materials`, a level that is not a string, a name no category may have): a class
  // that cannot be read is never `none`. `raw` is then the value as JSON, the one thing it can be
  // compared by.
  bool unreadable = false;
  std::string raw;

  bool none() const noexcept { return !unreadable && categories.empty(); }
};

// `value` null, or JSON null, is `none`: the record carries no class.
void read_record_class(const JsonValue* value, RecordClass& out);

// True when `after` is lower than `before` in some category, or cannot be shown not to be;
// `category` then names it (empty when `before` could not be read). `before.none()` answers false
// at once. **A value that cannot be read is no way round the rule**: put where a class was, it
// hides that class from every reader that skips what it does not know (doc_scene reads a flat
// `{"violence": "none"}` as no class at all), so it is a fall; and once there, anything but the
// same value is one too.
bool class_falls(const content_class::Categories& table, const RecordClass& before,
                 const RecordClass& after, std::string& category);

// Whether applying `command` can put a `content_classes` into a layer: a create or a restore whose
// record holds one, or a set of that property. What a session asks of each command while its
// document holds no class at all, so that it knows when the fall check has anything to compare.
bool carries_class(const doc::Command& command) noexcept;

// **What `doc.place_asset` and `editor.import_mesh` write on the record they make**: the asset's
// own declared class, through the classes module's readers and no other. `asset` is the file's
// native path. A `.clusters` container's section 54 is decoded (`content_class::decode_classes`,
// which teaches `table` the ladders it records), and whatever the kind, a sidecar beside the file
// (`<stem>.provenance.json`, `content_class::read_sidecar_classes`) is joined in. `out` is the
// value for the record's `content_classes` (`levels` and `materials`, by name), or JSON null when
// nothing is classified, which is every asset that declares nothing: such a record is written as
// it always was. False, with `error`, when a class is there and cannot be read (a sidecar that is
// not JSON or names a category `table` does not hold, a section that does not decode): the
// placement is refused rather than made with a class nobody could read.
bool read_asset_classes(content_class::Categories& table, std::string_view asset, JsonValue& out,
                        std::string& error);

// The one look at a file that holds a class (a provenance sidecar, a blob's kept class): `present`
// false only when nothing of that name is there, a link not followed. Anything else is read into
// `text`, so a look that fails, a link that leads nowhere, a directory and a held file are each
// false, with `why`, which never names the path. Never `io::exists` here: it answers a look that
// failed as it answers absent, and what cannot be read is never `none` (the content build's rule).
bool read_class_file(const std::string& native, std::string& text, bool& present, std::string& why);

// The class the sidecar beside `file` (a native path) declares, joined into `classes` and
// `materials`: nothing when there is no sidecar. False, with `error`, when one is there and cannot
// be read. What `read_asset_classes` joins, and what `doc.put_blob` reads beside a file it is
// given by path.
bool join_sidecar_beside(const content_class::Categories& table, std::string_view file,
                         content_class::ContentClasses& classes,
                         Vector<content_class::MaterialClass>* materials, std::string& error);

// A class as the record form, by name: `levels` and `materials`, or JSON null when all `none`.
JsonValue record_classes_json(const content_class::Categories& table,
                              const content_class::ContentClasses& classes,
                              const Vector<content_class::MaterialClass>* materials = nullptr);

}  // namespace engine::protocol
