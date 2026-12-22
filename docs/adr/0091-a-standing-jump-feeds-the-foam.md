# ADR-0091: A standing jump feeds the foam

- **Status:** Proposed
- **Date:** 2026-12-22
- **Plan references:** docs/plan/05-simulation.md §5.15 (water surfaces). Would supersede [ADR-0080](0080-water-carries-a-state.md)'s ninth decision **in part**, and only once accepted; until then ADR-0080 stands as written and is what the engine does unasked.
- **Docs touched:** `docs/subsystems/water_state.md` ("A front, and the foam it makes", "The cases", "Not yet built"), `docs/subsystems/water_live.md` ("Carried quantities"), `docs/experiments/water-state-grounding.md` ("The foam's numbers"), `docs/experiments/live-water-chain.md` (W193), `docs/roadmap.md` (W193, T391)

## Context

ADR-0080's sixth decision makes foam a consequence: a carried scalar fed by the energy lost at a bore or a jump. Its ninth says which faces feed it: the jump the scheme itself resolves, **gated by the surface-rise criterion** (Kennedy's), so that a steep but unbroken wave makes no foam.

The criterion reads how fast the surface rises in time. It was made for waves, where water that breaks is water whose surface rises quickly under it. **A hydraulic jump that stands still, below a weir, at the foot of a chute, in a riffle, raises its surface nowhere**: the water runs through it, loses its energy there for as long as the stream runs, and the depth at every place is constant. Its rate of rise is zero and the gate keeps it dark. As written, the ninth decision keeps dark the white water a stream is known by, which the sixth decision names as a source, and ADR-0080 does not discuss the case.

Roadmap W193 met this when it wrote the source. The alternatives:

- **The gate as decided, alone.** A bore is white and a standing jump is not.
- **The gate dropped**, a least rise across the face in its place. A standing jump is white, but a least rise between two cells is a slope times the cell: on cells wider than the water is deep a smooth unbroken wave passes it, which is the case the owner's gate was chosen to keep dark.
- **The gate kept, and a second term for the jump that stands.** This record.

## Decision

Proposed; nothing below holds until the owner accepts it.

1. **ADR-0080's gate stays, for waves that move**, with its published onset, 0.65 √(g h).
2. **A second term feeds the foam beside a jump that stands**: the two cells of a front's face across which the water passes from shooting to tranquil **over the ground**, u_a² ≥ g h_a on the shallow side and u_b² < g h_b on the deep one, whatever their surface does. The face is a front by the same test as before, and the speed that takes air in is asked of it as of any other. The term has no constant of its own.
3. **It is an option beside the foam** (`CarriedConfig::standing_fronts`; `LiveOptions::foam_standing` for a live domain), the same in the reference and on the card, off by default. Accepting this record settles that the term is wanted; whether it is then on by default is the owner's to say with it.

## Consequences

- With the term, a jump below a weir or in a riffle is white while the water runs. Without it such water is dark, and a case holds that, so the choice is visible in the tests and not only here.
- A bore running into still water does not shoot over the ground ahead of it, so the term adds nothing there; a wave's foam is the gate's alone. A bore running down a stream that already shoots may meet both, and is fed once.
- The scheme holds a standing jump in two or three faces, and only the one where the water passes from shooting to tranquil feeds, so the foam is made from a share of the jump's head loss and not all of it. That share is measured by a case and is **owed**: nothing of this has been compiled or run as this is written.
- **The gate itself is owed a reading, and it goes to the owner with this record.** A first-order step smears a bore over some cells, so its surface rises more slowly the wider the cell, while the onset stays. By an estimate and not a run, the dam break the cases use passes the gate on 0.1 m cells and may not on 0.25 m, the live scenes' size. A case measures the share of the bore's loss that passes on both. If moving bores prove dark on wide cells, that is a second reason to reopen the ninth decision, and this term does not mend it. No constant was tuned to hide it.
- Nothing changes for water that carries no foam.

## Revisit when

- The dam's reading on 0.1 m and 0.25 m cells is in: whether the gate does what the ninth decision meant on the live scenes' cells.
- The step is taken to second order (roadmap W199), which narrows a front and moves both terms' shares.
- The foam is drawn, and a stream's white is judged by eye against its jumps.
- A test on a whole front, across cells, is built: both terms are readings of single faces.
