# live-water-hollow

A live domain of water over the scene's own ground (roadmap W211; [water_live](../../../docs/subsystems/water_live.md#a-domain-over-a-scenes-own-ground)): the bed is the drawn terrain, a source on the uphill side, and the downhill edge open. It draws no water: the drawing is W192's, and a body for it is added with that row.

**The ground.** A waves terrain with no dunes (`dune_height` 0), 161 points a side over 40 m, so its grid is 0.25 m, the domain's cell. A ridge along z at x = −12 m, 2 m high, falling to nothing 20 m either side by its cosine profile, makes a slope that falls east; a basin 3 m across its radius and 0.8 m deep at x = 0 sits on the slope's flank, so its downhill lip (about 0.29 m at x = 3) is lower than its uphill one (about 1.16 m at x = −3) and its floor (about −0.14 m near x = 0.5). Past x = 8 the ground is flat at 0.

**The domain.** 18 m by 10 m from (−8, −5), cells of 0.25 m (72 by 40), datum −0.5 m, Manning's n 0.03, `bed_from_ground`. A source of 0.5 m³/s over 2 m by 2 m at x = −7 to −5 (16 cells), on the slope at about 1.6 m; the east edge open, the other three walls. No water at tick 0.

**What it does at the world's own rate.** The source's water runs down the slope into the hollow, fills it to its downhill lip, spills over it and runs down the slope to the open east edge. MEASURED-PENDING

**The case.** `apps/engine_view/tests/live_water_view_tests.cpp`, "a hollow on the scene's own ground fills, spills and leaves, counted": 1,200 frames offscreen, one 60 Hz tick each; the sources gave what the block says to single precision's round-off a step, water has left through the open edge, the account closes (held + out == tick 0 + sources + round-off, to the bound the page states), and two runs give the same state hash.

Offscreen by hand:

```powershell
build/msvc-debug/bin/engine-view --scene content/test-scenes/live-water-hollow/scene.json --offscreen --frames 1200 --width 64 --height 36 --audio off
```
