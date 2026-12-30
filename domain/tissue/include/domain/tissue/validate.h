#pragma once

// The tissue definition's validators and its report (docs/subsystems/tissue.md, "Validators";
// docs/plan/05-simulation.md §5.16, the 2026-09-23 addendum; docs/plan/07-content-pipeline.md
// §7.11).
//
// **Every validator is a row with a stated threshold and a witness.** A row says what it checked,
// the number it measured, the threshold it held that number to, and what to look at when it fails —
// a node, a vertex id, a triangle pair — so that a failure is a place and not a mood. Rows have a
// severity: an `error` row is a definition that is wrong (a node inside its frame, a reversed
// image, the observation not bitwise the base outside its domain), a `warning` row is a quality
// gate the plan states a threshold for (a cage wider than one solve group, the cover outside its
// declared range on too much of the roof), and an `info` row is a number the review asks to see
// reported and never gated (the four volumes, the transfer decomposition, the projection
// diagnostic, the acceptance record). `engine-content tissue validate` exits 1 when any error row
// fails.
//
// **A thickness that was not checked is not a pass.** A region a thickness field names is not
// checked when it is too far from the origin, its reference surface is curved or has no node off
// its rim, or its law is not one this build evaluates. Its row is skipped, and the report
// keeps which regions were, why, and how much of the body they are (`reach`): `validate` exits 4
// when there is one and no error row failed. A row skipped for any other reason is not in `reach`
// as unchecked and leaves the exit as it was.
//
// **The report is the numbers the rows stand on**, grouped by region, frame, binding and state, in
// millimetres and millilitres, because that is how the reviews state them: `engine-content tissue
// report` prints it as one JSON line.
//
// Nothing here simulates. The states are node positions the authoring side solved; the engine
// binds, transfers, measures and checks them. The first runtime solver is a later capability.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/tissue/tissue_file.h>

#include <string>

namespace engine::tissue {

enum class Severity : u8 { error, warning, info };
enum class Verdict : u8 { pass, fail, info, skipped };

const char* severity_name(Severity severity) noexcept;
const char* verdict_name(Verdict verdict) noexcept;

struct ValidationRow {
  std::string id;       // "frame.containment": what kind of check
  std::string subject;  // "frame thorax, region left, state supine": what it was run on
  Severity severity = Severity::info;
  Verdict verdict = Verdict::info;
  std::string threshold;  // the stated threshold, in words and numbers
  JsonValue value;        // what was measured
  std::string witness;    // where to look
  std::string note;       // why the row exists, in a sentence
};

struct ValidateOptions {
  // The most witnesses a row lists.
  u32 max_witnesses = 8;
  // Also transfer every binding's records under the other two normal modes and report how far the
  // modes are apart (the round-five closure's conformance comparison).
  bool compare_modes = true;
  // A derived cage's source, for the `cage.*` rows (cage.h): the reference file its derivation
  // names, and the SHA-256 of that file's bytes, which must be the one the cage records. Null when
  // the source is not supplied: the rows then find it in the file itself (a file that carries both
  // regions), or report that it was not handed over and skip what needs its cells.
  const TissueFile* cage_source = nullptr;
  std::string cage_source_sha256;
};

// A region whose thickness was to be measured (`fat.thickness_ripple`), and why it was not checked:
// "position error" (a node at or past the distance from the origin the measure's tolerance holds
// to), "curved reference surface", "no node off the rim" or "law not evaluated", and empty where it
// was. One such node, one turn of the surface, or one of several fields is enough for the whole
// region.
struct RegionReach {
  std::string region;
  u32 nodes = 0;
  u32 nodes_past = 0;  // the nodes past the distance; zero under the other reasons
  std::string why;
  bool checked() const noexcept { return why.empty(); }
};

struct TissueReport {
  Vector<ValidationRow> rows;
  JsonValue numbers;          // the report, by region, frame, binding and state
  u32 errors = 0;             // error rows that failed
  u32 warnings = 0;           // warning rows that failed
  Vector<RegionReach> reach;  // each region whose thickness was to be measured, once
};

// Runs every validator over a definition read from an interchange or a container.
void validate_tissue(const TissueFile& file, const ValidateOptions& options, TissueReport& out);

// How many regions of `report.reach` were not checked.
u32 regions_not_checked(const TissueReport& report) noexcept;
// Which regions were not checked, why, and how much of the total they are, in one line without its
// newline; empty when all were.
std::string not_checked_text(const TissueReport& report);

// {"errors", "warnings", "not_checked": {"regions", "regions_total", "nodes", "nodes_total",
// "names", "reasons"}, "rows": [...]} and, with the numbers, {"rows", "numbers", ...}.
// `not_checked` is always there, its counts zero when every region of `reach` was checked; `names`
// and `reasons` go together, one of each a region.
JsonValue rows_json(const TissueReport& report);
JsonValue report_json(const TissueReport& report);

}  // namespace engine::tissue
