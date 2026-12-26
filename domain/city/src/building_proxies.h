#pragma once

// The pieces a building's proxies are made of (docs/subsystems/city.md, "Interior cells"). Private
// to the module, and defined in fragment.cpp beside the box they share: the whole building's
// proxies (`append_building_proxies`) and one floor's (interior.cpp) are the same calls in another
// order, so a floor drawn alone cannot stand anywhere but where the building drawn whole has it.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/city/building.h>
#include <domain/city/fragment.h>
#include <domain/city/params.h>

namespace engine::city {

// The slab a floor stands on.
Proxy floor_slab_proxy(const Building& building, u32 floor);
// A floor's outside when its rooms are not made: four facade walls, and a band of glass along each
// facade with daylight.
void append_facade_bands(const Rules& rules, const Building& building, u32 floor,
                         Vector<Proxy>& out);
// The roof's slab, then the cores, each from its first floor to its last.
void append_roof_and_cores(const Building& building, Vector<Proxy>& out);
// One wall, and one window of `building.openings`.
Proxy wall_proxy(const Building& building, const Wall& wall);
Proxy window_proxy(const Building& building, const Opening& opening);

}  // namespace engine::city
