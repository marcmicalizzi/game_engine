# tunables (foundation)

**Purpose.** The registry of named run-time parameters (ADR-0011; docs/plan/08-toolchain.md §8.7; 11 §11.8): every hardware-selected knob a kernel or system reads (batch size, prefetch distance, spin count, thread count, workgroup size, budget) is a tunable with a default, a range or choice list, and documentation. Kernels read once outside hot loops; config files, command lines, the bench harness, and later the engine protocol set values by name. It is Stage 2 of hardware characterization; the calibration runner (Stage 3) is built only when experiment E3 fires.

**Model.**
- `Int`, `Float`, `Bool`, `Enum<E>` and `String` are static objects defined at namespace scope and registered in their constructor; they unregister on destruction. Names are dotted lower case and unique (verified).
- **`String`** (2026-11-02, roadmap P55) is the one kind that is not a number, a flag or a choice: a line of text, for the name of a thing that is data and not a dimension — the clip a player's body plays walking (`view.player.walk_clip`) — where an `Enum` would need the list of its values at compile time. It is `Kind::String` (appended to the enumeration; `kind_name` says `string`), its `get()` **takes a lock and copies**, so it is read once at load and never in a loop, `max_length` (256 by default, `describe()` says it) bounds it, a newline is refused, text forms trim the spaces around the value as every text form does, and an empty string is a value. A command line's `name=value,name=value` splits at commas, so a value holding one is set from a JSON file or the protocol instead. It is not in the size table: its members are the standard library's (a debug MSVC string is larger than a release one). `engine.tunable(name)` in a script answers its text.
- `get()` (of the others) is one relaxed atomic load. `set()` validates (range, finite, known choice) and returns false without changing anything when the value is rejected; an accepted change bumps the tunable's `version()` and the registry `generation()`.
- **`named()`** (2026-12-25, roadmap R496) says whether a run gave the tunable a value: a command line's `apply_overrides` or a file's `load_json` took one for it, **its default included**. `version()` cannot say that, since naming the value a tunable already has changes nothing. A `set` by code or the protocol does not name it, a refused value does not, and `reset_all()` forgets it. For a setting something else may move in play where the run did not name it ([the accumulation](apps.md#the-accumulation-switched-by-a-game)). It lies in the padding before the version, so no size moved, and `describe()` does not print it.
- Text forms (`set_from_text`, `append_value`) serve command lines and tables; JSON forms (`set_from_json`, `value_json`, `describe()`) serve files and the protocol. `describe()` yields `{name, kind, value, default, doc, modified, version}` plus `min`/`max` or `choices`.
- Registry: `find`, `first`/`next` chain, `count`, `generation`; `apply_overrides("a.b=4, c=on")`; `load_json`/`save_json` (name → value objects, only modified values by default); `describe_all`; `load_file`/`save_file`.

**Invariants (tested).**
- A rejected set leaves the value and version untouched; setting the current value again bumps nothing.
- Overrides and JSON loads apply every valid entry and report every problem; they never stop at the first.
- `save_json()` then `load_json()` restores exactly the modified values; `save_json(false)` lists every tunable.
- Enum choices are dense from zero and the default is one of them (verified at construction).

**Rules for users.**
- Hardware-selected dimensions are tunables. Data-selected dimensions (formats, modes, feature flags, SIMD width via ISPC) are compile-time variants behind dispatch tables, never tunables (11 §11.4).
- Read a tunable once per job or per frame, into a local, and pass it down. Reading inside an inner loop is a review finding.
- Core-layer modules do not depend on this module; they take config structs (`JobSystemConfig`) that the application layer fills from tunables.

**On a command line** (roadmap F65, 2026-12-26). `--tunable <name=value,...>` is one flag with one reading, `foundation/tunables/override_flag.h`: `add_override_flag` joins a repeated flag's values in order, so a later value for a name wins as it does within one list, and `apply_override_flags` applies them once and, for a malformed entry, a name no tunable has or a value its tunable refuses, prints `<program>: --tunable: <the first problem>` and answers false, on which the program exits 2. It is here and not in an app because it is about the registry and nothing of any app's; until F65 only engine-view had the flag, written out in the app, and a second program would have been a second copy.

- **engine-view**, after its `--tunables <file.json>` and before anything reads a tunable ([apps](apps.md#--interactive-a-camera-somebody-flies)).
- **engine-editor**, before it opens the document, so its first load takes them ([apps](apps.md#engine-editor-the-engines-window-on-a-document)).
- **engine-content**, on any command and before it starts ([apps](apps.md#a-tunable-for-any-command)).
- A program knows the tunables linked into it and no others, so a name one accepts another may refuse; a name it has and this run never reads is accepted in silence.
- **engine-host** takes a file only, `--tunables <file.json>`, whose problems it logs as warnings and goes on; a client sets one by `tunables.set`. engine-mcp passes that file through with `--host-arg`.
- **A bench** takes `--set=<name=value,...>`, repeatable, with the same list and its own words.

**Public API.** `foundation/tunables/tunables.h`, `foundation/tunables/override_flag.h`.

**Depends on.** `base`, `containers`, `json`, `platform`.

**Testing.** `tools/dev.ps1 test -Filter tunables`.

**Performance notes.** Cold except for `get()`. Lookup by name is a linear scan over the registry chain under a spinlock; it happens on configuration paths only.
