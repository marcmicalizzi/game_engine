// The instruction kind's step of 1024 copies, 16 block(s) of 64 (R290; occupancy_icache.slang says what
// a copy is and why the path is written in blocks).
#include "occupancy_icache.slang"

IBLOCKS_16(iblk, 0)
OCCUPANCY_ICACHE_BODY(ICALLS_16(iblk))
OCCUPANCY_CAPPED(icache_w48, icache_body, 48)
OCCUPANCY_CAPPED(icache_w12, icache_body, 12)
