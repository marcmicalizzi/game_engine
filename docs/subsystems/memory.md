# memory (core)

**Purpose.** The allocation front door and accounting for the whole engine (ADR-0019). Every heap allocation in engine code goes through `mem::allocate` / `mem::deallocate`, directly or through an allocator policy, so footprint is measurable: a global allocation counter, total bytes live and peak, and per-tag bytes live and peak in development builds. Also provides `Arena`, a bump allocator for scratch and per-frame memory.

**Owned data.** The tag registry (fixed budget of `k_max_tags = 256` names), global and per-tag statistics (the counts a slot per thread, [below](#what-an-allocation-writes-and-where)), and, when `ENGINE_MEMORY_TRACKING` is on, a sharded pointer-to-tag table so a free is credited to the tag that allocated, wherever it happens.

**Invariants.**
- `allocate` never returns null (it aborts); `try_allocate` may. `deallocate(nullptr, ...)` is a no-op. Zero-byte requests are rounded up to one byte in both directions.
- With tracking on, every pointer passed to `deallocate` was returned by `allocate` and the byte count matches (both asserted in debug).
- `total_stats().bytes_current` returns to its previous value after every allocation is freed (tested single- and multi-threaded).
- `Arena::reset()` reaches steady state: after the first pass no further heap allocations occur.
- `allocations_on_thread()` counts the calling thread's allocations and no other thread's, in every build and under any tag (tested). It is the frame-loop metric's counter ([renderer](renderer.md#what-a-frame-waits-for)): a frame's work is snapshotted on the frame's thread, so a job worker building tiles beside it does not count, and a shipping build with tracking compiled out counts the same as a development one. The global `allocation_counter()` sees every thread and so cannot say whether the frame loop allocated.

**Public API.**
- `core/memory/memory.h`: `TagId`, `register_tag`, `tag_name`, `current_tag`, `TagScope`, `Stats`, `stats(tag)`, `total_stats()`, `tracking_enabled()`, `allocation_counter()`, `allocations_on_thread()`, `allocate`, `try_allocate`, `deallocate`.
- `core/memory/allocator.h`: `AllocatorPolicy` concept, `DefaultAlloc` (empty; the global tagged heap).
- `core/memory/arena.h`: `Arena` (allocate, create, create_array, mark/rewind, reset, release, statistics), `ArenaAlloc` policy (one pointer).
- `core/memory/large_allocations.h`: `set_large_allocation_log`, `large_allocation_log`, `large_allocations`, `large_allocations_dropped`, `LargeAllocation` ([below](#who-sized-the-largest-blocks)).

**Tagging model.** Tags follow the code path, not the object: `mem::TagScope scope(tag)` on the current thread attributes every allocation made inside it. Containers therefore store no tag. Tags are registered once per module at startup; names are copied and truncated to 47 characters.

**Debug allocation sites** (2026-10-26, W73). `begin_allocation_capture(sites, capacity)` records
16 return addresses per distinct stack into caller-owned `AllocationSite` storage on the current
thread, accumulating its count and requested bytes. It allocates no engine storage. Captures do
not nest; `pause_allocation_capture` returns the previous pause state, and
`end_allocation_capture` stops capture and returns the count whose sites exceeded the supplied
capacity. `print_allocation_capture` writes the sites to stderr (on Windows with the executable's
load base, on Linux also with module-relative offsets). Use the matching executable and debug
symbols to resolve them. These APIs and capture work exist only under `ENGINE_DEBUG`; the
allocation counter remains identical in all builds. The frame-loop flight captures 64 distinct
sites per submission, pauses over its bookkeeping, and prints allocating recorded frames, so a
failed zero-allocation test carries attribution rather than only a total.

## Who sized the largest blocks

**The large-allocation log** (`core/memory/large_allocations.h`; roadmap T129): while it is on, every allocation through `mem::allocate` of `k_large_allocation_bytes` (16 MiB, or the floor a host set) or more that is still live is kept in a static table of `k_large_allocation_slots` (16,384) entries with its address, size, tag and twelve return addresses of its call stack (`CaptureStackBackTrace`, `backtrace`), in **every build**, release included, because the question it answers — which line of source sized the block the address-space walk found ([platform](platform.md#where-the-commit-is)) — is asked of the binaries a person runs. A free removes its entry; a full table counts what it could not keep (`large_allocations_dropped`). `set_large_allocation_log(true)` allocates nothing; allocations made before it are not in the table, so a host turns it on before its load (engine-view's [`--memory-report`](apps.md#--memory-report-where-the-commit-is)), and `large_allocations(out, capacity)` copies the live entries out.

**Off — the default — an allocation of 1 MiB or more pays one relaxed atomic load, and a smaller one nothing beyond the size compare**; on, a logged one takes a spin lock and a stack capture, which is nothing beside committing a megabyte. Why a separate header: `memory.h` is included by every translation unit of the tree, and the log is read by one host.

**The floor a host may lower** (`set_large_allocation_floor`, W51-2, 2026-11-18): 16 MiB names the merged geometry's arrays and little else, and on the forest's staging the engine heap's live bytes beyond those arrays were 11 GB that no 16 MiB block named (a tile's tables, a generator's arrays, the world's records: many blocks of 1 to 16 MiB). A host that wants the heap by owner lowers the floor before it turns the log on (engine-view's `--memory-report-floor-mib`); it is clamped to `k_large_allocation_min_bytes` (1 MiB), under which the table would be the heap and every allocation would pay the log's compare, and setting it empties the table, because a block kept under one floor and freed under another would otherwise stay in it. The table is 16,384 entries (2 MiB of static storage, never allocated), and a free at or above the floor scans it under the lock, which only a run that asked for the report pays.

**Sampling under the floor** (`set_allocation_sampling`, W51-2). A 1 MiB floor was not enough: on the staging at 4K the engine heap held 11.4 GB live after a minute standing and blocks of 1 MiB or more named 1.9 GB of it, so 9.5 GB was in smaller blocks. With an interval set, each thread counts the bytes it allocates under the floor down from a gap drawn uniformly in [interval/2, 3·interval/2) (xorshift, seeded per thread), and the allocation that crosses zero is kept in the same table with its stack and a `weight` of the interval, so the weights by call stack estimate the live heap by owner at every block size — the method tcmalloc's and jemalloc's heap profilers use, with a countdown in place of their exponential draw. A free under the floor tests one bit of a static 2 MiB filter keyed by the address and scans the table only when the bit is set; two live samples sharing a bit (16,384 entries over 2^24 bits) can leave one in the table, a rare overcount the report's totals bound. Off — the default — an allocation under the floor pays one relaxed load and a free the same. engine-view's `--memory-report-floor-mib <n>` sets both the floor and the interval to `n` MiB.

**Tested** (`tests/memory_tests.cpp`): a 32 MiB block made while the log is off is not in it; one made while it is on is, with its address, size, tag and a stack; a block under the threshold is not; a freed block leaves; turning the log off empties it; with the floor lowered, a 3 MiB block is kept and leaves when freed, a floor under 1 MiB reads back as 1 MiB, and a block under 1 MiB is never kept; sampled at a 1 MiB gap, 64 MiB of 4 KiB blocks is kept as 40 to 130 entries of weight 1 MiB, and all of them leave when the blocks are freed.

## What an allocation writes, and where

Every `allocate` and `deallocate` writes the allocator's own bookkeeping besides the backend heap's, in every build, and in a build with tracking (`msvc-debug`, and `msvc-release`, which is `RelWithDebInfo`: the build engine-view and the owner's flights run) a tag's totals and a tracking shard as well. On one thread that is a handful of uncontended atomics; on N threads allocating at once each shared word is a cache line every one of them takes in turn. The frame allocates nothing in a steady state, so this is paid at a load, by a content build and on the tile workers, not by the frame (roadmap T254, from the outside review of 2026-11-29).

**Before T254** an allocation made three locked adds and a peak read on the totals (`bytes_current`, `allocation_count`, the global allocation counter, `bytes_peak`), whose words are one 32-byte object beside the counter; with tracking, the same on its tag's 32-byte totals (two tags to a line, and nearly every allocation is under the untagged one), and a tracking shard's lock taken by a bare exchange loop with no pause, two 32-byte shards to a line. A free made two locked adds on the totals, two on its tag's, and the shard's lock.

**Since T254** (2026-12-11; kept on the bench's reading, below):
- *The counts are the threads' own.* The allocation and free counts, the global allocation counter among them, live in a **slot per thread**: 256 static slots of one cache line, a thread claiming a free one at its first allocation or free and giving it back when it ends. Its owner bumps a count with a relaxed load and store, as the job system's workers bump theirs, so an allocation makes no locked add for its counts; `allocation_counter()` and `total_stats()` sum the slots claimed so far. A slot keeps its counts when it is given back and the next owner adds on (the hand-over is the `owned` flag's release and acquire, so the new owner's first load sees the last one's final count), so every slot only grows, the sum is every allocation and free the process has made, and two reads by one thread never go backwards. A thread that finds every slot taken, or allocates after its slot was given back (in another thread-local's destructor), counts in one shared slot with locked adds, which is what every thread paid before. The sum costs a read of each slot ever claimed, which no frame makes: the counter is read around a test, a bench or a protocol call.
- *The bytes stay one shared word.* `bytes_current` and `bytes_peak` are the one pair every thread writes, on a line of their own: the peak is the live total at the moment it is passed, which a sum of per-thread deltas read later cannot give. So an allocation still makes one locked add and a peak read there, and a free one locked add.
- *One line a tag and one a shard.* With tracking, each tag's totals and each tracking shard are a cache line of their own, so allocations under two tags, or in two shards, no longer invalidate each other's line, and a shard's lock is a test-and-test-and-set with the spin hint (the PAUSE instruction, written in the module because `platform` depends on it): a waiter reads the flag and tries the exchange only once it reads free. The untagged tag's line is still shared by every untagged allocation. The static cost is 16 KiB of count slots, 16 KiB of tag totals (8 before) and 4 KiB of shards (2 before).
- *Held by* `memory_tests.cpp`: counts made on 64 threads started and joined in turn (each taking the slot the last gave back) stay in the totals exactly; 300 threads alive at once, more than the slots, still sum exactly; and the counter read while threads come and go never goes back.

**The bench** (`bench/memory_bench.cpp`, `tools/dev.ps1 bench -Preset msvc-release -Filter "memory*"`): N threads, the bench's own and N − 1 helpers, each allocate and free 4,096 blocks of 16 to 768 bytes a round, 64 live at a time; a round ends when the slowest has finished. `memory.churn.shared_tag/<N>` runs every thread untagged, `memory.churn.own_tag/<N>` each under a tag of its own; N is 1, 2, 4, 8 and 16, and a row above the machine's performance cores is oversubscribed and not read. The backend heap is the same on both sides of a pair, so a pair of builds reads what the bookkeeping costs and how it grows with N; one build's rows alone read the backend as much as the counters.

**What the pair read** (2026-12-11, batch 92's night; `msvc-release`, an i9-10980XE with 18 performance cores and 36 logical, so every row is read). The before side is `memory.cpp` as it was before T254 and the after side T254's, everything else one tree, built a side at a time and run A B B A, each run `--wait-quiet`. Medians of a round in microseconds, with the share of the CPU other processes used at the run's worst:

| row | before #1 | after #2 | after #3 | before #4 | after against before |
|---|---|---|---|---|---|
| `memory.churn.shared_tag/1` | 771 (23 %) | 731 (19 %) | 724 (12 %) | 748 (9 %) | −4 % |
| `memory.churn.shared_tag/2` | 2,564 | 2,121 | 2,187 | 2,502 | −15 % |
| `memory.churn.shared_tag/4` | 4,833 | 3,724 | 3,588 | 4,814 | **−24 %** |
| `memory.churn.shared_tag/8` | 9,378 | 6,151 | 6,155 | 9,210 | **−34 %** |
| `memory.churn.shared_tag/16` | 18,021 | 11,719 | 11,841 | 17,866 | **−34 %** |
| `memory.churn.own_tag/4` | 4,118 | 2,801 | 4,388 | 4,172 | −14 % |
| `memory.churn.own_tag/8` | 7,095 | 4,806 | 5,767 | 7,032 | −25 % |
| `memory.churn.own_tag/16` | 12,867 | 8,902 | 8,955 | 13,022 | −31 % |

A round at four threads is 16,384 allocate-and-free pairs, so `shared_tag/4` is 294 ns a pair before and 223 after, the backend heap included. Runs 1, 3 and 4 started on a machine the harness called quiet (after waits of 247 s, 11 s and none); run 2 did not (another agent held the GPU lock, others 18.7 %); runs 1 to 3 carry the harness's upper-bound warning (others at worst 23, 19 and 12 %) and run 4 none; free memory was 30 to 33 GB throughout. **The reading is made on `shared_tag` at four threads and more, the engine's usual case:** each after run is below both before runs there by a quarter to a third, where a side's two runs differ by at most 4 %, so the counters are kept. A first pair an hour earlier on a busy machine (others 7 to 72 %, the GPU lock held through three runs) read the same: `shared_tag/4` 4,758 and 4,828 before against 3,596 and 3,680 after, `/8` 9,080 and 9,344 against 6,169 and 6,144, `/16` 18,498 and 18,259 against 11,679 and 12,717. `own_tag` is reported beside it and decides nothing (its after #3 at four threads is not below the before runs). What remains shared on both sides is two contended lines a call: the live-bytes word and, with tracking, the untagged tag's totals.

**Depends on.** `base`, `hash` (for the tracker's pointer hashing).

**Testing.** `tools/dev.ps1 test -Filter memory`. Per-tag tests skip themselves when tracking is compiled out (Release builds). `engine_memory_bench` is smoke-run under CTest as `bench.memory` ([above](#what-an-allocation-writes-and-where)).

**Performance notes.** Backend is the platform aligned heap (`_aligned_malloc` / `aligned_alloc`); mimalloc is the planned replacement behind the same interface. Tracking costs one sharded spinlock acquisition and a hash-table update per allocation and per free; it is off in shipping builds. What every allocation writes besides, and on which lines, is [above](#what-an-allocation-writes-and-where). The arena's fast path is an aligned pointer bump with one branch. Chunks default to 64 KB; requests larger than a chunk get a dedicated chunk.
