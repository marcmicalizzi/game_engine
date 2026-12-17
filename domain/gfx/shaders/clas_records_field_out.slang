// The clas_records module of a session that leaves the field kinds out of the drawn structures
// (R321, a measurement switch, `renderer.trace.field_out`; docs/experiments/frame-waits-on-the-card.md,
// "The walk without the sward"): clas_records.slang compiled with RECORDS_FIELD_OUT, so
// `records_main` refuses a drawn entry of an instance untraced and shadowed at rest. The renderer
// takes only `records_main` from it; a session with the switch off runs the plain module, whose
// bytes this row leaves as they were.
#define RECORDS_FIELD_OUT 1
#include "clas_records.slang"
