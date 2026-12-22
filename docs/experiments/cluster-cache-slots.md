# The cluster structure cache's slots by size (R268)

Roadmap R268 (2026-12-16; R264's proposal, the Toronto proof of concept's gap G-T71). The resident cluster structure cache ([renderer](../subsystems/renderer.md#the-resident-cluster-structure-cache)) gives every slot the driver's most for one cluster of the set's limits, and a city's frame asked more of it than it held: 65,478 misses a frame against 60,074 slots (506 MiB at 8,832 bytes, the RTX 5090's sixty-fourth with micromaps), about 30,400 slots at a 12 GB card's 256 MiB floor ([the city's measurement](reflection-reach.md#a-city-of-real-facades)). This page is the arithmetic first, from sizes the engine already measured, then the one form built and how it is flown.

## Slots a MiB, by arithmetic

**The sizes.** T129 asked the driver what one cluster reserves at each most of triangles a set allows ([memory accounting](memory-commit-accounting.md#the-traced-chains-storage); RTX 5090, driver of 2026-11): linear in the triangles, not the vertices.

| a slot's most (triangles) | 124 | 96 | 64 | 48 | 32 |
|---|---:|---:|---:|---:|---:|
| bytes, plain | 6,144 | 4,736 | 3,328 | 2,560 | 1,792 |
| bytes, with micromaps (the owner's setting) | 8,832 | 6,912 | 4,736 | 3,712 | 2,560 |
| slots a MiB, with micromaps | 118.7 | 151.7 | 221.4 | 282.5 | 409.6 |

A structure built and then packed to its real size (`create_packed_cluster_set`) holds about 1.6 KB a cluster (R143's 1,598 bytes on the forest's static forms: about 656 a MiB), but a packed structure has no fixed address to be evicted from and built into again, so it is the static forms' answer and not a cache's.

**Two classes.** With a share *s* of the served clusters at most *T* triangles and the rest at the set's most, and each class's slots in proportion to its clusters, a slot costs on average `s · b(T) + (1 − s) · b(124)` bytes. With micromaps:

| *T* | *s* = 0.5 | 0.75 | 0.9 |
|---|---:|---:|---:|
| 32 | 5,696 (1.55×) | 4,128 (2.14×) | 3,187 (2.77×) |
| 48 | 6,272 (1.41×) | 4,992 (1.77×) | 4,224 (2.09×) |
| 64 | 6,784 (1.30×) | 5,760 (1.53×) | 5,146 (1.72×) |

(the times are slots a MiB over one size's 118.7). **What Toronto's frame needs**: 65,478 / 60,074 = **1.09×** on the RTX 5090, which any of these reaches; on a 12 GB card's 256 MiB, 65,478 / 30,393 = **2.15×**, which needs *s* ≥ 0.755 at 32 triangles or *s* ≥ 0.924 at 48. **Growing the cache** instead buys no slot a MiB: Toronto's frame at one size is 65,478 × 8,832 = 552 MiB, a twenty-second of a 12 GB card beside the chain's sixteenth.

**What decides it is the population, which no page has yet.** The city of unique facades (59 buildings, 680,902 triangles in 33,884 clusters over its DAG: about 20 a cluster on average) suggests most are small, and a forest's leaf cards hold 28 to 41 (R143); but an average is not a share. So the load now says it: "cluster structure cache by size" counts **the served clusters** by bins of 32, 48, 64, 96 and more, and gives the driver's bytes a slot at each bound beside the set's most (`bytes_32` … `bytes_most`). The share *s* and the table above then say what a class buys on any scene, from its log.

**The rule that reads the table**: a scene whose frames overflow the cache (`cache_overflow` over 0 in its walk) and whose served clusters at 48 or fewer triangles are at least half takes the small class at 48; at 32 where three quarters are at 32 or fewer. Otherwise the class buys under 1.4× and the cache's ceiling is the question. The default stays one class until the flights below have read it.

## The form built: two slot classes (behind `renderer.rt.cache_small_triangles`, 0)

`renderer.rt.cache_small_triangles` names a bound under the set's most (32, 48, 64 or 96); 0, the default, is the cache as it was. With one, a served cluster of at most that many triangles is the **small class's**: its slots are the driver's most for a set of that bound, in a second region of the same slot buffer, and its misses are built by a second explicit build under that class's limits. Everything per slot (owners, stamps, the free list, the misses' records and destinations), the scratch and the args are the same buffers, the small class's past the first's; the misses' list and the pending references' keys are two lists of the references' length. The keys and the references stay one table: a key's class is its cluster's own triangle count, so a key is always in one class. The two classes share the ceiling in proportion to their need (`rt_cache_class_plan`, `rt_capacity.h`). The passes are the cache's own, recorded once a block: both scans, both evictions, then both assigns, so the first block's assign places every class's misses past the slots in the frame's own set — every class's drawn misses before any class's casters, R264's order across the classes — and writes the frame's totals; the small block's references pass follows the first's.

**What it does not do**: a small miss never takes a free large slot, nor a large miss a small one; each class evicts its own least recently drawn. That is a cost where the frame's population differs from the scene's (a class full while the other has room), and it is counted by the classes' overflow, which the flight reads.

## The cache grown from use

R268's second stage (2026-12-22, written as text and not yet built or flown): the cache may grow from the frames' own overflow, under a cap that is off by default ([the rule](../subsystems/renderer.md#the-cache-grown-from-use)).

**The flight it stands on.** The Toronto proof of concept's street, 3840 × 2160, primaries and shadows traced with the bounce, RTX 5090 (32,404 MiB), two flights an arm, daytime on a shared machine: upper bounds, not costs. The median and the 95th percentile a frame:

| arm | frame ms | `clas` ms | slots | the frame's own builds |
|---|---:|---:|---:|---:|
| the default, 506 MiB | 15.90 / 20.07, 16.11 / 20.06 | 2.33 / 4.25, 2.31 / 4.18 | 60,074 | 98,558 / 172,430 |
| `renderer.rt.cache_mib=2048` | 13.21 / 15.67, 13.30 / 15.62 | 0.07 / 0.08 | 243,148 | 1,795 / 2,125 |
| `cache_small_triangles=48`, 506 MiB | 14.51 / 18.33, 14.48 / 18.44 | 1.06 / 2.66, 1.05 / 2.67 | 20,741 + 93,585 | 48,923 / 118,179 |

The larger cache overflowed nothing. The card's memory in use fell with it, 8,635 to 7,377 MiB, because the frame's own set shrank by more than the slots grew. **That is one street on one card**, and says nothing of a scene whose own set is not at its limit.

The load served 1,033,056 clusters: 449,388 of at most 32 triangles, 396,249 to 48, 148,371 to 64, 35,458 to 96 and 3,590 more.

**What a cap holds, by arithmetic** from 8,832 bytes a slot, one class. The street's distinct structures a frame are about 156,800 at the median and 230,400 at the 95th percentile (the default's slots, and what its own builds had over the large cache's: two arms' figures joined, so an estimate).

| MiB | slots | what it is |
|---:|---:|---|
| 256 | 30,393 | the load's ceiling on 8, 12 and 16 GB |
| 506 | 60,074 | the load's on the 32 GB card |
| 512 | 60,787 | the most a cap allows on 8 GB (a sixteenth) |
| 768 | 91,180 | the most on 12 GB |
| 1,024 | 121,574 | the most on 16 GB |
| 1,359 | 161,346 | about the street's median |
| 1,536 | 182,361 | the most on 24 GB (its load's ceiling is 384 MiB, 45,590 slots) |
| 2,025 | 240,417 | the most on the 32 GB card, and past the street's 95th percentile |

So on 12 GB a grown cache leaves about 65,700 of the median frame's structures to the frame's own set, whose budget there (768 MiB, and 1,104 with micromaps) holds about 126,800 at the flight's 9,130 bytes a cluster; the 95th percentile's 139,200 are past it still. On 8 GB the 96,000 left at the median are past its 84,500 too. **On those cards growth alone does not hold this street**, and the small class is the other lever: at 48 triangles 512 MiB is about 115,700 slots by the load's shares, 768 MiB about 173,500. No smaller card was flown.

**The sixteenth is a choice**, not a consequence: `k_rt_cache_grow_device_share` holds the cap so that a number chosen on a large card is not carried whole to a small one. The load's own ceiling is a sixty-fourth, and that share would allow no growth at all. A sixteenth is what the chain's budget takes before its micromaps; the cap takes nothing from that budget, so with micromaps (8,832 bytes over 6,144) the two together may reach about 15 % of the device. A smaller share would hold less of a street on every card.

**What a growth holds at its worst.** Both caches stand from the worker's allocation until the frames in flight that read the old one are done. The largest that pair can be is the last step before the cap, by arithmetic:

| device | load's ceiling | most the cap allows | both caches at the last step, MiB |
|---|---:|---:|---:|
| 8 GB | 256 | 512 | 896 |
| 12 GB | 256 | 768 | 1,408 |
| 16 GB | 256 | 1,024 | 1,920 |
| 24 GB | 384 | 1,536 | 2,944 |
| 32 GB (32,404 MiB) | 506 | 2,025 | 3,939 |

The frame's own set stays at its grown size beside them until its own shrink window ends, so a growth raises the peak before it can lower anything. A device whose budget has no room for the pair refuses it.

**Why the rule is shaped so.**

- *The overflow, not the load's need.* A forest's scene needs forty-one times its slots and overflows none; a city's street overflows on most frames. Only the second gains by more slots.
- *The slots and the overflow together.* On a frame that overflows, every slot holds a key that frame drew, so the sum is what it asked for. With two classes one may have had room, and the sum is then over what was asked.
- *The second largest frame.* One frame's spike, a cut inside a run, would otherwise size the cache for what no other frame asks.
- *A count that leaks rather than restarts.* A street that overflows on two frames in three is answered after about three times the frames; one that overflows on every other frame never is, because its middle frame has room.
- *Nothing copied.* A resident structure's address is in its slot, and a copy would be a build's worth of memory traffic, with every address rewritten, for what one frame builds again.
- *Never smaller.* Giving slots back would build again, on the walk back, what the walk out paid for. The price is the memory a scene keeps after the place that needed it.

**The frame that takes the new cache.** It misses everything it draws. Every slot a frame does not draw is free or can be evicted, so what it leaves to its own set is the structures it draws less the slots of their class, whatever was resident; neither class loses a slot, so the empty larger cache leaves its own set no more than the full smaller one would have. A hole there is one the smaller cache would have made too, and is counted the same way. What the frame pays is time: at most the slots held before, built once more. At the default arm's 2.33 ms of `clas` for 98,558 builds that is about 1.4 ms over a cache of 60,074 slots, in proportion over a larger one: arithmetic from a loaded machine's figures, not a measurement. Keeping the old cache readable until the new one fills would save that one frame's builds and no hole, for both memories over many frames and a second table looked up for every key.

**What a sweep of caps must settle**, none of it assumed by the rule: the MiB at which the street's overflow reaches zero at the median and at the 95th percentile; whether the frame's time falls with the slots or only once the overflow is gone, which says whether 128 MiB is a useful step; the same with the small class; and whether one class is full while the other has room, which would say the shares should follow the frames and not the load's population (the load's is all the rule uses, since the two classes' overflow is counted as one).

**The flights that decide**: on the street, `renderer.rt.cache_grow_mib` at the cap against `renderer.rt.cache_mib` fixed at the MiB it grew to, and against the default, each arm's growths, refusals and last ceiling read from its summary (`rt.cache_grows`, `rt.cache_grows_refused`, `rt.cache_ceiling_mib`); and a forest walk with the same cap, which must log no growth, since nothing there overflows.

## How it is flown

On the city of unique facades, written out by `reflect city: the city written out for a flight` with `ENGINE_REFLECT_CITY_KEEP`, the walk's limits at Toronto's ratio (the cache's slots at 0.917 of the first frame's misses) and at a 12 GB card's (`renderer.rt.cache_mib=256`), each with `renderer.rt.cache_small_triangles` at 0, 32 and 48: the load's two lines, then per flight `cache_overflow` and `cache_unbuilt` over the walk, the frame's `clas`, `clas cache` and `rt` medians and p99, the cache's bytes and the process's device memory. Text the build writes: the population by bin, the table filled, and which bound the rule picks.
