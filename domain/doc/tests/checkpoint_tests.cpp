// Checkpoints as commits of the document directory's own repository (checkpoint.h;
// docs/subsystems/doc.md, "Checkpoints"), through the git on PATH: taken, listed newest first with
// their attribution and journal positions, found by an abbreviated name and refused for a name that
// is not one of this document's, and read back — a single-file layer and a tile-partitioned one —
// record for record as they were saved, with a blob the checkpoint holds read back by name after
// the store collected it. A machine with no git skips every case that needs it, saying so (the tar
// reader's case hands it bytes and runs everywhere); `ENGINE_GIT` naming nothing runnable is the
// unavailable path.
#include <core/platform/process.h>
#include <core/schema/json_reflect.h>
#include <domain/doc/blob_store.h>
#include <domain/doc/checkpoint.h>
#include <domain/doc/document_store.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <string>

using namespace engine;
using namespace engine::doc;

using TempDir = test::TempDir;

namespace {

Attribution who(const char* actor, const char* why) {
  Attribution a;
  a.actor = actor;
  a.role = "director";
  a.task = "t1";
  a.rationale = why;
  a.timestamp_unix_ms = 1000;
  return a;
}

bool have_git() {
  std::string version, error;
  if (Checkpoints::available(&version, &error)) return true;
  MESSAGE("no git on this machine, so no checkpoint case runs: " << error);
  return false;
}

JsonValue position(f64 x, f64 z) {
  JsonValue p = JsonValue::array();
  p.push_back(JsonValue(x));
  p.push_back(JsonValue(0.0));
  p.push_back(JsonValue(z));
  return p;
}

// One transaction on the edit layer, journaled and saved as a session does.
void commit(const io::Vfs& vfs, const std::string& dir, Document& doc, DocumentManifest& manifest,
            const Command& c) {
  std::string error;
  doc.truncate_journal(manifest.undo_position);
  Transaction tx = doc.begin(who("author", "edit"));
  REQUIRE(tx.apply(c, false));
  REQUIRE(tx.commit());
  manifest.undo_position = doc.journal().size();
  REQUIRE(DocumentStore::append_journal(vfs, dir, doc, &error));
  REQUIRE(DocumentStore::save(vfs, dir, doc, manifest, &error));
}

}  // namespace

TEST_CASE("checkpoints: taken, listed, found, and read back as they were saved") {
  if (!have_git()) return;
  TempDir tmp("engine_doc_checkpoint");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  const std::string dir = "docs://world";
  std::string error;
  Document doc;
  DocumentManifest manifest;
  REQUIRE(DocumentStore::create(vfs, dir, "World", doc, manifest, &error));
  const u32 tiles = doc.add_layer("placements", LayerRole::Feature);
  LayerPartition grid;
  grid.property = "position";
  grid.tile_size = 32.0;
  doc.set_layer_partition(tiles, grid);
  REQUIRE(DocumentStore::save(vfs, dir, doc, manifest, &error));

  Vector<CheckpointInfo> listed;
  REQUIRE(Checkpoints::list(vfs, dir, 0, listed, &error));
  CHECK(listed.empty());  // no repository yet

  const ObjectId a = Id128::from_parts(3, 1), b = Id128::from_parts(3, 2),
                 f = Id128::from_parts(3, 3);
  doc.set_edit_layer(tiles);
  JsonValue pa = JsonValue::object();
  pa.set("position", position(5, 5));
  commit(vfs, dir, doc, manifest, cmd_create(a, "engine.doc.test.Placement", {}, std::move(pa)));
  JsonValue pb = JsonValue::object();
  pb.set("position", position(100, -40));
  commit(vfs, dir, doc, manifest, cmd_create(b, "engine.doc.test.Placement", {}, std::move(pb)));
  doc.set_edit_layer(0);
  BlobRef ref;
  REQUIRE(BlobStore::put(vfs, dir, std::string(4096, 'q'), "test", ref, nullptr, &error));
  JsonValue pf = JsonValue::object();
  pf.set("claim", JsonValue("the river floods in spring"));
  pf.set("map", schema::to_json(ref));
  commit(vfs, dir, doc, manifest, cmd_create(f, "engine.doc.test.Fact", {}, std::move(pf)));

  // Through the const accessor: the mutable one marks the layer changed, and a checkpoint refuses
  // a document with changes that are not saved.
  const Document& read = doc;
  const Layer base_then = read.layer(0);
  const Layer tiles_then = read.layer(tiles);
  CheckpointInfo first;
  REQUIRE_MESSAGE(Checkpoints::take(vfs, dir, doc, manifest, "three objects",
                                    who("ann", "before the flood"), first, &error),
                  error);
  CHECK(first.id.size() == 40);
  CHECK(first.parent.empty());
  CHECK(first.journal_from == 0);
  CHECK(first.undo_position == 3);
  CHECK(Checkpoints::initialized(vfs, dir));

  // Change everything: move a, delete b, clear the map; then a second checkpoint.
  doc.set_edit_layer(tiles);
  commit(vfs, dir, doc, manifest, cmd_set(a, "position", position(-70, 300)));
  commit(vfs, dir, doc, manifest, cmd_delete(b));
  doc.set_edit_layer(0);
  commit(vfs, dir, doc, manifest, cmd_clear(f, "map"));
  CheckpointInfo second;
  // A label with a newline was folded to one line; it is refused now, as every control character
  // is (b68 review B9; the case below has the rest).
  CHECK_FALSE(Checkpoints::take(vfs, dir, doc, manifest, "after the flood\nsecond line",
                                who("bo", "the flood"), second, &error));
  REQUIRE(Checkpoints::take(vfs, dir, doc, manifest, "after the flood, second line",
                            who("bo", "the flood"), second, &error));
  CHECK(second.parent == first.id);
  CHECK(second.journal_from == 3);
  CHECK(second.label == "after the flood, second line");

  REQUIRE(Checkpoints::list(vfs, dir, 0, listed, &error));
  REQUIRE(listed.size() == 2);
  CHECK(listed[0].id == second.id);
  CHECK(listed[1].id == first.id);
  CHECK(listed[1].label == "three objects");
  CHECK(listed[1].attribution.actor == "ann");
  CHECK(listed[1].attribution.role == "director");
  CHECK(listed[1].attribution.task == "t1");
  CHECK(listed[1].attribution.rationale == "before the flood");
  CHECK(listed[1].attribution.timestamp_unix_ms == 1000);
  CHECK(listed[1].undo_position == 3);
  CHECK(listed[1].journal_length == 3);
  CHECK(listed[0].journal_from == 3);
  CHECK(listed[0].undo_position == 6);
  REQUIRE(Checkpoints::list(vfs, dir, 1, listed, &error));
  CHECK(listed.size() == 1);

  CheckpointInfo found;
  REQUIRE(Checkpoints::find(vfs, dir, first.id.substr(0, 10), found, &error));
  CHECK(found.id == first.id);
  CHECK_FALSE(Checkpoints::find(vfs, dir, "zz", found, &error));
  CHECK_FALSE(Checkpoints::find(vfs, dir, "0123456789abcdef", found, &error));
  CHECK(error.find("no checkpoint") != std::string::npos);

  // Read back: the first checkpoint's layers, record for record, the tiles included.
  CheckpointState state;
  REQUIRE(Checkpoints::read(vfs, dir, first.id, state, &error));
  CHECK(state.manifest.undo_position == 3);
  REQUIRE(state.layers.size() == 2);
  CHECK(state.layers[0] == base_then);
  CHECK(state.layers[1] == tiles_then);
  CHECK(state.layers[1].partitioned());
  CHECK(state.layers[1].partition().tile_size == 32.0);

  // The blob the first checkpoint held, after the store collected it.
  BlobCollectOptions now;
  now.min_age_ms = 0;
  BlobCollectReport report;
  doc.truncate_journal(0);  // nothing reaches it any more
  REQUIRE(BlobStore::collect(vfs, dir, doc, {}, now, report, &error));
  CHECK_FALSE(BlobStore::has(vfs, dir, ref.blob));
  Vector<std::pair<std::string, std::string>> blobs;
  const std::string names[] = {ref.blob, BlobStore::name_of("not held")};
  REQUIRE(Checkpoints::read_blobs(vfs, dir, first.id, names, blobs, &error));
  REQUIRE(blobs.size() == 1);
  CHECK(blobs[0].first == ref.blob);
  CHECK(blobs[0].second == std::string(4096, 'q'));

  // Nothing of the protocol's or the journal's is in a checkpoint: only the document's files.
  REQUIRE(vfs.write(DocumentStore::path_of(dir, "leases.json"), "{}\n") == io::Status::Ok);
  CheckpointInfo third;
  REQUIRE(
      Checkpoints::take(vfs, dir, doc, manifest, "with a side file", who("cy", ""), third, &error));
  REQUIRE(Checkpoints::read(vfs, dir, third.id, state, &error));
  CHECK(state.layers.size() == 2);
}

// Batch 68's review, B9: a label holding the log's separators listed a checkpoint git never made.
// The engine refuses such a label; a commit made in the repository by hand can still hold one, and
// the listing reads only what git wrote for each commit.
TEST_CASE("checkpoints: a label is one bounded line, and the listing lists only real commits") {
  if (!have_git()) return;
  TempDir tmp("engine_doc_checkpoint_label");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  const std::string dir = "docs://world";
  std::string error;
  Document doc;
  DocumentManifest manifest;
  REQUIRE(DocumentStore::create(vfs, dir, "World", doc, manifest, &error));
  CheckpointInfo info;
  REQUIRE(Checkpoints::take(vfs, dir, doc, manifest, "first", who("ann", ""), info, &error));

  const std::string forged = std::string(40, 'a');
  const std::string hostile = std::string("evil\x1f\x1f\x1e") + forged + "\x1f\x1f" + "forged\x1f";
  CHECK_FALSE(Checkpoints::take(vfs, dir, doc, manifest, hostile, who("ann", ""), info, &error));
  CHECK(error.find("control character") != std::string::npos);
  CHECK_FALSE(
      Checkpoints::take(vfs, dir, doc, manifest, "two\nlines", who("ann", ""), info, &error));
  const std::string longest(Checkpoints::k_max_label_bytes, 'l');
  CHECK_FALSE(
      Checkpoints::take(vfs, dir, doc, manifest, longest + "l", who("ann", ""), info, &error));
  CHECK(error.find("at most") != std::string::npos);
  REQUIRE(Checkpoints::take(vfs, dir, doc, manifest, longest, who("ann", ""), info, &error));
  CHECK(info.label == longest);
  // An actor holding the separators is a trailer's value: it is written as one line of text.
  Attribution odd =
      who("b\x1e"
          "ob",
          "");
  REQUIRE(Checkpoints::take(vfs, dir, doc, manifest, "odd actor", odd, info, &error));

  // By hand, past the engine: the hostile subject, which the format before this change listed as
  // two checkpoints, the second named `forged`.
  const std::string native = tmp.path() + "/world";
  const std::string git = Checkpoints::git_executable();
  const std::string git_dir = "--git-dir=" + native + "/.git";
  const std::string work_tree = "--work-tree=" + native;
  const std::string hooks = "core.hooksPath=" + native + "/.git/no-hooks";
  const std::string_view argv[] = {git,
                                   git_dir,
                                   work_tree,
                                   "-c",
                                   "user.name=someone",
                                   "-c",
                                   "user.email=someone@localhost",
                                   "-c",
                                   "commit.gpgsign=false",
                                   "-c",
                                   hooks,
                                   "commit",
                                   "-q",
                                   "--allow-empty",
                                   "--cleanup=verbatim",
                                   "-F",
                                   "-"};
  platform::Process process;
  std::string why;
  REQUIRE_MESSAGE(process.spawn(argv, &why, true, true), why);
  (void)process.write(hostile + "\n\nEngine-Checkpoint: 1\nEngine-Actor: someone\n");
  process.close_stdin();
  std::string said;
  (void)process.read_all(said);
  REQUIRE_MESSAGE(process.wait() == 0, said);

  Vector<CheckpointInfo> listed;
  REQUIRE(Checkpoints::list(vfs, dir, 0, listed, &error));
  REQUIRE(listed.size() == 4);  // first, the longest label, the odd actor, the hand-made one
  for (const CheckpointInfo& c : listed) {
    CHECK(c.id != forged);
    CHECK(c.id.size() == 40);
    for (const char ch : c.label)
      CHECK(static_cast<unsigned char>(ch) >= 0x20);
    for (const char ch : c.attribution.actor)
      CHECK(static_cast<unsigned char>(ch) >= 0x20);
  }
  CHECK(listed[0].label.substr(0, 4) == "evil");
  CHECK(listed[0].parent == listed[1].id);
  CHECK(listed[1].attribution.actor == "b ob");
  CHECK(listed[2].label == longest);
  CHECK(listed[3].label == "first");
  CheckpointInfo found;
  CHECK_FALSE(Checkpoints::find(vfs, dir, forged, found, &error));
}

TEST_CASE("checkpoints: refused on a document with unsaved changes, and without git") {
  if (!have_git()) return;
  TempDir tmp("engine_doc_checkpoint_refused");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  const std::string dir = "docs://world";
  std::string error;
  Document doc;
  DocumentManifest manifest;
  REQUIRE(DocumentStore::create(vfs, dir, "World", doc, manifest, &error));
  doc.add_layer("more", LayerRole::Feature);
  CheckpointInfo info;
  CHECK_FALSE(Checkpoints::take(vfs, dir, doc, manifest, "x", who("a", ""), info, &error));
  CHECK(error.find("not saved") != std::string::npos);
  CHECK_FALSE(Checkpoints::initialized(vfs, dir));
}

namespace {

// One ustar header block for an entry `name` of kind `type` whose size field says `size`, written
// in the base-256 form tar uses past eleven octal digits, so any 64-bit size can be said. Nothing
// of the header but the name, the size, the kind and the magic is read (checkpoint.cpp,
// `parse_tar`).
std::string tar_header(const std::string& name, u64 size, char type = '0') {
  std::string h(512, '\0');
  h.replace(0, name.size(), name);  // every name here is shorter than the field's 100 bytes
  h[124] = static_cast<char>(0x80);
  for (usize i = 0; i < 8; ++i)
    h[128 + i] = static_cast<char>((size >> (8 * (7 - i))) & 0xffu);
  h[156] = type;
  h.replace(257, 5, "ustar");
  return h;
}

// `body` and the zeros that pad it to a whole block.
std::string tar_body(const std::string& body) {
  return body + std::string((512 - body.size() % 512) % 512, '\0');
}

}  // namespace

// Roadmap F35: an entry's size near 2^64 wrapped the archive's bound check, and its step to the
// next header brought the reader back to the same header for ever. The bytes are built here, since
// no git writes them; the loop itself is shown by its arithmetic, never run.
TEST_CASE("checkpoints: an archive entry's size is held to what is left of the stream") {
  // Two files as `git archive` writes them: read back by name, byte for byte.
  const std::string second(600, 's');
  const std::string well = tar_header("manifest.json", 5) + tar_body("hello") +
                           tar_header("layers/base.json", second.size()) + tar_body(second) +
                           std::string(1024, '\0');
  Vector<std::pair<std::string, std::string>> files;
  std::string error;
  REQUIRE_MESSAGE(Checkpoints::parse_archive(well, files, &error), error);
  REQUIRE(files.size() == 2);
  CHECK(files[0].first == "manifest.json");
  CHECK(files[0].second == "hello");
  CHECK(files[1].first == "layers/base.json");
  CHECK(files[1].second == second);

  // The size 2^64 - 512, after its header (`at` = 512). Before F35 the bound was `at + size >
  // tar.size()`, which wraps to zero and passes, and the step `(size + 511) / 512 * 512` took `at`
  // back to zero: the same header again.
  u64 huge = ~u64{0};
  huge -= 511;
  const u64 at = 512;
  CHECK(at + huge == u64{0});
  CHECK(at + (huge + 511) / 512 * 512 == u64{0});
  const std::string hostile = tar_header("manifest.json", huge) + std::string(1024, '\0');
  files.clear();
  CHECK_FALSE(Checkpoints::parse_archive(hostile, files, &error));
  CHECK(error.find("truncated") != std::string::npos);
  CHECK(files.empty());

  // One byte more than the stream holds is refused; exactly what it holds is read.
  const std::string past = tar_header("a.json", 513) + std::string(512, 'x');
  CHECK_FALSE(Checkpoints::parse_archive(past, files, &error));
  const std::string exact = tar_header("a.json", 512) + std::string(512, 'x');
  files.clear();
  REQUIRE_MESSAGE(Checkpoints::parse_archive(exact, files, &error), error);
  REQUIRE(files.size() == 1);
  CHECK(files[0].second == std::string(512, 'x'));
}

// Roadmap F35: `read` and `read_blobs` handed their `id` to git as it came, so a revision
// expression read a tree no checkpoint names and a leading `--` was one of git's options.
TEST_CASE("checkpoints: read only by a full commit name") {
  if (!have_git()) return;
  TempDir tmp("engine_doc_checkpoint_name");
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  const std::string dir = "docs://world";
  std::string error;
  Document doc;
  DocumentManifest manifest;
  REQUIRE(DocumentStore::create(vfs, dir, "World", doc, manifest, &error));
  CheckpointInfo taken;
  REQUIRE_MESSAGE(Checkpoints::take(vfs, dir, doc, manifest, "one", who("ann", ""), taken, &error),
                  error);

  CheckpointState state;
  REQUIRE_MESSAGE(Checkpoints::read(vfs, dir, taken.id, state, &error), error);
  // `HEAD` names that same commit to git, and was read before F35.
  CHECK_FALSE(Checkpoints::read(vfs, dir, "HEAD", state, &error));
  CHECK(error.find("full commit name") != std::string::npos);
  CHECK_FALSE(Checkpoints::read(vfs, dir, taken.id.substr(0, 10), state, &error));
  CHECK_FALSE(Checkpoints::read(vfs, dir, "--output=" + tmp.file("written.tar"), state, &error));
  CHECK_FALSE(Checkpoints::read(vfs, dir, taken.id + "^", state, &error));
  CHECK_FALSE(vfs.exists("docs://written.tar"));  // git never ran to write it

  const std::string names[] = {BlobStore::name_of("anything")};
  Vector<std::pair<std::string, std::string>> blobs;
  CHECK_FALSE(Checkpoints::read_blobs(vfs, dir, "HEAD", names, blobs, &error));
  CHECK(error.find("full commit name") != std::string::npos);
  REQUIRE_MESSAGE(Checkpoints::read_blobs(vfs, dir, taken.id, names, blobs, &error), error);
  CHECK(blobs.empty());
}
