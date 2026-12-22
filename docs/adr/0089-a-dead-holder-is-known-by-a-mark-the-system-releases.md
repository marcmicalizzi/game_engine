# ADR-0089: A device hold keeps a mark the system releases, and a dead holder's lock is broken at once

- **Status:** Proposed
- **Date:** 2026-12-21
- **Plan references:** docs/plan/11-performance-principles.md (a measurement needs the GPU to itself); extends [ADR-0049](0049-tests-take-the-gpu-lock-per-device.md) and [ADR-0062](0062-the-machine-locks-have-a-line.md); roadmap T387
- **Docs touched:** `docs/subsystems/gpu_lock.md` ("A holder that ends gives the card back"), `docs/roadmap.md` (T387)

## Context

A process that ended holding the GPU lock without running its release left the card idle for what remained of its 120 s lease. In the merge gate of 2026-12-21 that happened fifteen times, about 1,800 s, with a line of tests waiting each time.

ADR-0062 says in its decision 2 that the lock file and every rule about it are unchanged, and in its decision 4 that a dead holder is detected as before, one lease after its last refresh.

The lease cannot be made shorter without making a stalled but living holder (a debugger, a loaded machine) more likely to be broken. A waiter needs to know that a holder's process is gone and must never be wrong about it: a false "dead" puts two programs on the card and spoils a measurement silently.

The alternatives:

- **Looking up the process id** the lock carries. An id comes back as another process, and it means nothing across a container's border.
- **A heartbeat faster than the lease.** It is a shorter lease under another name.
- **A file the holder keeps open**, which the operating system lets go of when the process ends, however it ends.

## Decision

1. **A device hold that writes the lock first makes an empty file, its mark, in `<lock>.alive`, keeps it open, and names it in the lock's body** in three fields after the protocol's six (`alive`, `alive_kind`, `alive_id`). Readers that look fields up by name are unaffected.
2. **What holds the mark is something the system itself releases at the process's end**: on Windows an open handle whose sharing mode refuses writers, on Linux a shared `flock`.
3. **The head of the line may break a lock whose mark is at its name, is held by nobody, and is the file the holder named** (volume and file index; boot id, device and inode), on the same host and of this platform's kind, by the same verified move an expired lock is broken by. Any other observation is "unknown", and unknown waits out the lease. A person's lock is never broken.
4. **A mark's handle is closed only after its name was removed while the handle was open, or by the system.** A release removes the mark before the lock. Against a close by a bug elsewhere in the process, the Windows handle is protected from close, and on both systems the holder asks at each refresh whether the mark is still held; if it is not, the lock is written without the three fields and its lease decides.
5. **The processes a holder starts inherit its mark**, so a dead parent with a living child is not "ended". A child that uses the card on its parent's hold also opens the parent's mark itself.
6. **Before naming a mark the holder asks the waiter's question of itself and must be refused**; otherwise it names none.
7. **It is off unless a process asks for it** (`ENGINE_GPU_LOCK_ALIVE=1`, inherited by its children). Off is the lock as ADR-0049 and ADR-0062 left it: the same files and the same waits. The switch is about the mark and the judgement; a holder that deletes its own lock before it ends judges nobody and does so either way (T397, 2026-12-22, while this record was proposed). Turning the default is a later change, after one suite's hold log has been read on a quiet machine.
8. For locks that name a mark this supersedes ADR-0062's decision 4, on how a dead holder is detected, and the part of its decision 2 that says no rule about the lock file changes. Everything else in ADR-0049 and ADR-0062 stands, the lease included, which still ends every case the mark does not cover.

## Consequences

- With marks asked for, a killed test gives the card back within one look of the line's head, 250 ms, in place of up to 120 s.
- Old and new binaries stay exclusive in all four pairings of holder and waiter, and none waits longer than a lease.
- One more file is made and removed for each hold, in a directory of its own.
- The PowerShell half and the bench harness's lease do not judge, so one of them at the head of the line still waits a dead holder out.
- A child started without its parent's handles can lose the lease's cover early in three narrow cases, listed on the module's page.
- GPU-LOCK.md, the protocol's page outside the repository, owes a sentence to its rule 3 before the default is turned; it is the owner's to place.

## Revisit when

- A suite's log shows a "holder whose process has ended" line for a process that was alive: the mechanism is wrong and goes off.
- A gate's log shows a lease sat out behind a PowerShell or bench waiter: those two learn the judgement.
- The default is to be turned.
