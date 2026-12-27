// The layered volume model's records and rows (docs/subsystems/tissue.md, "The layered model"),
// against its three fixtures (synthetic.h, "the layered model's worked examples"): each passes
// every row clean; each has variants that fail chosen rows on purpose, which the fixture mode
// matches against a declaration of exactly those; the round trip through the interchange and the
// container keeps the report; an essential attachment is exact and never read as a spring, and a
// separated tie keeps its contact where a coincident one excludes it; and a file that uses none of
// the records gets none of the rows.
#include "../src/p2_face.h"
#include "fixture.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/tissue/expect.h>
#include <domain/tissue/sha256.h>
#include <domain/tissue/synthetic.h>
#include <domain/tissue/tissue_file.h>
#include <domain/tissue/validate.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::tissue;

namespace {

TissueReport validated(const TissueFile& file) {
  TissueReport report;
  ValidateOptions options;
  options.compare_modes = false;
  validate_tissue(file, options, report);
  return report;
}

const ValidationRow* find(const TissueReport& r, std::string_view id, std::string_view subject) {
  for (const ValidationRow& row : r.rows)
    if (row.id == id && row.subject == subject) return &row;
  return nullptr;
}

u32 count(const TissueReport& r, std::string_view id) {
  u32 n = 0;
  for (const ValidationRow& row : r.rows)
    n += row.id == id ? 1u : 0u;
  return n;
}

// Every row passes or reports; nothing fails and nothing is skipped.
void check_clean(const TissueReport& report) {
  CHECK(report.errors == 0);
  CHECK(report.warnings == 0);
  for (const ValidationRow& r : report.rows) {
    INFO(r.id << " [" << r.subject << "]: " << r.witness << " " << r.note);
    CHECK(r.verdict != Verdict::fail);
    CHECK(r.verdict != Verdict::skipped);
  }
}

TissueExpectation declared(const char* text) {
  TissueExpectation out;
  std::string error;
  const bool ok = parse_expectation(text, out, &error);
  INFO(error);
  REQUIRE(ok);
  return out;
}

void reseal_sample(TissueFile& file, std::string_view sample, const std::string& block) {
  for (ParameterSample& s : file.definition.parameter_samples)
    if (s.name == sample) s.snapshot_sha256 = sha256_hex(file.find(block)->bytes);
}

}  // namespace

TEST_CASE("layered: the slab passes every row clean") {
  const TissueFile slab = make_layered_slab();
  const TissueReport report = validated(slab);
  check_clean(report);
  for (const char* id :
       {"surface.material_boundary", "surface.orientation", "surface.embedding",
        "fat.thickness_positive", "fat.field_jacobian", "fat.depot_partition", "fat.mass_ledger",
        "skin.material_binding", "skin.rest_metric", "skin.energy_transfer", "contact.pairs",
        "contact.exclusions", "contact.curved_clearance", "contact.constraint_compatibility",
        "contact.trajectory", "reference.certificate_provenance", "definition.requirements"})
    CHECK_MESSAGE(count(report, id) > 0, std::string(id));
  // No observation and no Loop sheet: none of the rows that read them.
  CHECK(count(report, "observation.topology") == 0);
  CHECK(count(report, "region.sheets") == 0);
  CHECK(count(report, "region.shell_closed") == 0);
  CHECK(count(report, "region.skin_containment") == 0);
  // The certificate's hash is verified, and the row stays info: never a pass of the engine's own.
  const ValidationRow* cert =
      find(report, "reference.certificate_provenance", "certificate reference");
  REQUIRE(cert != nullptr);
  CHECK(cert->verdict == Verdict::info);
  bool verified = false;
  cert->value.find("state_verified")->get_bool(verified);
  CHECK(verified);
  // The ledger: the cells hold the field's declared volume, and the depots partition it.
  const ValidationRow* ledger = find(report, "fat.mass_ledger", "thickness field fat");
  REQUIRE(ledger != nullptr);
  f64 volume = 0.0;
  ledger->value.find("volume_ml")->get_f64(volume);
  CHECK(volume == doctest::Approx(192.0).epsilon(1e-6));
  // The geometric rows are chordal and say so.
  CHECK(find(report, "contact.curved_clearance", "contact pair skin on skin")
            ->threshold.find("chordal") != std::string::npos);
  CHECK(find(report, "surface.embedding", "surface upper")->threshold.find("chordal") !=
        std::string::npos);
}

TEST_CASE("layered: the fusiform passes every row clean") {
  const TissueReport report = validated(make_layered_fusiform());
  check_clean(report);
  for (const char* id :
       {"parameters.domain", "state.parameters", "muscle.rest_identity", "muscle.target_volume",
        "muscle.passive_reference", "muscle.objectivity", "frame.rigidity",
        "contact.frame_trajectory", "attachment.enforcement", "attachment.pose_binding",
        "attachment.contact_compatibility", "surface.material_boundary", "contact.curved_clearance",
        "definition.requirements"})
    CHECK_MESSAGE(count(report, id) > 0, std::string(id));
  // Not implemented, so never emitted.
  CHECK(count(report, "attachment.reaction_balance") == 0);
  // The law reproduces the active target to within float32, and the target keeps its volume.
  const ValidationRow* law = find(report, "muscle.objectivity", "region muscle");
  REQUIRE(law != nullptr);
  f64 departure = 1.0;
  law->value.find("samples")->find("active")->find("max_departure_from_law_m")->get_f64(departure);
  CHECK(departure < 1.0e-8);
  const ValidationRow* volume = find(report, "muscle.target_volume", "region muscle");
  f64 change = 1.0;
  volume->value.find("samples")->find("active")->find("relative_change")->get_f64(change);
  CHECK(std::fabs(change) < 1.0e-6);
  // The insertion handle turns 60 degrees, and frame containment follows it there.
  const ValidationRow* path = find(report, "contact.frame_trajectory", "frame insertion handle");
  f64 angle = 0.0;
  (*path->value.find("load_path"))[1].find("rotation_deg")->get_f64(angle);
  CHECK(angle == doctest::Approx(60.0));
  f64 gap = 0.0;
  find(report, "frame.containment", "frame insertion handle, region muscle")
      ->value.find("states")
      ->find("posed")
      ->find("min_node_distance_mm")
      ->get_f64(gap);
  CHECK(gap == doctest::Approx(0.7).epsilon(1e-4));
}

TEST_CASE("layered: the tied slab passes every row clean, its contact against its jaws active") {
  const TissueFile tied = make_layered_tied_slab();
  REQUIRE(tied.definition.attachments.size() == 2);
  const f64 gap = tied.definition.attachments[0].gap_m;
  CHECK(tied.definition.attachments[0].interface == AttachmentInterface::Separated);
  CHECK(gap == 0.0004);
  const TissueReport report = validated(tied);
  check_clean(report);
  CHECK(count(report, "attachment.target_gap") == 2);
  for (const char* side : {"left", "right"}) {
    const std::string grip = std::string("attachment ") + side + " grip";
    INFO(grip);
    // No exclusion is declared, and none is needed: the patch against its own jaw is an active
    // unilateral pair, measured by the clearance row at the declared gap.
    const ValidationRow* compatible = find(report, "attachment.contact_compatibility", grip);
    REQUIRE(compatible != nullptr);
    CHECK(compatible->verdict == Verdict::pass);
    u64 n = 0;
    compatible->value.find("unilateral_pairs")->get_u64(n);
    CHECK(n == 1);
    compatible->value.find("excluded_patch_faces")->get_u64(n);
    CHECK(n == 0);
    // Every held node's frame-local target at the gap, within the stated 0.1 um; the gap beside
    // the pair's offset and the policy's activation distance, the last reported and not judged.
    const ValidationRow* target = find(report, "attachment.target_gap", grip);
    REQUIRE(target != nullptr);
    CHECK(target->verdict == Verdict::pass);
    CHECK(target->threshold.find("hordal") != std::string::npos);
    CHECK(target->threshold.find("within 0.1 um") != std::string::npos);
    f64 v = 0.0;
    target->value.find("gap_mm")->get_f64(v);
    CHECK(v == doctest::Approx(0.4));
    target->value.find("max_departure_mm")->get_f64(v);
    CHECK(v < 1.0e-4);
    target->value.find("held_nodes")->get_u64(n);
    CHECK(n == 45);
    const JsonValue& pair = (*target->value.find("pairs"))[0];
    pair.find("offset_mm")->get_f64(v);
    CHECK(v == doctest::Approx(0.1));
    pair.find("activation_mm")->get_f64(v);
    CHECK(v == doctest::Approx(0.5));
    // The clearance row measures the patch against its jaw, at the gap, in every state.
    const ValidationRow* clearance =
        find(report, "contact.curved_clearance",
             std::string("contact pair ") + side + " end on " + side + " jaw");
    REQUIRE(clearance != nullptr);
    clearance->value.find("states")->find("compressed")->find("least_nonlocal_mm")->get_f64(v);
    CHECK(v == doctest::Approx(gap * 1.0e3).epsilon(1.0e-4));
  }
  // A coincident attachment at its zero gap is version 2's meaning and gets no row of the tie's:
  // the fixtures written before it report as they did.
  CHECK(count(validated(make_layered_fusiform()), "attachment.target_gap") == 0);
  CHECK(count(validated(make_layered_slab()), "attachment.target_gap") == 0);
}

TEST_CASE("layered: the tied slab's variants fail the rows chosen, and each declaration matches") {
  const auto matches = [](const TissueReport& report, const char* declaration) {
    ExpectationResult result;
    compare_expectation(report, declared(declaration), result);
    INFO(expectation_text(result));
    CHECK(result.matched());
  };
  const auto pair_named = [](TissueFile& file, std::string_view name) -> ContactPair& {
    u32 at = 0;
    for (u32 i = 0; i < file.definition.contact_pairs.size(); ++i)
      if (file.definition.contact_pairs[i].name == name) at = i;
    REQUIRE(file.definition.contact_pairs[at].name == name);
    return file.definition.contact_pairs[at];
  };

  SUBCASE("a separated tie that excludes its patch against its own frame") {
    TissueFile tied = make_layered_tied_slab();
    pair_named(tied, "left end on left jaw")
        .exclusions.push_back(ContactExclusion{ExclusionReason::Attachment, "surface.left", "",
                                               "left grip", "switches the tie's contact off"});
    const TissueReport report = validated(tied);
    matches(report, R"({
      "format": "astra.tissue.expected-failures.v1",
      "failures": [{"id": "attachment.contact_compatibility", "subject": "attachment left grip",
                    "severity": "error"}]
    })");
    CHECK(find(report, "attachment.contact_compatibility", "attachment left grip")
              ->witness.find("exempts 16 patch faces") != std::string::npos);
  }

  SUBCASE("a gap below the pair's offset") {
    // The offset raised past the 0.4 mm gap: the tie holds its patch inside its own barrier, which
    // the clearance row sees too, and both sides of those chords are prescribed.
    TissueFile tied = make_layered_tied_slab();
    pair_named(tied, "left end on left jaw").offset_m = 0.0005;
    const TissueReport report = validated(tied);
    matches(report, R"({
      "format": "astra.tissue.expected-failures.v1",
      "failures": [
        {"id": "attachment.target_gap", "subject": "attachment left grip", "severity": "error"},
        {"id": "contact.curved_clearance", "subject": "contact pair left end on left jaw",
         "severity": "error"},
        {"id": "contact.constraint_compatibility", "subject": "contact pair left end on left jaw",
         "severity": "error"}]
    })");
    CHECK(find(report, "attachment.target_gap", "attachment left grip")
              ->witness.find("below pair left end on left jaw's offset") != std::string::npos);
  }

  SUBCASE("a held node off the declared gap") {
    // An interior corner of the left end face (y = 0, z = 7.5 mm) moved 0.02 mm into the slab in
    // the construction and every state alike, so it is still where its jaw carries it (the pose
    // binding holds) and it is 0.42 mm from the jaw. A corner node's quadratic shape function
    // integrates to zero over each of its flat faces, so no cell's volume moves to first order.
    TissueFile tied = make_layered_tied_slab();
    const Vector<u32> held = fixture::read<u32>(tied, "set.left");
    const Vector<Vec3> nodes = fixture::read<Vec3>(tied, "fat.nodes");
    u32 moved = ~0u;
    for (const u32 v : held)
      if (std::fabs(nodes[v].y) < 1.0e-6f && std::fabs(nodes[v].z - 0.0075f) < 1.0e-6f) moved = v;
    REQUIRE(moved != ~0u);
    for (const char* block : {"fat.nodes", "state.rest", "state.reference", "state.compressed"}) {
      Vector<Vec3> x = fixture::read<Vec3>(tied, block);
      x[moved].x += 2.0e-5f;
      fixture::replace(tied, block, x);
    }
    // The certificate record names the reference's bytes, which moved with it.
    tied.definition.certificates[0].state_sha256 = sha256_hex(tied.find("state.reference")->bytes);
    const TissueReport report = validated(tied);
    matches(report, R"({
      "format": "astra.tissue.expected-failures.v1",
      "failures": [{"id": "attachment.target_gap", "subject": "attachment left grip",
                    "severity": "error"}]
    })");
    CHECK(find(report, "attachment.target_gap", "attachment left grip")
              ->witness.find("node " + std::to_string(moved) + " at 0.42 mm") != std::string::npos);
  }

  SUBCASE("a coincident attachment that declares a gap") {
    // The fusiform's origin is coincident, excluded against its handle, which is 0.7 mm off: a
    // gap declared on it is a separated tie spelled as a coincident one.
    TissueFile fusiform = make_layered_fusiform();
    fusiform.definition.attachments[0].gap_m = 0.0007;
    fusiform.definition.requirements.records.push_back("Attachment.gap_m");
    const TissueReport report = validated(fusiform);
    matches(report, R"({
      "format": "astra.tissue.expected-failures.v1",
      "failures": [{"id": "attachment.target_gap", "subject": "attachment origin",
                    "severity": "error"}]
    })");
    CHECK(find(report, "attachment.target_gap", "attachment origin")
              ->witness.find("a coincident attachment declares a gap") != std::string::npos);
  }

  SUBCASE("a spring that declares a separated interface and a gap") {
    // A spring reads neither: its stretch is a force. It fails its enforcement, never the tie's
    // row.
    TissueFile fusiform = make_layered_fusiform();
    fusiform.definition.attachments[1].interface = AttachmentInterface::Separated;
    fusiform.definition.attachments[1].gap_m = 0.0007;
    const TissueReport report = validated(fusiform);
    matches(report, R"({
      "format": "astra.tissue.expected-failures.v1",
      "failures": [{"id": "attachment.enforcement", "subject": "attachment insertion",
                    "severity": "error"}]
    })");
    CHECK(find(report, "attachment.enforcement", "attachment insertion")
              ->witness.find("a spring attachment declares interface Separated") !=
          std::string::npos);
    CHECK(find(report, "attachment.target_gap", "attachment insertion") == nullptr);
  }
}

TEST_CASE("layered: the slab's variant fails the rows chosen, and its declaration matches") {
  TissueFile slab = make_layered_slab();
  // An incident exclusion that names two faces sharing no node: it masks a nonincident pair.
  const Vector<u32> upper = fixture::read<u32>(slab, "surface.upper");
  fixture::replace(slab, "exclusion.b",
                   Vector<u32>{upper[upper.size() - 2], upper[upper.size() - 1]}, 2);
  // A depot share that leaves one cell over: volume added.
  Vector<f32> right = fixture::read<f32>(slab, "depot.right");
  right[0] += 0.5f;
  fixture::replace(slab, "depot.right", right);
  // The base raised to 0.05 mm under the fat: inside the pair's 0.1 mm offset at every state.
  Vector<Vec3> base = fixture::read<Vec3>(slab, "base.vertices");
  for (Vec3& v : base)
    v.z += 0.00065f;
  fixture::replace(slab, "base.vertices", base);
  // A skin that does not declare its coincidence with the boundary.
  slab.definition.material_skins[0].coincident = false;

  const TissueReport report = validated(slab);
  CHECK(report.errors == 5);
  ExpectationResult result;
  compare_expectation(report, declared(R"({
    "format": "astra.tissue.expected-failures.v1",
    "match": "exact multiset of id, subject, severity; no missing or additional failures",
    "failures": [
      {"id": "contact.exclusions", "subject": "contact pair skin on skin", "severity": "error"},
      {"id": "fat.depot_partition", "subject": "depot partition depots", "severity": "error"},
      {"id": "fat.mass_ledger", "subject": "thickness field fat", "severity": "error"},
      {"id": "contact.curved_clearance", "subject": "contact pair fat on base",
       "severity": "error"},
      {"id": "skin.material_binding", "subject": "skin skin", "severity": "error"}
    ]
  })"),
                      result);
  INFO(expectation_text(result));
  CHECK(result.matched());
  // Each failure says where.
  CHECK(find(report, "contact.exclusions", "contact pair skin on skin")
            ->witness.find("share no node") != std::string::npos);
  CHECK(find(report, "fat.depot_partition", "depot partition depots")->witness.find("cell 0") !=
        std::string::npos);
  CHECK(find(report, "contact.curved_clearance", "contact pair fat on base")
            ->witness.find("state construction") != std::string::npos);
}

TEST_CASE("layered: the fusiform's variant fails the rows chosen, and its declaration matches") {
  TissueFile fusiform = make_layered_fusiform();
  // An active target without the transverse compensation: det G is sqrt(lambda), not one, and the
  // snapshot is not the law's. Its recorded hash follows it, so the sample itself stays sound.
  const Vector<Vec3> reference = fixture::read<Vec3>(fusiform, "sample.identity");
  Vector<Vec3> wrong;
  const f64 lambda = 1.0 - 0.2 * 0.5;
  for (const Vec3& p : reference) {
    const f64 x = static_cast<f64>(p.x);
    const f64 z = static_cast<f64>(p.z);
    const f64 s = 2.0 * x / 0.12;
    wrong.push_back(
        Vec3{static_cast<f32>(lambda * x), p.y,
             static_cast<f32>(z / std::sqrt(lambda) +
                              0.004 * std::sin(3.14159265358979 / 3.0) * (1.0 - s * s))});
  }
  fixture::replace(fusiform, "sample.active", wrong);
  reseal_sample(fusiform, "active", "sample.active");
  // An essential attachment that declares a stiffness: a spring spelled as exact.
  fusiform.definition.attachments[0].stiffness_pa = 1.0e5;
  // A frame state that scales its frame.
  for (FrameState& s : fusiform.definition.frame_states)
    if (s.state == "posed")
      for (f64& r : s.rotation)
        r *= 1.001;

  const TissueReport report = validated(fusiform);
  ExpectationResult result;
  compare_expectation(report, declared(R"({
    "format": "astra.tissue.expected-failures.v1",
    "match": "exact multiset of id, subject, severity; no missing or additional failures",
    "failures": [
      {"id": "muscle.target_volume", "subject": "region muscle", "severity": "error"},
      {"id": "muscle.objectivity", "subject": "region muscle", "severity": "error"},
      {"id": "attachment.enforcement", "subject": "attachment origin", "severity": "error"},
      {"id": "frame.rigidity", "subject": "frame insertion handle", "severity": "error"}
    ]
  })"),
                      result);
  INFO(expectation_text(result));
  CHECK(result.matched());
  CHECK(find(report, "attachment.enforcement", "attachment origin")
            ->witness.find("never read as one") != std::string::npos);
  CHECK(find(report, "muscle.target_volume", "region muscle")->witness.find("sample active") !=
        std::string::npos);
}

TEST_CASE("layered: an essential attachment is exact, and a version-1 attachment is a spring") {
  // One held node moved a micrometre in the posed state: the essential origin says so.
  TissueFile fusiform = make_layered_fusiform();
  Vector<Vec3> posed = fixture::read<Vec3>(fusiform, "state.posed");
  const Vector<u32> origin = fixture::read<u32>(fusiform, "set.origin");
  posed[origin[3]].y += 1.0e-6f;
  fixture::replace(fusiform, "state.posed", posed);
  TissueReport report = validated(fusiform);
  const ValidationRow* binding = find(report, "attachment.pose_binding", "attachment origin");
  REQUIRE(binding != nullptr);
  CHECK(binding->verdict == Verdict::fail);
  CHECK(binding->witness.find("state posed") != std::string::npos);

  // An attachment written before version 2 — no enforcement — reads as the spring it always was,
  // and gets none of the new rows.
  JsonValue json;
  REQUIRE(parse_json(R"({"name": "rim", "region": "slab", "nodes": "rim", "kind": "Fixed",
                         "target_kind": "Frame", "target": "box"})",
                     json)
              .ok);
  Attachment a;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(a, json, ctx));
  CHECK(a.enforcement == AttachmentEnforcement::Spring);
  report = validated(make_synthetic_tissue().file);
  CHECK(count(report, "attachment.enforcement") == 0);
  CHECK(count(report, "attachment.pose_binding") == 0);
}

TEST_CASE("layered: a file that uses none of the records gets none of the rows") {
  const TissueReport report = validated(make_synthetic_tissue().file);
  for (const ValidationRow& r : report.rows) {
    const std::string_view id = r.id;
    INFO(r.id);
    CHECK(id.rfind("muscle.", 0) != 0);
    CHECK(id.rfind("fat.", 0) != 0);
    CHECK(id.rfind("skin.", 0) != 0);
    CHECK(id.rfind("surface.", 0) != 0);
    CHECK(id.rfind("contact.", 0) != 0);
    CHECK(id != "definition.requirements");
    CHECK(id != "reference.certificate_provenance");
  }
}

TEST_CASE("layered: both fixtures round-trip through the interchange and the container") {
  engine::test::TempDir tmp("tissue_layered_round_trip");
  for (const TissueFile& file :
       {make_layered_slab(), make_layered_fusiform(), make_layered_tied_slab()}) {
    INFO(file.definition.name);
    std::string error;
    REQUIRE(export_interchange(file, tmp.path(), "fixture", &error));
    TissueFile imported;
    REQUIRE(import_interchange(tmp.file("fixture.json"), imported, &error));
    CHECK(imported.definition.material_surfaces == file.definition.material_surfaces);
    CHECK(imported.definition.contact_pairs == file.definition.contact_pairs);
    CHECK(imported.definition.attachments == file.definition.attachments);
    CHECK(imported.definition.requirements == file.definition.requirements);
    Vector<u8> bytes;
    REQUIRE(encode_tissue_file(imported, bytes, &error));
    TissueFile read;
    REQUIRE(read_tissue_file_memory(bytes, read, &error));
    CHECK(read.warnings.empty());
    Vector<u8> again;
    REQUIRE(encode_tissue_file(read, again, &error));
    CHECK(again == bytes);
    // The container, the interchange and the file as generated give one report.
    const std::string a = write_json(rows_json(validated(file)));
    CHECK(write_json(rows_json(validated(imported))) == a);
    CHECK(write_json(rows_json(validated(read))) == a);
  }
}

TEST_CASE("layered: a required row the data never reaches fails the requirements row") {
  TissueFile slab = make_layered_slab();
  slab.definition.requirements.rows.push_back("muscle.target_volume");   // no rest driver here
  slab.definition.requirements.blocks.push_back("QuadraticTetrahedra");  // it has those
  const TissueReport report = validated(slab);
  const ValidationRow* r = find(report, "definition.requirements", "the definition");
  REQUIRE(r != nullptr);
  CHECK(r->verdict == Verdict::fail);
  CHECK(r->witness.find("muscle.target_volume never ran") != std::string::npos);
}

// The realized thickness against the law's (fat.thickness_ripple). Every fixture here is a box of
// straight-sided ten-node cells, 160 x 80 x 15 mm, on a flat lower surface.
TEST_CASE("layered: the thickness a field's cells realize is held to its law") {
  const auto row_of = [](const TissueReport& report) {
    const ValidationRow* r = find(report, "fat.thickness_ripple", "thickness field fat");
    REQUIRE(r != nullptr);
    return r;
  };
  const auto number_of = [](const ValidationRow& r, const char* key) {
    f64 out = std::nan("");
    const JsonValue* v = r.value.find(key);
    if (v != nullptr) v->get_f64(out);
    return out;
  };
  // The node of the box at a place, to a micrometre.
  const auto node_at = [](const Vector<Vec3>& nodes, f32 x, f32 y, f32 z) {
    u32 found = ~0u;
    for (u32 i = 0; i < nodes.size(); ++i)
      if (std::fabs(nodes[i].x - x) < 1.0e-6f && std::fabs(nodes[i].y - y) < 1.0e-6f &&
          std::fabs(nodes[i].z - z) < 1.0e-6f)
        found = i;
    REQUIRE(found != ~0u);
    return found;
  };
  // Moves one node by `by` in the construction and every state alike, and reseals what names the
  // reference's bytes.
  const auto move_node = [](TissueFile& file, u32 node, Vec3 by) {
    for (const char* block : {"fat.nodes", "state.rest", "state.reference", "state.compressed"}) {
      Vector<Vec3> x = fixture::read<Vec3>(file, block);
      x[node] = x[node] + by;
      fixture::replace(file, block, x);
    }
    file.definition.certificates[0].state_sha256 = sha256_hex(file.find("state.reference")->bytes);
  };
  const auto matches = [](const TissueReport& report, const char* declaration) {
    ExpectationResult result;
    compare_expectation(report, declared(declaration), result);
    INFO(expectation_text(result));
    CHECK(result.matched());
  };
  // The report's one region, fat, is not checked for `why`, with all of its nodes.
  const auto not_checked_for = [](const TissueReport& report, const std::string& why, u32 nodes) {
    REQUIRE(report.reach.size() == 1);
    CHECK(report.reach[0].region == "fat");
    CHECK(report.reach[0].why == why);
    CHECK(report.reach[0].nodes == nodes);
    CHECK(report.reach[0].nodes_past == 0);
    CHECK(regions_not_checked(report) == 1);
    CHECK(not_checked_text(report) ==
          "not checked: the thickness of 1 of 1 regions, " + std::to_string(nodes) + " of " +
              std::to_string(nodes) + " nodes: fat (" + why + ")");
  };
  const char* k_ripple_alone = R"({
    "format": "astra.tissue.expected-failures.v1",
    "failures": [{"id": "fat.thickness_ripple", "subject": "thickness field fat",
                  "severity": "error"}]
  })";

  SUBCASE("the box as built: 15 mm at every node measured") {
    const TissueReport report = validated(make_layered_slab());
    const ValidationRow* r = row_of(report);
    MESSAGE("as built: " << write_json(r->value));
    CHECK(r->severity == Severity::error);
    CHECK(r->verdict == Verdict::pass);
    CHECK(r->threshold.find("chordal") != std::string::npos);
    // 64 faces of the lower surface: 17 x 9 nodes, the 48 on its rim not measured.
    CHECK(number_of(*r, "nodes_measured") == 105.0);
    CHECK(number_of(*r, "rim_nodes") == 48.0);
    CHECK(number_of(*r, "nodes_where_the_surface_turns") == 0.0);
    CHECK(number_of(*r, "nodes_outside_the_range") == 0.0);
    CHECK(number_of(*r, "declared_min_mm") == doctest::Approx(15.0).epsilon(1e-12));
    CHECK(number_of(*r, "declared_max_mm") == doctest::Approx(15.0).epsilon(1e-12));
    CHECK(std::fabs(number_of(*r, "realized_min_mm") - 15.0) < 1.0e-5);
    CHECK(std::fabs(number_of(*r, "realized_max_mm") - 15.0) < 1.0e-5);
    CHECK(number_of(*r, "ripple_mm") < 1.0e-5);
    // Straight-sided cells: the chords are the faces, to the float32 of a midpoint.
    CHECK(number_of(*r, "chord_deviation_mm") < 1.0e-5);
  }

  SUBCASE("one node of the upper surface raised 0.02 mm: the ledger holds and the ripple fails") {
    // A corner node at the middle of the upper surface, raised in the construction and every
    // state alike. A corner node's quadratic shape function integrates to zero over each flat
    // face, so no cell's volume moves to first order: the mass ledger still passes, and the
    // thickness under that node is 15.02 mm where the law says 15.
    TissueFile slab = make_layered_slab();
    const Vector<Vec3> nodes = fixture::read<Vec3>(slab, "fat.nodes");
    const u32 below = node_at(nodes, 0.0f, 0.0f, 0.0f);
    move_node(slab, node_at(nodes, 0.0f, 0.0f, 0.015f), Vec3{0.0f, 0.0f, 2.0e-5f});
    const TissueReport report = validated(slab);
    matches(report, k_ripple_alone);
    const ValidationRow* r = row_of(report);
    CHECK(r->verdict == Verdict::fail);
    CHECK(r->witness == "node " + std::to_string(below) +
                            " at (0.00000, 0.00000, 0.00000): the realized thickness is 15.02 mm, "
                            "0.02 mm above the law's 15 mm");
    MESSAGE("one node raised: " << r->witness << " " << write_json(r->value));
    CHECK(number_of(*r, "nodes_outside_the_range") == 1.0);
    CHECK(number_of(*r, "ripple_mm") == doctest::Approx(0.02).epsilon(1e-3));
    CHECK(find(report, "fat.mass_ledger", "thickness field fat")->verdict == Verdict::pass);
    CHECK(find(report, "fat.thickness_positive", "thickness field fat")->verdict == Verdict::pass);

    // The same body under a law that declares a modulation of 1%: 14.85 to 15.15 mm, and the
    // 0.02 mm is inside it.
    slab.definition.thickness_fields[0].law = "cosine-modulation-v1";
    JsonValue coefficients = JsonValue::object();
    coefficients.set("modulation", JsonValue(0.01));
    coefficients.set("length_m", JsonValue(0.16));
    coefficients.set("width_m", JsonValue(0.08));
    slab.definition.thickness_fields[0].coefficients = coefficients;
    const TissueReport modulated = validated(slab);
    check_clean(modulated);
    CHECK(number_of(*row_of(modulated), "declared_min_mm") == doctest::Approx(14.85));
    CHECK(number_of(*row_of(modulated), "declared_max_mm") == doctest::Approx(15.15));
  }

  SUBCASE("the same node lowered: below the law and named the same way") {
    TissueFile slab = make_layered_slab();
    const Vector<Vec3> nodes = fixture::read<Vec3>(slab, "fat.nodes");
    const u32 below = node_at(nodes, 0.0f, 0.0f, 0.0f);
    move_node(slab, node_at(nodes, 0.0f, 0.0f, 0.015f), Vec3{0.0f, 0.0f, -2.0e-5f});
    const TissueReport report = validated(slab);
    matches(report, k_ripple_alone);
    CHECK(row_of(report)->witness ==
          "node " + std::to_string(below) +
              " at (0.00000, 0.00000, 0.00000): the realized thickness is 14.98 mm, 0.02 mm "
              "below the law's 15 mm");
  }

  SUBCASE("a curved cell elsewhere does not hide a ripple of a far face") {
    // An edge node 0.2 mm off its edge's middle curves the faces that share it and moves the
    // thickness nowhere: inside the slab, or along the plane of the upper surface. The last one's
    // faces share the rippled node itself with straight ones, and the straight ones decide there.
    struct Curved {
      const char* where;
      Vec3 node;
      Vec3 by;
    };
    const Curved places[] = {
        {"between inner cells", Vec3{0.05f, 0.02f, 0.0075f}, Vec3{0.0f, 0.0f, 2.0e-4f}},
        {"in the upper surface, away", Vec3{0.05f, 0.02f, 0.015f}, Vec3{0.0f, 2.0e-4f, 0.0f}},
        {"in the upper surface, beside", Vec3{0.01f, 0.0f, 0.015f}, Vec3{0.0f, 2.0e-4f, 0.0f}}};
    for (const Curved& place : places) {
      INFO(place.where);
      TissueFile slab = make_layered_slab();
      const Vector<Vec3> nodes = fixture::read<Vec3>(slab, "fat.nodes");
      const u32 below = node_at(nodes, 0.0f, 0.0f, 0.0f);
      const u32 above = node_at(nodes, 0.0f, 0.0f, 0.015f);
      move_node(slab, node_at(nodes, place.node.x, place.node.y, place.node.z), place.by);
      // The premise: the largest deviation over every face of every cell, about 0.1 mm, is more
      // than the 0.02 mm ripple, so a tolerance taken from it would cover the ripple.
      const Vector<Vec3> x = fixture::read<Vec3>(slab, "fat.nodes");
      const Vector<u32> cells = fixture::read<u32>(slab, "fat.cells");
      f64 anywhere = 0.0;
      for (u32 c = 0; c + 9 < cells.size(); c += 10)
        for (const auto& local : p2::k_face_nodes) {
          query::D3 p[6];
          for (u32 k = 0; k < 6; ++k)
            p[k] = query::d3(x[cells[c + local[k]]]);
          anywhere = std::max(anywhere, p2::chord_deviation(p));
        }
      REQUIRE(anywhere > 2.0e-5);
      // Curved and not rippled: 15 mm everywhere, and it passes.
      const TissueReport curved = validated(slab);
      CHECK(row_of(curved)->verdict == Verdict::pass);
      CHECK(number_of(*row_of(curved), "ripple_mm") < 1.0e-5);
      // Rippled as well: the node is named as it is on the straight-sided slab.
      move_node(slab, above, Vec3{0.0f, 0.0f, 2.0e-5f});
      const TissueReport rippled = validated(slab);
      const ValidationRow* r = row_of(rippled);
      CHECK(r->verdict == Verdict::fail);
      CHECK(number_of(*r, "nodes_outside_the_range") == 1.0);
      CHECK(r->witness ==
            "node " + std::to_string(below) +
                " at (0.00000, 0.00000, 0.00000): the realized thickness is 15.02 mm, 0.02 mm "
                "above the law's 15 mm");
    }
  }

  SUBCASE("a lower surface that is not flat is skipped and never passed") {
    // An edge node inside the lower surface pushed 0.02 mm out of its plane: the faces that share
    // it curve, the chords' normals at their nodes turn, and the row says it did not measure.
    TissueFile slab = make_layered_slab();
    const Vector<Vec3> nodes = fixture::read<Vec3>(slab, "fat.nodes");
    move_node(slab, node_at(nodes, 0.01f, 0.0f, 0.0f), Vec3{0.0f, 0.0f, -2.0e-5f});
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    CHECK(r->verdict == Verdict::skipped);
    CHECK(r->note.find("the reference surface turns at") != std::string::npos);
    CHECK(number_of(*r, "nodes_where_the_surface_turns") > 0.0);
    not_checked_for(report, "curved reference surface", nodes.size());
  }

  SUBCASE("a reference surface that is all rim is skipped and the note blames no curvature") {
    // One face: its six nodes are all on its edges, so there is no node to measure from.
    TissueFile slab = make_layered_slab();
    const Vector<u32> lower = fixture::read<u32>(slab, "surface.lower");
    fixture::replace(slab, "surface.lower", Vector<u32>{lower[0], lower[1]}, 2);
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    REQUIRE(number_of(*r, "rim_nodes") == 6.0);
    REQUIRE(number_of(*r, "nodes_measured") == 0.0);
    REQUIRE(number_of(*r, "nodes_where_the_surface_turns") == 0.0);
    CHECK(r->verdict == Verdict::skipped);
    CHECK(r->note == "the reference surface has no node off its rim: nothing is measured");
    CHECK(r->value.find("realized_min_mm") == nullptr);
    not_checked_for(report, "no node off the rim", fixture::read<Vec3>(slab, "fat.nodes").size());
  }

  SUBCASE("a reference surface with one node off its rim is measured there") {
    // Two faces that share an edge: the node at its middle is the one off the rim.
    TissueFile slab = make_layered_slab();
    const Vector<u32> lower = fixture::read<u32>(slab, "surface.lower");
    const Vector<u32> cells = fixture::read<u32>(slab, "fat.cells");
    const auto corner = [&](u32 face, u32 k) {
      return cells[10 * lower[2 * face] + p2::k_face_nodes[lower[2 * face + 1]][k]];
    };
    u32 partner = 0;
    for (u32 face = 1; 2 * face + 1 < lower.size() && partner == 0; ++face) {
      u32 shared = 0;
      for (u32 a = 0; a < 3; ++a)
        for (u32 b = 0; b < 3; ++b)
          shared += corner(0, a) == corner(face, b) ? 1u : 0u;
      if (shared == 2) partner = face;
    }
    REQUIRE(partner != 0);
    fixture::replace(
        slab, "surface.lower",
        Vector<u32>{lower[0], lower[1], lower[2 * partner], lower[2 * partner + 1]}, 2);
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    REQUIRE(number_of(*r, "rim_nodes") == 8.0);
    REQUIRE(number_of(*r, "nodes_measured") == 1.0);
    CHECK(r->verdict == Verdict::pass);
    CHECK(regions_not_checked(report) == 0);
    CHECK(not_checked_text(report).empty());
  }

  SUBCASE("a reference surface with nothing across from it fails") {
    // Both faces of the slab named as the reference surface: what is left of the boundary is the
    // side walls, which every inward ray runs beside and none meets.
    TissueFile slab = make_layered_slab();
    Vector<u32> both = fixture::read<u32>(slab, "surface.lower");
    for (const u32 v : fixture::read<u32>(slab, "surface.upper"))
      both.push_back(v);
    fixture::replace(slab, "surface.lower", both, 2);
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    CHECK(r->verdict == Verdict::fail);
    CHECK(r->witness.find("no far boundary along the inward normal") != std::string::npos);
    CHECK(number_of(*r, "nodes_without_far_boundary") == 210.0);
    CHECK(number_of(*r, "nodes_measured") == 0.0);
  }

  // The slab with every node moved by `by`, in the construction and every state alike. The offsets
  // below are whole 512ths of a metre, so what rounds is the slab's own coordinate.
  const auto moved_slab = [](Vec3 by) {
    TissueFile slab = make_layered_slab();
    for (const char* block : {"fat.nodes", "state.rest", "state.reference", "state.compressed"}) {
      Vector<Vec3> x = fixture::read<Vec3>(slab, block);
      for (Vec3& p : x)
        p = p + by;
      fixture::replace(slab, block, x);
    }
    slab.definition.certificates[0].state_sha256 = sha256_hex(slab.find("state.reference")->bytes);
    return slab;
  };
  // The largest coordinate of the construction, metres, whatever its axis and sign.
  const auto farthest = [](const TissueFile& file) {
    f32 out = 0.0f;
    for (const Vec3& p : fixture::read<Vec3>(file, "fat.nodes"))
      out = std::max({out, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z)});
    return out;
  };

  SUBCASE("a body just inside the distance the tolerance holds to is checked") {
    // The upper surface at 499.4 mm, along the axis the thickness is measured on.
    const TissueFile slab = moved_slab(Vec3{0.0f, 0.0f, 0.484375f});
    REQUIRE(farthest(slab) < 0.5f);
    REQUIRE(farthest(slab) > 0.499f);
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    CHECK(r->verdict == Verdict::pass);
    CHECK(number_of(*r, "nodes_measured") == 105.0);
    CHECK(number_of(*r, "checked_below_mm") == 500.0);
    CHECK(r->value.find("not_checked") == nullptr);
    // The report counts the region and leaves nothing unchecked.
    REQUIRE(report.reach.size() == 1);
    CHECK(report.reach[0].region == "fat");
    CHECK(report.reach[0].nodes_past == 0);
    CHECK(report.reach[0].why.empty());
    CHECK(regions_not_checked(report) == 0);
    CHECK(not_checked_text(report).empty());
  }

  SUBCASE("a body just past that distance is named as not checked and neither passes nor fails") {
    // Past it upward by 1.3 mm and, on another axis and side of the origin, by 1.9 mm; each as
    // built and with an upper node raised a whole millimetre, which no tolerance would cover.
    for (const Vec3 by : {Vec3{0.0f, 0.0f, 0.486328125f}, Vec3{-0.421875f, 0.0f, 0.0f}}) {
      TissueFile slab = moved_slab(by);
      REQUIRE(farthest(slab) >= 0.5f);
      REQUIRE(farthest(slab) < 0.502f);
      const u32 above =
          node_at(fixture::read<Vec3>(make_layered_slab(), "fat.nodes"), 0.0f, 0.0f, 0.015f);
      for (const f32 raised : {0.0f, 1.0e-3f}) {
        INFO("moved by (" << by.x << ", " << by.y << ", " << by.z << "), raised " << raised);
        move_node(slab, above, Vec3{0.0f, 0.0f, raised});
        const TissueReport report = validated(slab);
        const ValidationRow* r = row_of(report);
        CHECK(r->verdict == Verdict::skipped);
        CHECK(r->witness.empty());
        CHECK(r->note.rfind("not checked: node ", 0) == 0);
        CHECK(r->note.find("of region fat at (") != std::string::npos);
        CHECK(r->value.find("not_checked") != nullptr);
        CHECK(number_of(*r, "farthest_coordinate_mm") >= 500.0);
        CHECK(r->value.find("nodes_measured") == nullptr);
        CHECK(regions_not_checked(report) == 1);
      }
    }
  }

  SUBCASE("the one of two regions past that distance is named with its share of the body") {
    // The slab where it is built, and the same cells again as a region 'far' with a thickness
    // field of its own, 1.9 mm past the distance along x.
    TissueFile slab = make_layered_slab();
    Vector<Vec3> nodes = fixture::read<Vec3>(slab, "fat.nodes");
    const u32 each = nodes.size();
    f32 least = 0.0f;
    u32 past = 0;
    for (Vec3& p : nodes) {
      p.x -= 0.421875f;
      least = std::min(least, p.x);
      past += p.x <= -0.5f ? 1u : 0u;
    }
    INFO("region fat as built, region far moved by (-0.421875, 0, 0)");
    REQUIRE(farthest(slab) < 0.5f);
    REQUIRE(least < -0.5f);
    REQUIRE(past > 0);
    REQUIRE(past < each);
    fixture::add(slab, "far.nodes", BlockKind::RegionNodes, nodes);
    TissueDefinition& d = slab.definition;
    Region region = d.regions[0];
    region.name = "far";
    region.nodes = "far.nodes";
    d.regions.push_back(region);
    MaterialBoundarySurface surface = d.material_surfaces[1];
    REQUIRE(surface.name == "lower");
    surface.name = "far lower";
    surface.region = "far";
    d.material_surfaces.push_back(surface);
    ThicknessField field = d.thickness_fields[0];
    field.name = "far";
    field.region = "far";
    field.surface = "far lower";
    d.thickness_fields.push_back(field);

    const TissueReport report = validated(slab);
    CHECK(row_of(report)->verdict == Verdict::pass);
    const ValidationRow* r = find(report, "fat.thickness_ripple", "thickness field far");
    REQUIRE(r != nullptr);
    CHECK(r->verdict == Verdict::skipped);
    CHECK(number_of(*r, "nodes") == static_cast<f64>(each));
    CHECK(number_of(*r, "nodes_not_checked") == static_cast<f64>(each));
    CHECK(number_of(*r, "nodes_past_the_distance") == static_cast<f64>(past));
    CHECK(regions_not_checked(report) == 1);
    CHECK(not_checked_text(report) ==
          "not checked: the thickness of 1 of 2 regions, " + std::to_string(each) + " of " +
              std::to_string(2 * each) + " nodes: far (" + std::to_string(past) + " of its " +
              std::to_string(each) + " nodes too far from the origin)");
    JsonValue share = JsonValue::object();
    JsonValue names = JsonValue::array();
    names.push_back(JsonValue("far"));
    JsonValue reasons = JsonValue::array();
    reasons.push_back(JsonValue("position error"));
    share.set("regions", JsonValue(1u));
    share.set("regions_total", JsonValue(u64{2}));
    share.set("nodes", JsonValue(u64{each}));
    share.set("nodes_total", JsonValue(u64{each} * 2));
    share.set("names", std::move(names));
    share.set("reasons", std::move(reasons));
    const JsonValue line = rows_json(report);
    REQUIRE(line.find("not_checked") != nullptr);
    CHECK(write_json(*line.find("not_checked")) == write_json(share));
  }

  SUBCASE("a law this build does not evaluate is skipped") {
    TissueFile slab = make_layered_slab();
    slab.definition.thickness_fields[0].law = "sampled-v1";
    const TissueReport report = validated(slab);
    const ValidationRow* r = row_of(report);
    CHECK(r->verdict == Verdict::skipped);
    CHECK(r->note == "law 'sampled-v1' is not one this build evaluates");
    not_checked_for(report, "law not evaluated", fixture::read<Vec3>(slab, "fat.nodes").size());
  }

  SUBCASE("a region with one of its two fields not checked is counted once and not checked") {
    for (const u32 unknown : {0u, 1u}) {
      INFO("field " << unknown << " of the region has a law this build does not evaluate");
      TissueFile slab = make_layered_slab();
      ThicknessField second = slab.definition.thickness_fields[0];
      second.name = "again";
      slab.definition.thickness_fields.push_back(second);
      slab.definition.thickness_fields[unknown].law = "sampled-v1";
      const TissueReport report = validated(slab);
      const ValidationRow* one = row_of(report);
      const ValidationRow* two = find(report, "fat.thickness_ripple", "thickness field again");
      REQUIRE(two != nullptr);
      REQUIRE(one->verdict == (unknown == 0 ? Verdict::skipped : Verdict::pass));
      REQUIRE(two->verdict == (unknown == 1 ? Verdict::skipped : Verdict::pass));
      not_checked_for(report, "law not evaluated", fixture::read<Vec3>(slab, "fat.nodes").size());
    }
  }
}
