#pragma once

// On-disk form of a Document (docs/plan/03-data-model.md §3.2, §3.7, ADR-0002):
//
//     <dir>/manifest.json      DocumentManifest: name, layer stack, edit layer, undo position
//     <dir>/journal.jsonl      one Patch per line, append-only until the redo tail is dropped
//     <dir>/layers/<name>.json one canonical LayerFile, for a layer with no partition
//     <dir>/layers/<name>/     for a layer with one: index.json, tiles/<x>_<y>.json, untiled.json
//
// Layer files always hold the current state, so a checkout is readable without replaying the
// journal, and the journal plus `undo_position` make undo and redo survive across processes:
// a CLI invocation can undo what a previous invocation committed. Paths go through io::Vfs,
// so a document may live under a mount ("content://levels/a") or at a native path.
//
// A layer's form is its own (`Layer::partition`, persisted in the manifest), so the two live
// side by side in one document and `repartition` converts a layer between them. Tiles change
// nothing above the file layer: the journal is per document, undo and redo replay commands,
// and a partitioned layer is an ordinary layer in memory that diffs and merges like any other.
//
// **A save writes what changed and nothing else** (docs/subsystems/doc.md, "Saving"). The
// document says which layers changed since the last save and which records in them
// (`Document::changes`); the store remembers what it last wrote to, or read from, the directory —
// every file's length and a hash of its bytes, and each partitioned layer's index — so a layer no
// commit touched is not looked at, a partitioned one is looked at in the tiles its changed records
// were and are in, and a file whose canonical bytes are the ones already there is not written.
// What ends up on disk is byte for byte what writing every file would have left.
//
// **A save is all or nothing.** Before it touches a file of the document it writes one log,
// `save.pending`, holding every file it will write and every file it will remove, closed by a hash
// of the rest; then it writes each file once, in place, removes the others, and removes the log.
// A process that dies before the log is whole has touched nothing; one that dies after leaves a
// log that says what the directory is to hold, which `load` reads through (and never writes) and
// the next save carries out first. The journal is appended before the save, so a save that died
// leaves the commit as the first patch of the redo tail, and the manifest's undo position says
// which state the layer files hold: one or the other, never a mixture.

#include <domain/doc/document.h>
#include <foundation/io/vfs.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::doc {

// What one save() did, for callers that care what the store touched — and for the tests that
// assert a transaction rewrites one tile and not the layer.
struct SaveReport {
  u32 files_written = 0;  // layer, tile, index, and manifest files written this call
  u64 bytes_written = 0;  // what those files hold, summed
  u32 files_removed = 0;  // files of tiles, forms and layers the document no longer has
  u32 tiles_written = 0;
  u32 tiles_removed = 0;  // tile files that no longer have any records
  u32 tiles_total = 0;    // occupied tiles across every partitioned layer
  // The files whose text the save made, to write or to find already there, and that text's bytes:
  // the work a save does to learn what to write, where `bytes_written` is what it wrote (D42).
  u32 files_serialized = 0;
  u64 bytes_serialized = 0;
  // The paths written and removed, under the document directory, in the order they were.
  Vector<std::string> written;
  Vector<std::string> removed;
};

// **Which tiles of a partitioned layer a load opens** (doc.md, "A layer loaded in part"). The
// default — no layer named — loads every layer whole, as `load` always has. A layer named here is
// opened with the tiles listed and its untiled records, which always load; every other tile stays
// on disk, its records known by id from the layer's index (`Document::presence`: not loaded), and
// `DocumentStore::load_tiles` brings more in. A tile listed that the index does not have holds no
// record and opens nothing. Naming a layer the document does not have, one with no partition, or
// one layer twice fails the load by name.
struct LayerTiles {
  std::string layer;
  Vector<TileCoord> tiles;
};

struct LoadOptions {
  Vector<LayerTiles> layers;
};

// What a load, or a `load_tiles`, read: the work a caller that opens part of a document saves.
struct LoadReport {
  u32 files_read = 0;  // manifest, layer, index, tile and untiled files, and the journal
  u64 bytes_read = 0;
  u32 tiles_read = 0;
  u32 tiles_not_loaded = 0;    // tiles the index lists that were left on disk
  u32 records_read = 0;        // records now held that this call read
  u32 records_not_loaded = 0;  // records known by id and left on disk
};

// For the crash-safety tests: where a save dies. It carries out `stop_after` of its file operations
// — the log first, then each write and each removal, and the log's removal last — and stops at the
// next one as a killed process would, leaving the disk as it is and returning false; with `tear`,
// that next operation is left half done (half of the file's bytes written over it). Negative, the
// default, runs the save to the end.
struct SaveOptions {
  i32 stop_after = -1;
  bool tear = false;
};

class DocumentStore {
 public:
  static constexpr std::string_view k_manifest_file = "manifest.json";
  static constexpr std::string_view k_layers_dir = "layers";
  static constexpr std::string_view k_journal_file = "journal.jsonl";
  static constexpr std::string_view k_default_layer = "base";
  static constexpr std::string_view k_index_file = "index.json";
  static constexpr std::string_view k_tiles_dir = "tiles";
  static constexpr std::string_view k_untiled_file = "untiled.json";
  // The log of a save in progress. Never there at rest: a save removes it when it is done, and one
  // found there is a save that did not finish.
  static constexpr std::string_view k_save_log = "save.pending";

  // A manifest is there, or the log of a first save that did not finish.
  static bool exists(const io::Vfs& vfs, std::string_view dir);

  // Creates `dir` with one Base layer named "base" and an empty journal. Fails when a manifest
  // is already there.
  static bool create(const io::Vfs& vfs, std::string_view dir, std::string_view name, Document& out,
                     DocumentManifest& manifest, std::string* error);
  // Loads the manifest, every layer in manifest order, and the journal. A layer the manifest
  // gives a partition is read from its tile files, and a malformed index — a tile file the
  // index does not list, a record in the wrong tile, records out of order — fails the load
  // with a message naming the file. Leaves the document with nothing changed, except a layer
  // whose files are not byte for byte what a save would write, which the next save rewrites; and
  // leaves it knowing what it read, so that the next save to `dir` writes only what changes. A
  // whole save log is read through — the document is what that save would have left — and nothing
  // on disk is changed: a reader never writes.
  static bool load(const io::Vfs& vfs, std::string_view dir, Document& out,
                   DocumentManifest& manifest, std::string* error);
  // The same, opening only the tiles `options` names of the layers it names (`LoadOptions`). What
  // is checked when: the index whole — its tiles' order and names, each tile's ids in order, an id
  // it files twice, a tile whose file is not in the directory, a file it does not list — at this
  // call, for opened and unopened tiles alike; a tile's own contents — its records against the
  // index's list, each record standing in its tile, a record the index does not list — only when
  // that tile is read, here or by `load_tiles`. A layer whose partition names a field by a former
  // name is refused in part: opened whole and saved once, it names the current one. So is one whose
  // partition's name is a former name of some type's field, when no record opened still holds it.
  static bool load(const io::Vfs& vfs, std::string_view dir, Document& out,
                   DocumentManifest& manifest, const LoadOptions& options, std::string* error,
                   LoadReport* report = nullptr);
  // Brings more tiles of a layer loaded in part into the open document: the tiles of `tiles` that
  // were not opened yet (one already open, or one the index does not list, is nothing to do). All
  // or nothing: every file is read and checked as `load` checks a tile before a record arrives.
  // **It marks nothing changed and adds nothing to the journal**: the next save writes nothing for
  // it, and a document every tile of which has been opened, in any order, is the document a whole
  // load gives. The composed index and the change feed do hear of each record, as a mirror of the
  // document must. (A tile whose file is not the bytes a save would write has its records noted for
  // the next save, as a whole load notes its layer.) `doc` must be the document `load` filled from
  // `dir`, with nothing having dropped what the store knows of it (a failed save,
  // `mark_all_dirty`).
  static bool load_tiles(const io::Vfs& vfs, std::string_view dir, Document& doc,
                         std::string_view layer, std::span<const TileCoord> tiles,
                         std::string* error, LoadReport* report = nullptr);
  // Writes what changed since the last save or load: the files of the layers `Document::changes`
  // names — for a partitioned layer, the tiles its changed records were and are in, and the index
  // when one changed tiles — and the manifest, each only when its canonical bytes differ from the
  // ones on disk. Refreshes `manifest.layers` and `manifest.edit_layer` from the document and keeps
  // its name and undo position. Files of layers the document no longer has, and of a layer's old
  // form, are removed. A document the store knows nothing of here (new, saved elsewhere, or
  // marked all dirty) is written whole, and whatever the old form or the manifest left is looked
  // for on disk. A save that did not finish is finished first. All or nothing, through the save
  // log. A successful save clears the document's changes.
  //
  // **A layer loaded in part is saved without its unopened tiles being read, written, removed or
  // dropped from the index** (doc.md, "A layer loaded in part"): the index a save writes carries
  // each unopened tile's entry exactly as it was read, and a save that could not keep that promise
  // is refused before it writes anything, naming the layer — one to a directory the store does not
  // know as the one the document was loaded from (another directory, after `mark_all_dirty`, after
  // a save that failed), one after the layer's partition changed, one holding a record that stands
  // in an unopened tile or bears the id of a record that is not loaded. Load the document again, or
  // open the tiles.
  static bool save(const io::Vfs& vfs, std::string_view dir, Document& doc,
                   DocumentManifest& manifest, std::string* error, SaveReport* report = nullptr,
                   const SaveOptions& options = {});

  // Converts a layer between the two forms and rewrites it: a partition with a positive
  // tile_size makes it tiles, anything else makes it a single file. The records are untouched,
  // so the journal, undo, and redo are too. The old form's files are removed. Refused, with the
  // document untouched, for a layer loaded in part: every tile is opened first.
  static bool repartition(const io::Vfs& vfs, std::string_view dir, Document& doc,
                          DocumentManifest& manifest, u32 layer_index,
                          const LayerPartition& partition, std::string* error,
                          SaveReport* report = nullptr);

  // The journal after a commit: makes the file hold exactly `doc.journal()`, which is what the file
  // held (or a prefix of it — the redo tail the commit dropped) plus the commit's patch. When the
  // store knows the file (it loaded or wrote it), the file is cut in place after the patches it
  // keeps — the redo tail, or a line a process died appending — and the new line appended: an
  // append, never a rewrite. Otherwise it is written whole. What a session calls; the journal is
  // written before the save, so a save that dies leaves the commit as the first of the redo tail.
  static bool append_journal(const io::Vfs& vfs, std::string_view dir, Document& doc,
                             std::string* error);
  // Appends one patch, for a caller without the document. It cuts nothing, so it is only right on
  // a journal that ends where the caller thinks it does.
  static bool append_journal(const io::Vfs& vfs, std::string_view dir, const Patch& patch,
                             std::string* error);
  // Rewrites the whole journal, atomically.
  static bool write_journal(const io::Vfs& vfs, std::string_view dir,
                            std::span<const Patch> patches, std::string* error);
  // Reads the journal. A last line without its newline is an append a process died in the middle
  // of, and is left out: the store writes a line and its newline in one write, and the commit it
  // belonged to was never saved.
  static bool load_journal(const io::Vfs& vfs, std::string_view dir, Vector<Patch>& out,
                           std::string* error);

  // Files beside a document that are not the document's own — the protocol's leases.json,
  // proposals.json and proposals/<layer>.base.jsonl (ADR-0039) — by their Vfs path. A whole file is
  // replaced atomically and only when its bytes change; an append appends. Either makes a
  // directory only when the write finds it missing, where `Vfs::write` and `Vfs::append` ask first.
  static bool write_side_file(const io::Vfs& vfs, std::string_view path, std::string_view text,
                              std::string* error);
  static bool append_side_file(const io::Vfs& vfs, std::string_view path, std::string_view text,
                               std::string* error);

  // "<sanitized name>.json": characters outside [A-Za-z0-9_.-] become '_'.
  static std::string layer_file_name(std::string_view layer_name);
  // The same sanitized name without the extension: the directory a partitioned layer lives in.
  static std::string layer_dir_name(std::string_view layer_name);
  static std::string path_of(std::string_view dir, std::string_view file);
};

}  // namespace engine::doc
