# contacts (domain, capability)

Status, 2026-12-24: the first stage of roadmap S176 (the sound). Its cases pass on MSVC in a debug
build; **no host runs it yet** (S191) and its cost is not measured.

**Purpose.** What happens at a contact. The physics reports that two bodies touched, a clip can say
when a foot comes down, and this module turns either into one event that says what met what, how
hard, and which row of the document's table answers it. The row names a sound; its columns for a
particle burst (R474) and a projected mark (R467) are there and nothing reads them yet. What the
strength is, why a pair has no order and which way a missing row falls come from
[the grounding page](../experiments/contact-sound-grounding.md).

**Owned data.** The compiled table (names to kinds, rows sorted by pair and edge, the sound names
once each), the tick's queued footsteps, the pairs that made an event lately, and up to four of the
ground's mask tiles for the surface query.

## What a surface is

`engine.contacts.SurfaceKind` is the one closed list: snow, cloth, litter, grass, sand, soil,
gravel, plastic, wood, concrete, stone, ceramic, metal, and `Unknown`. It is short because
listeners tell a few gross classes apart and not materials within one. Both sides of the world map
to it by **name**, in the table's `surfaces`, so no generator and no asset is named in code:

- **A ground layer** by `TerrainMaterialLayer.name`. A layer the table does not name is sand or snow
  when its `response` says so, a property any scene can declare, and else `Unknown` (`layer_kinds`).
- **A mesh's part** by its material role. `rock/granite` is looked up whole, then as `rock`, so one
  line covers a family and a longer name overrides it (`CompiledTable::surface`).

**The ground at a place** is `GroundSurfaces::at`: the mask level's weights there, read on the CPU
from the words the renderer uploads and with the shader's own formula, summed by kind, the largest
sum first. By kind and not by layer, because two grasses at 0.3 each are more grass than one stone at
0.4 is stone. A tie goes to the kind whose heaviest layer comes first in the palette, which does not
depend on the order a tile names its layers in. Where no layer is authored, and on a ground with no
mask level, the answer is the base the host gave. So it is outside the level: the tile is compared
with the level's range in 64 bits, because a tile's index is 32 and one 2^32 tiles away would name a
tile of the level. A place past 1e12 m is outside whatever spacing the file states, so the
millimetres always fit the integer they are cast to. The last four tiles asked are kept. A layer
composited by a coverage image with no mask level is not read: the images are the renderer's.

## The table

`engine.contacts.ContactTable` is a document record, at most one live in a document. A row is
(source, kind, kind, edge) to (sound, level):

- **The pair has no order.** A table that names one pair twice at one edge, either way round, is
  refused.
- **`Unknown` in a row means any surface.**
- **The strength is a speed**, m/s. For an impact, the speed the two closed at along the normal
  ([physics](physics.md#how-hard-two-bodies-met)); not the impulse or the energy, which hold the
  mass, so that a threshold would mean something else for each body. An author checks it by a drop:
  1 m/s is 5 cm, 4.4 m/s a metre. The cost: a heavy body and a light one at one speed get one row.
  For a step, the walker's speed over the ground. **The two are not one scale**, so `source` keeps
  their rows apart and neither answers for the other.
- **A row runs from its edge to the pair's next.** Under the first edge the pair is silent by the
  table's word. The edges are the author's; nothing published gives one.
- **`level_db` is added to the sound's own level**, at most 24, which is as far as a stage's gain
  goes. No absolute level is written anywhere, for want of a source.
- **An empty `sound`** is a row that is deliberately silent.

**A missing row** falls, in order, to the softer kind against any surface, the harder kind against
any, and the row for any two. The softer first because the softer body decides how stiff the pair is.
Past all of them the event is still raised, with no row, and counted (`ContactStats::unmatched`):
a table with a hole shows it.

`impact_min_mps`, `impact_repeat_s` and `step_repeat_s` have no default, and a table with rows of
that source and without them is refused by the field's name. A refusal reads
`rows[3].from_mps: must be finite and 0 or more`.

## A contact

`ContactSystem` runs once a tick in `PostPhysics`, after the world has stepped, and raises
`engine.contacts.Contact` on [the event bus](events.md), which delivers it at the same tick's
`EventsOut`. For each new contact between two bodies, in the physics world's own order (by body
pair, whichever worker met them):

1. a sensor's contact is left out, and a contact slower than `impact_min_mps` is counted and dropped;
2. a pair that made an event less than `impact_repeat_s` ago is counted and dropped;
3. the two kinds come from the host's `BodySurfaces`, the row from the table.

**A resting stack is silent** twice over: a lasting contact is not a new one, and one that flickers
meets at a step of gravity's speed, 0.16 m/s at 60 Hz, which the threshold is there to be above.
Then the tick's footsteps, by walker and then foot, whatever order they were handed in.

A world that did not step this tick is not read again.

## A footfall

A clip's [marks](anim.md#marks) name the joint that comes down and when. `marks_passed` says which
a playhead passed between two ticks, on its unwrapped time: the interval is closed at its start and
open at its end, so each is passed once however the ticks fall, and a seek is one cycle's steps and
not a hundred. Whoever moves the walker then asks what is under the joint and calls
`ContactSystem::add_step` with the place, the speed and the two kinds, the ground's and the shoe's.
One foot of one walker makes no second event inside `step_repeat_s`, which is what keeps two blended
clips that both mark a foot from sounding twice.

**The author states an imported clip's marks**: glTF has no standard field for a moment on an
animation, so the importer reads none. `ClipFootfalls` is the record (the clip's name, then times and
joints by name) and `mark_clip` puts it on the clip. The procedural gait marks its own.

## From the event to a sound

There is one path: the bus. `ContactSounds` is a subscriber that starts the row's sound at the event's
place through a `SoundPort`, two calls a host binds to its stage
([world_sound](world_sound.md): `clip` by name and `play` at a place with a gain). A game that wants
its own answer subscribes to the same type, beside it or in place of it. A sound the scene's `sound`
block does not declare is named once at `bind` and counted after.

**What is still owed** (roadmap S191): no host joins the parts yet. `engine-view` runs neither the bus
nor `systems/bodies`, a game module cannot subscribe to the bus, and its ground sample names no
surface.

## Off

A document with no table, or one with no rows, installs nothing: `install` answers false, no system
is in the schedule, no type is on the bus and nothing is allocated. The physics still notes the
approach speed of each new contact. `ENGINE_WITH_CONTACTS=OFF` takes the module out, and it leaves
with the physics or the events.

## LOD policy

None by tier. The threshold and the repeat times are the budget, and they are the document's; an
event nobody is near still costs its 64 bytes, and the mixer decides what is heard.

## Determinism

**Hashed** ([ADR-0010](../adr/0010-deterministic-sim-and-lod-contract.md)). The events are a function of the physics
world's contacts, the steps handed in and the table. The payload is 64 bytes with no padding, so the
bus's delivery hash covers all of it. The gain is computed when a sound starts, after the hash, and
nothing reads it back.

## Invariants

- `find(source, a, b, s)` equals `find(source, b, a, s)`.
- A pair makes at most one event in its repeat time.
- No table, no event, no allocation, no change to a schedule's or a delivery's hash.
- The order of `add_step` calls inside a tick does not show.

## Public API

`domain/contacts/table.h`: `CompiledTable` (`compile`, `surface`, `find`, `row`, `sound`), `read_table`,
`hardness_rank`, `softer_of`. `surfaces.h`: `layer_kinds`, `GroundSurfaces`, `GroundSurface`.
`footfall.h`: `marks_passed`, `mark_clip`. `contacts.h`: `ContactSystem`, `Footstep`,
`BodySurfaces`, `ContactStats`, `SoundPort`, `ContactSounds`.

**Depends on.** `physics` and `events` (capabilities, declared), `sim`, `doc`, `scene_gen` for the
mask seam, `anim` for the marks. Not the ECS, and not audio: the port is two function pointers.

## Testing

`tools/dev.ps1 test -Filter contacts`. No case needs a device. `table_tests.cpp`: symmetry over every
pair, the bands, the fallback's order, each refusal by field, the record in a document.
`surfaces_tests.cpp`: the heaviest kind, ties, the base, a place outside the level, one read a tile.
`footfall_tests.cpp`: every mark once over tick lengths that do and do not divide the cycle, the
author's record.
`contacts_tests.cpp`: a dropped crate's band by its height, a resting stack, the repeat time of a foot
and of a bouncing crate, a sensor fallen through, a walk over sand, stone and boards, a replay byte
for byte, the empty table, the sound port. The generated gait's two marks are held in `animation`'s
`gait_tests.cpp`, on a rig made there.

## Not yet

- The particle burst (R474) and the projected mark (R467).
- A body's surface on its own record: `BodySurfaces` is a function the host writes (S191).
- Marks read from an imported file (S182).
- Rolling and scraping, which are lasting contacts and another sound.
- A row by mass, and a level that grows inside a band.

## Capability contract (ADR-0027)

One module in `domain/`, `OPTIONAL` (`ENGINE_WITH_CONTACTS`), requiring `physics` and `events`.
Registration points: schema types in `schemas/contacts.schema`; one system in the scheduler's table
through `install`; one subscriber on the bus. LOD policy, determinism stance and tests as above; the
size table pins the event, the compiled row and the footstep. No bench: a tick with no new contact
reads one list.
