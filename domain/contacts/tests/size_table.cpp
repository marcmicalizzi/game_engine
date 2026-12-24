// Size table for domain/contacts (ADR-0019).
#include <core/base/size_table.h>
#include <domain/contacts/contacts.h>
#include <domain/contacts/table.h>

using namespace engine;

// The payload the bus copies for each contact that makes an event: a position (24), a normal and a
// strength (16), who and what (16), the row (4) and four bytes of kinds, source and match. A cache
// line with no padding, so what the delivery hash reads is every byte of it.
ENGINE_EXPECT_SIZE(64, 8, contacts::Contact);

// One a row of the table, walked in order inside a pair's few bands.
ENGINE_EXPECT_SIZE(16, 4, contacts::CompiledRow);

// One a footfall, for the tick it falls in: 54 bytes and two of padding.
ENGINE_EXPECT_SIZE(56, 8, contacts::Footstep);
