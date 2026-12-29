#pragma once

// The paths a document's records hold (docs/subsystems/protocol.md, "Paths a document's records
// hold"; roadmap T174, ADR-0071). A record a writing role committed is a client's path stored for
// every later reader: a placement's `mesh`, an authored ground's `source` and its materials'
// images are opened by every `render.load {session}` and every editor viewport, across restarts
// and on other machines. So a record that names a file is admitted **when it lands** — `doc.apply`,
// a transaction's commit, a merge's result, a promotion, a rollback, an undo or a redo that brings
// a path back, all through `Session::commit_commands` and `Session::step` — and **again when it is
// read** (`systems/doc_scene`'s reader, handed the host's roots), because a document can arrive
// from a checkout or an archive with paths no host of this machine admitted.
//
// **What a record stores** is the portable form: `<root>://<relative>` or a path relative to the
// document's directory (`io::admit_stored_path`), never an absolute path, because the document is
// committed and an absolute path of the machine that wrote it names nothing anywhere else.

#include <core/containers/vector.h>
#include <domain/doc/document.h>
#include <domain/protocol/rpc.h>
#include <foundation/io/roots.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::protocol {

struct StoredPath {
  std::string field;  // in the record: "mesh", "source", "materials.layers[2].normal"
  std::string path;   // as the record spells it
};

// **Which of a record's strings are paths is what its schema says** (`@path`, schemas/README.md;
// roadmap T206): a field marked `@path`, at any depth of the record's type, and nothing else — no
// table of types here and no guess from how a string looks. `engine.scene.MeshPlacement.mesh`,
// `engine.terrain.Heightfield.source` and each ground material layer's `base_color`, `normal`,
// `roughness`, `mask` and `height` are the ones marked today, the fields `systems/doc_scene` opens
// (doc_scene.h); a reader that opens a path from another field marks it in its schema in the same
// commit, and this file, the write's check and the subject digest of a review item follow. A
// property the record's type does not declare and a `json` field's value hold no path; what a
// record of a type this build has not registered names is not known here, which is not the same
// answer, and `stored_paths` tells the two apart.
//
// Whether records of `type` (a current or a former name) can hold a path, as far as this build
// knows: false for a type it has not registered.
bool holds_stored_paths(std::string_view type) noexcept;
// Every path `object` holds into `out`, in its type's field order (`schema::visit_path_fields`);
// nothing for a deleted record. An empty string is no path (the reader leaves a placement with an
// empty `mesh` out and counts it). False, with `out` empty, when the record names a type this
// build has not registered, so which files it names cannot be said here; true with `out` empty is
// a record that names none. A deleted record, and one that names no type at all, answer true: they
// say the same on every host.
bool stored_paths(const doc::ResolvedObject& object, Vector<StoredPath>& out);
// The same for a record as one layer holds it — its own properties, which a stronger layer may
// hide from the composed record — read as `composed_type` when the layer's record names no type
// of its own (an override).
bool stored_paths(const doc::ObjectRecord& own, std::string_view composed_type,
                  Vector<StoredPath>& out);

// The rule at the write: every path the records `ids` hold in `document` — as it is composed now,
// and as layer `layer`, the one the commands wrote, holds them, since a stronger layer's value
// hides that layer's from the composed record but not from its file, its journal or its checkpoint
// — passes `io::admit_stored_path` from `document_dir` against `roots` — or, for a session no host
// gave roots (the engine's own writers, a test of the document alone), the stored form alone
// (`io::check_stored_path_form`). False with `error` the answer every refused path gets
// (`path_not_found`: 1003, `data.reason` "path", `data.field` the record's field) and
// `data.object` the record's id; a deleted record and a record of another type pass, one of a type
// this build has not registered among them.
bool check_stored_paths(const io::Roots* roots, const doc::Document& document, u32 layer,
                        std::span<const doc::ObjectId> ids, std::string_view document_dir,
                        RpcError& error);

}  // namespace engine::protocol
