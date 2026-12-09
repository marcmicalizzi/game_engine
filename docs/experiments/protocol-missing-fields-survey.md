# A params field left out: what every protocol method does today (T321's survey, 2026-12-08)

Roadmap [T321](../roadmap.md) asks for one rule: in a params type, a field with no `?` and no default must be present, and the reader refuses a call that leaves it out by the field's name. It was found reading [T319](../roadmap.md), which mended two such fields by hand (`camera.set` and `camera.teleport` moved the eye to the world's origin when `position` was left out). This page is the survey the rule is chosen from: **every** protocol method, every field of its params type that has no `?` and no default, and what the handler does today when a call leaves that field out, read from the handler with the file and the line. **It chooses no rule; that is the owner's.** Nothing was built or run for it: the list of methods comes from the source, and no schema, source or test was edited.

**The headline.** 95 methods are registered; 79 take params, of 71 distinct params types. 72 methods carry at least one field with no `?` and no default: **178 fields** (169 counted once per type). Left out, **94 are refused** by a later check, **48 are a meaning** the schema or the handler gives the zero (an empty filter, the edit layer, a generated id), **18 are `attribution`**, filled from the connection's identity, **10 are structs**, read as `{}`, **7 are acted on** as a zero nothing states, and **1 was not followed** to its end. One level down, a placement's `translation` is acted on as well, which is the case the roadmap row names. Of the 94 refusals, 51 are the shared `session` lookup.

## How the list was made

A method is registered by passing `method<P, R, &fn>("name", "doc")` or `method_no_params<R, &fn>("name", "doc")` (`domain/protocol/include/domain/protocol/rpc.h`, lines 261 to 277) to `Dispatcher::add`, sometimes wrapped in `read_only(...)` or `read_leaving_files(...)`. The count is the matches of

```
git grep -n -E '\b(method|method_no_params)<' -- '*.cpp'
```

whose template arguments close on `>("<name>"`: **95**, in fifteen files, every one inside a `Dispatcher::add` (no `MethodDesc{...}` is built by hand outside `rpc.h`). By the file that registers them: 62 built in (`domain/protocol/src`: `methods.cpp` 36, `policy_methods.cpp` 9, `ledger.cpp` 7, `history_methods.cpp` 6, `placement.cpp` 2, `describe.cpp` 1, `query.cpp` 1), 23 of engine-host (`render_methods.cpp` 8, `ops_methods.cpp` 9, `store_query.cpp` 1, `profile_methods.cpp` 3, `engine.ping` in its `main.cpp`, `audio.devices` in `domain/audio/src/protocol.cpp` under `ENGINE_HOST_AUDIO`), 7 of engine-editor (`editor.test_report` only with `--test-page`) and 3 of engine-view (`camera.*`). 16 take no params. The params type is the template's first argument; its fields were read from `schemas/protocol.schema`, and a field is counted when it has **no `?`, no default, and is not an array or a map**: the same test schemac's JSON Schema emitter uses for `required` (`tools/schemac/src/emit_json_schema.cpp`, lines 144 to 148), since an absent array and an empty one are one value in this language (`schemas/README.md`, "An optional array"). The arrays and maps left out by that test are 14 (method, field) pairs. Seven params types have no counted field (`ViewCameraSetParams`, `ViewCameraTeleportParams` since T319, `EditorLayoutParams`, `EditorPickFileParams`, `EditorSelectParams`, `LogTailParams`, `ProfileStartParams`).

## The classes

Each field is sorted once, by what its handler does when the call leaves it out:

- **R, refused.** A check later in the handler refuses the call; the table gives the code and the message's start. Nothing is written.
- **M, meant.** The field's comment in the schema, or a branch in the handler, gives the zero a meaning (an empty filter is every value, an empty layer the session's edit layer, the null id a generated one). A call that leaves the field out cannot be told from one that means that.
- **F, filled.** `attribution` (`engine.doc.Attribution`: `actor`, `role`, `task`, `rationale`). Its blank fields are filled from the connection's credential, then the connection's `client.hello`, then the host's `--actor`, `--role` and `--task` (`resolve_caller`, `domain/protocol/src/policy.cpp`, lines 329 to 369); a method that records who did something then refuses a caller with no actor (`ledger.cpp` line 451, `require_actor`; the schema's "the actor must not end up blank" on `doc.begin`, `lease.acquire`, `task.create`).
- **S, a struct.** A field whose type is a schema struct: left out, it is the struct's own defaults, which is what `{}` says.
- **A, acted on.** The zero is used as a value no comment states, and something is written: a record, a report, a connection's identity.
- **N, not followed** to its end; never guessed into a class.

A method registered `read_only` changes no document, lease or host setting by the dispatcher's own definition (`rpc.h`, line 154); the table's "registered" column says which, since an unmarked method that acts on a zero changes something.

| Class | Fields | On methods registered as writes |
|---|---|---|
| R refused | 94 | 62 |
| M meant | 48 | 16 |
| F filled | 18 | 18 |
| S struct | 10 | 4 |
| A acted on | 7 | 5 |
| N not followed | 1 | 0 |
| **all** | **178** | **105** |

**The seven acted on**: `doc.instantiate_template`'s `offset` (the copy lands on its template, `placement.cpp` line 234), `doc.put_blob`'s `media` (kept only in the reference the answer returns, with an empty media: the blob's file is named by its bytes and carries no media, `doc/src/blob_store.cpp` lines 44 to 46 and 73), `task.create`'s `goal` (a task with no goal, `ledger.cpp` lines 465 and 510), `review.raise`'s `report` (the field has no comment, schema line 2881; the handler skips its size check for null and stores it as sent, `ledger.cpp` lines 994 and 1076), `editor.test_report`'s `detail` (`editor_methods.cpp` line 291), and `client.hello`'s `name` and `attribution` (`methods.cpp` lines 302 to 311). A hello that leaves `attribution` out blanks the connection's actor, role and task only on a connection not bound to a credential (`methods.cpp` line 306), which is one that presented the operator's own token (`listener.cpp` lines 538 to 539) and may already name any actor or role in a call (`policy.cpp` line 309); its later calls then take the host's identity for the fields they leave blank. A connection bound to an issued credential keeps the credential's identity through any hello (`methods.cpp` lines 304 to 306; `policy.cpp` lines 343 to 347), so no holder of an issued credential comes to act under no identity, or another's, this way. `client.hello` is registered `read_only`. **One level down**, `doc.place_asset`'s `placements[].translation` is acted on too (below). Two of the **meant** fields switch a guard off on a write, by a comment that says so: `doc.promote`'s `digest` and `review.close`'s `digest` ("Empty checks nothing", schema lines 3200 and 2903; a person's review item still refuses a close without both, `ledger.cpp` lines 1168 to 1175). **The one not followed**: `store.query`'s `sql`, which reaches `store::run_sql_query` (`foundation/store/src/sql_query.cpp`, line 331) with no check of an empty text in its first twenty lines; the statement's preparation was not read.

## The table

Every method with a counted field, in name order. "Line" is the field's line in `schemas/protocol.schema`; "where" is the handler's file and line (files under `domain/protocol/src/`, `apps/engine_host/`, `apps/engine_editor/` and `domain/doc/src/` by name; `session.cpp` is `domain/protocol/src/session.cpp`). A `session` field not listed otherwise goes to `SessionManager::require` (`session.cpp` lines 1839 to 1843), which answers 1000 "session is required"; the four that do not are `session.subscribe` and `session.unsubscribe` (every session) and `engine.run_tests` and `render.load` (no session).

| Method | Registered | Params type (line) | Field | Class | Left out | Where |
|---|---|---|---|---|---|---|
| `client.hello` | read | `ClientHelloParams` (3692) | `name: string` | A | the connection's label becomes "" | methods.cpp:303 |
| `client.hello` | read | `ClientHelloParams` (3695) | `attribution: engine.doc.Attribution` | A | an unbound connection's actor, role and task are cleared, so its later calls take the host's identity | methods.cpp:306-311 |
| `content.build` | write | `ContentBuildParams` (1546) | `source: string` | R | `invalid()` "give a source mesh or a manifest, and not both" | ops_methods.cpp:1154 |
| `content.build` | write | `ContentBuildParams` (1549) | `output: string` | M | with `cache`, the cache entry; without it `invalid()` "a source needs an output path, or cache: true" | ops_methods.cpp:1165 |
| `content.build` | write | `ContentBuildParams` (1552) | `manifest: string` | R | `invalid()` "give a source mesh or a manifest, and not both" | ops_methods.cpp:1154 |
| `content.build` | write | `ContentBuildParams` (1554) | `options: ContentBuildOptions` | S | the options' own defaults | ops_methods.cpp:1175 |
| `content.build` | write | `ContentBuildParams` (1559) | `ddc: string` | M | `<repo>/ddc` | ops_methods.cpp:1263 |
| `doc.add_layer` | write | `AddLayerParams` (334) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.add_layer` | write | `AddLayerParams` (335) | `name: string` | R | 1004 "layer name is required" | session.cpp:1010-1011 |
| `doc.apply` | write | `ApplyParams` (169) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.apply` | write | `ApplyParams` (171) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.apply` | write | `ApplyParams` (178) | `layer: string` | M | the session's edit layer | session.cpp:565-573 |
| `doc.begin` | write | `BeginParams` (2404) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.begin` | write | `BeginParams` (2406) | `layer: string` | M | the edit layer at the call | transactions.cpp:189-190 |
| `doc.begin` | write | `BeginParams` (2412) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.blob` | read | `BlobParams` (3279) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.blob` | read | `BlobParams` (3281) | `blob: string` | R | 1004 (not a blob name) | history_methods.cpp:78-80 |
| `doc.checkpoint` | write | `CheckpointParams` (3314) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.checkpoint` | write | `CheckpointParams` (3317) | `label: string` | M | "checkpoint" | checkpoint.cpp:415 |
| `doc.checkpoints` | read | `CheckpointsParams` (3323) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.collect_blobs` | write | `CollectBlobsParams` (3288) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.commit` | write | `TransactionParams` (2417) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.commit` | write | `TransactionParams` (2421) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.describe` | read | `DescribeParams` (2973) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.diff` | read | `DiffParams` (233) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.diff` | read | `DiffParams` (234) | `from_layer: string` | R | 1003 "no layer named " | methods.cpp:478-482 |
| `doc.diff` | read | `DiffParams` (235) | `to_layer: string` | R | 1003 "no layer named " | methods.cpp:478-482 |
| `doc.get` | read | `GetParams` (228) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.get` | read | `GetParams` (229) | `id: id128` | R | 1003 "no object 000..." | methods.cpp:397-400 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2491) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2493) | `root: id128` | R | 1003 "no live object 000... to instantiate" (no record has the null id: document.cpp:1066) | placement.cpp:189-191 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2495) | `parent: id128` | M | the copy is a root | placement.cpp:242 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2497) | `id: id128` | M | an id derived from the template and `seed` | placement.cpp:218 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2500) | `offset: dvec3` | A | nothing added: the copy lands on its template | placement.cpp:234 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2505) | `layer: string` | M | the edit layer | placement.cpp:264 to session.cpp:565-573 |
| `doc.instantiate_template` | write | `InstantiateTemplateParams` (2507) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.journal` | read | `JournalParams` (360) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.layers` | read | `SessionRef` (160) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.merge` | write | `MergeParams` (268) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.merge` | write | `MergeParams` (270) | `base_layer: string` | R | 1003 "no layer named " | session.cpp:827-833 |
| `doc.merge` | write | `MergeParams` (271) | `ours_layer: string` | R | 1003 "no layer named " | session.cpp:827-833 |
| `doc.merge` | write | `MergeParams` (272) | `theirs_layer: string` | R | 1003 "no layer named " | session.cpp:827-833 |
| `doc.merge` | write | `MergeParams` (275) | `output_layer: string` | R | 1004 "output_layer is required" | session.cpp:836-837 |
| `doc.objects` | read | `ObjectsParams` (202) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.objects` | read | `ObjectsParams` (204) | `type: string` | M | every type | methods.cpp:382 |
| `doc.place_asset` | write | `PlaceAssetParams` (2459) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.place_asset` | write | `PlaceAssetParams` (2464) | `asset: string` | R | 1004 "asset is required: a .gltf, .glb or .clusters" | placement.cpp:62-63 |
| `doc.place_asset` | write | `PlaceAssetParams` (2469) | `layer: string` | M | the edit layer | placement.cpp:157 to session.cpp:565-573 |
| `doc.place_asset` | write | `PlaceAssetParams` (2472) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.promote` | write | `PromoteParams` (3189) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.promote` | write | `PromoteParams` (3191) | `proposal: string` | R | 1003 "no proposal named " | session.cpp:1512-1514 |
| `doc.promote` | write | `PromoteParams` (3196) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.promote` | write | `PromoteParams` (3201) | `digest: string` | M | "empty checks nothing": promoted without the dry run's tie | session.cpp:1600; schema 3200 |
| `doc.propose_layer` | write | `ProposeLayerParams` (3163) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.propose_layer` | write | `ProposeLayerParams` (3166) | `name: string` | R | 1004 "name is required" | session.cpp:1394-1395 |
| `doc.propose_layer` | write | `ProposeLayerParams` (3168) | `target: string` | R | 1003 "no layer named " | session.cpp:1398-1400 |
| `doc.propose_layer` | write | `ProposeLayerParams` (3172) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.put_blob` | write | `PutBlobParams` (3251) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.put_blob` | write | `PutBlobParams` (3255) | `path: string` | R | 1004 "name the bytes once" when `data_base64` is missing too | history_methods.cpp:49-52 |
| `doc.put_blob` | write | `PutBlobParams` (3257) | `data_base64: string` | R | 1004 "name the bytes once" when `path` is missing too | history_methods.cpp:49-52 |
| `doc.put_blob` | write | `PutBlobParams` (3259) | `media: string` | A | the reference carries an empty media | blob_store.cpp:46 |
| `doc.query` | read | `QueryParams` (3047) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.query` | read | `QueryParams` (3060) | `filter: json` | M | unfiltered | query.cpp:218 |
| `doc.query` | read | `QueryParams` (3064) | `after: id128` | M | from the beginning | query.cpp:249 |
| `doc.redo` | write | `StepParams` (310) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.reject` | write | `RejectParams` (3240) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.reject` | write | `RejectParams` (3241) | `proposal: string` | R | 1003 "no proposal named " | session.cpp:1716-1718 |
| `doc.reject` | write | `RejectParams` (3242) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.rollback_to` | write | `RollbackParams` (3337) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.rollback_to` | write | `RollbackParams` (3339) | `checkpoint: string` | R | 1003 "'' is not a checkpoint id", or 1006 with no git | session_history.cpp:140-143; checkpoint.cpp:504-510 |
| `doc.rollback` | write | `TransactionParams` (2417) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.rollback` | write | `TransactionParams` (2421) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `doc.save` | write | `SessionRef` (160) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.set_edit_layer` | write | `SetEditLayerParams` (355) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.set_edit_layer` | write | `SetEditLayerParams` (356) | `layer: string` | R | 1003 "no layer named " | session.cpp:1043-1045 |
| `doc.set_partition` | write | `SetPartitionParams` (348) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.set_partition` | write | `SetPartitionParams` (349) | `layer: string` | R | 1003 "no layer named " | session.cpp:1027-1029 |
| `doc.transactions` | read | `TransactionsParams` (2426) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.transactions` | read | `TransactionsParams` (2428) | `actor: string` | M | everyone's | methods.cpp:451; schema 2427 |
| `doc.undo` | write | `StepParams` (310) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `doc.validate` | read | `SessionRef` (160) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `editor.import_mesh` | write | `EditorImportMeshParams` (3436) | `path: string` | R | -32602 "name exactly one of path and grant" when `grant` is missing too | editor_methods.cpp:73-77 |
| `editor.import_mesh` | write | `EditorImportMeshParams` (3439) | `grant: string` | R | -32602 "name exactly one of path and grant" when `path` is missing too | editor_methods.cpp:73-77 |
| `editor.test_report` | write | `EditorTestReportParams` (3398) | `name: string` | R | -32602 "a name of 1 to 64 bytes..." | editor_methods.cpp:284-288 |
| `editor.test_report` | write | `EditorTestReportParams` (3400) | `detail: string` | A | the report is kept with an empty detail | editor_methods.cpp:291 |
| `editor.tool` | write | `EditorToolParams` (3427) | `tool: string` | R | -32602 "translate or rotate" | editor_methods.cpp:46-48 |
| `engine.budgets` | read | `BudgetsParams` (1726) | `scope: string` | M | every budget | ops_methods.cpp:1662 |
| `engine.run_tests` | read | `RunTestsParams` (2141) | `session: string` | M | no document checked | ops_methods.cpp:2848 |
| `engine.run_tests` | read | `RunTestsParams` (2144) | `tissue: string` | M | no tissue checked | ops_methods.cpp:2853, 2884 |
| `lease.acquire` | write | `LeaseAcquireParams` (2309) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `lease.acquire` | write | `LeaseAcquireParams` (2310) | `layer: string` | R | 1003 "no layer named " | session.cpp:1199-1201 |
| `lease.acquire` | write | `LeaseAcquireParams` (2318) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `lease.list` | read | `LeaseListParams` (2339) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `lease.list` | read | `LeaseListParams` (2341) | `layer: string` | M | every layer | policy_methods.cpp:52; schema 2340 |
| `lease.list` | read | `LeaseListParams` (2343) | `actor: string` | M | every holder | policy_methods.cpp:52; schema 2342 |
| `lease.release` | write | `LeaseReleaseParams` (2332) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `lease.release` | write | `LeaseReleaseParams` (2334) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `lease.renew` | write | `LeaseRenewParams` (2323) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `lease.renew` | write | `LeaseRenewParams` (2327) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `lease.require` | write | `LeaseRequireParams` (2348) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `lease.require` | write | `LeaseRequireParams` (2352) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `profile.report` | read, leaves files | `ProfileReportParams` (3772) | `out_dir: string` | M | no trace written | profile_methods.cpp:73 |
| `profile.stop` | write | `ProfileReportParams` (3772) | `out_dir: string` | M | no trace written | profile_methods.cpp:73 |
| `render.benchmark` | read | `RenderBenchmarkParams` (1193) | `scene: string` | R | 1003 "no scene " | render_methods.cpp:1228-1230, 59-64 |
| `render.benchmark` | read | `RenderBenchmarkParams` (1203) | `camera_path: string` | M | the camera held still | render_methods.cpp:1237 |
| `render.benchmark` | read | `RenderBenchmarkParams` (1213) | `clock: RenderClock` | S | the clock's own defaults | render_methods.cpp:1264 |
| `render.capture` | read, leaves files | `RenderCaptureParams` (994) | `scene: string` | R | 1003 "no scene " | render_methods.cpp:1027-1029, 59-64 |
| `render.capture` | read, leaves files | `RenderCaptureParams` (1003) | `out_dir: string` | M | the document's `out://` | render_methods.cpp:1083, 1150 |
| `render.capture` | read, leaves files | `RenderCaptureParams` (1017) | `reference: RenderReference` | S | the reference's own defaults | render_methods.cpp:1052 |
| `render.capture` | read, leaves files | `RenderCaptureParams` (1023) | `clock: RenderClock` | S | the clock's own defaults | render_methods.cpp:1077 |
| `render.compare` | read, leaves files | `RenderCompareParams` (1235) | `a: string` | R | 1003 path not found | render_methods.cpp:1420-1431 |
| `render.compare` | read, leaves files | `RenderCompareParams` (1236) | `b: string` | R | 1003 path not found | render_methods.cpp:1421-1435 |
| `render.compare` | read, leaves files | `RenderCompareParams` (1243) | `flip_out: string` | M | no heat map | render_methods.cpp:1422, 1478 |
| `render.evaluate` | read, leaves files | `RenderEvaluateParams` (1285) | `scene: string` | R | 1003 "no scene " | render_methods.cpp:1503-1505 |
| `render.evaluate` | read, leaves files | `RenderEvaluateParams` (1293) | `clock: RenderClock` | S | the clock's own defaults | render_methods.cpp:1518 |
| `render.evaluate` | read, leaves files | `RenderEvaluateParams` (1296) | `reference: RenderReference` | S | the reference's own defaults | render_methods.cpp:1520 |
| `render.evaluate` | read, leaves files | `RenderEvaluateParams` (1305) | `out_dir: string` | M | the document's `out://` | render_methods.cpp:1524, 1627 |
| `render.load` | read, leaves files | `RenderLoadParams` (823) | `mesh: string` | M | with `scene` and `session` empty too, a procedural scene is built | render_methods.cpp:792-797, 893 |
| `render.load` | read, leaves files | `RenderLoadParams` (826) | `scene: string` | M | no scene file | render_methods.cpp:792-797, 921 |
| `render.load` | read, leaves files | `RenderLoadParams` (827) | `settings: RenderSettings` | S | the settings' own defaults | render_methods.cpp:839 |
| `render.load` | read, leaves files | `RenderLoadParams` (833) | `ddc: string` | M | the root found from the executable | render_methods.cpp:633, 816 |
| `render.load` | read, leaves files | `RenderLoadParams` (853) | `procedural: string` | M | the heightfield | render_methods.cpp:893-894 |
| `render.load` | read, leaves files | `RenderLoadParams` (856) | `overlay: string` | M | no overlay | render_methods.cpp:814, 917 |
| `render.load` | read, leaves files | `RenderLoadParams` (871) | `session: string` | M | not a session's document | render_methods.cpp:792-797 |
| `render.unload` | write | `RenderUnloadParams` (1371) | `scene: string` | R | 1003 "no scene " | render_methods.cpp:1697-1698 |
| `review.close` | write | `ReviewCloseParams` (2889) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `review.close` | write | `ReviewCloseParams` (2894) | `note: string` | M | no note | ledger.cpp:1115, 1270 |
| `review.close` | write | `ReviewCloseParams` (2895) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `review.close` | write | `ReviewCloseParams` (2905) | `digest: string` | M | "empty checks nothing" on an agent's item; a person's item refused 1004 "seen required" | ledger.cpp:1168-1175, 1278-1290; schema 2903 |
| `review.list` | read | `ReviewListParams` (2911) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `review.list` | read | `ReviewListParams` (2917) | `kind: string` | M | every kind | ledger.cpp:1348 |
| `review.raise` | write | `ReviewRaiseParams` (2873) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `review.raise` | write | `ReviewRaiseParams` (2875) | `kind: string` | R | 1004 from `text_ok` (1 to 64 bytes) | ledger.cpp:972 |
| `review.raise` | write | `ReviewRaiseParams` (2878) | `summary: string` | R | 1004 from `text_ok` (1 to 1,024 bytes) | ledger.cpp:973 |
| `review.raise` | write | `ReviewRaiseParams` (2880) | `subject: ReviewSubject` | S | an empty subject | ledger.cpp:974-1037 |
| `review.raise` | write | `ReviewRaiseParams` (2881) | `report: json` | A | stored as sent; null only skips the size check | ledger.cpp:994, 1076 |
| `review.raise` | write | `ReviewRaiseParams` (2883) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `schema.describe` | read | `SchemaDescribeParams` (399) | `type: string` | R | 1003 "no schema type " | methods.cpp:696-698 |
| `session.close` | read | `SessionRef` (160) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.events` | read | `SessionEventsParams` (1650) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.events` | read | `SessionEventsParams` (1653) | `source: string` | M | both logs | ops_methods.cpp:1500, 1513-1514 |
| `session.events` | read | `SessionEventsParams` (1655) | `cursor: string` | M | from `since` (parse_cursor at 1413 not opened) | ops_methods.cpp:1509; schema 1654 |
| `session.events` | read | `SessionEventsParams` (1661) | `kind: string` | M | every kind | ops_methods.cpp:1526 |
| `session.events` | read | `SessionEventsParams` (1664) | `actor: string` | M | every actor | ops_methods.cpp:1527 |
| `session.events` | read | `SessionEventsParams` (1666) | `store: string` | M | the document's world.db | ops_methods.cpp:1557 |
| `session.info` | read | `SessionRef` (160) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.load_game` | write | `LoadGameParams` (2103) | `path: string` | R | `invalid()` "path is the save's directory and dir a new or empty one..." | ops_methods.cpp:2518-2519 |
| `session.load_game` | write | `LoadGameParams` (2106) | `dir: string` | R | `invalid()` "path is the save's directory and dir a new or empty one..." | ops_methods.cpp:2518-2519 |
| `session.materialize` | write | `MaterializeParams` (1767) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.open` | read, leaves files | `SessionOpenParams` (89) | `path: string` | R | 1004 "path is required" | methods.cpp:79-80 |
| `session.open` | read, leaves files | `SessionOpenParams` (93) | `name: string` | M | the directory's name | session.cpp:1788 |
| `session.run_headless` | write | `RunHeadlessParams` (1965) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.run_headless` | write | `RunHeadlessParams` (1978) | `until: json` | M | no predicate: the run's `seconds` alone | ops_methods.cpp:2165 |
| `session.save_game` | read, leaves files | `SaveGameParams` (2065) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.save_game` | read, leaves files | `SaveGameParams` (2068) | `path: string` | R | `invalid()` "path names the directory the save goes in..." | ops_methods.cpp:2422-2423 |
| `session.state_hash` | read | `StateHashParams` (2037) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `session.subscribe` | read | `SubscribeParams` (3561) | `session: string` | M | every session, those opened later included | methods.cpp:195; schema 3560 |
| `session.unsubscribe` | read | `SubscribeParams` (3561) | `session: string` | M | every session | methods.cpp:195; schema 3560 |
| `store.query` | read | `StoreQueryParams` (3108) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `store.query` | read | `StoreQueryParams` (3111) | `sql: string` | N | no check of an empty text up to line 352; not followed into the statement's preparation | store_query.cpp:172 to sql_query.cpp:331-352 |
| `store.query` | read | `StoreQueryParams` (3116) | `params: json` | M | no parameters | store_query.cpp:129, 135 |
| `task.claim` | write | `TaskClaimParams` (2811) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `task.claim` | write | `TaskClaimParams` (2815) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `task.create` | write | `TaskCreateParams` (2794) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `task.create` | write | `TaskCreateParams` (2796) | `title: string` | R | 1004 from `text_ok` (1 to 200 bytes) | ledger.cpp:464 |
| `task.create` | write | `TaskCreateParams` (2798) | `goal: string` | A | the task is made with an empty goal | ledger.cpp:465, 510 |
| `task.create` | write | `TaskCreateParams` (2802) | `owner_role: string` | M | any role | ledger.cpp:475 |
| `task.create` | write | `TaskCreateParams` (2803) | `links: WorkLinks` | S | no links | ledger.cpp:518 |
| `task.create` | write | `TaskCreateParams` (2806) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `task.list` | read | `TaskListParams` (2836) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `task.list` | read | `TaskListParams` (2842) | `owner_role: string` | M | every role | ledger.cpp:730 |
| `task.list` | read | `TaskListParams` (2844) | `claimant: string` | M | every claimant | ledger.cpp:731 |
| `task.update` | write | `TaskUpdateParams` (2820) | `session: string` | R | 1000 "session is required" | session.cpp:1839-1843 |
| `task.update` | write | `TaskUpdateParams` (2827) | `note: string` | M | no note (refused "nothing to update" when status and links are missing too) | ledger.cpp:696; 641-643 |
| `task.update` | write | `TaskUpdateParams` (2829) | `links: WorkLinks` | S | no links added | ledger.cpp:692 |
| `task.update` | write | `TaskUpdateParams` (2830) | `attribution: engine.doc.Attribution` | F | blank fields filled | policy.cpp:329-369 |
| `tunables.set` | write | `TunableSetParams` (372) | `name: string` | R | 1003 "no tunable " | methods.cpp:539-541 |
| `tunables.set` | write | `TunableSetParams` (373) | `value: json` | R | 1004 from each kind's `set_from_json` ("expected an integer", "a number", "a boolean", "a string"; the enum's takes a name or an index) | methods.cpp:545-546; tunables.cpp:169, 226, 283, 339, 408 |

**One level down.** A counted field or an array's element can be a struct with fields of its own that have no `?` and no default: 15 struct types are reached so, holding 18 such fields (`Attribution`'s four above; `AssetPlacement`'s `id`, `name`, `parent`, `translation`, `rotation`; `engine.doc.Command`'s `id`, `type`, `name`, `value`; `ReviewSubject`'s `layer` and `checkpoint`; `RenderCamera`'s `position` and `target`; `LayerPartition`'s `property`). Only `AssetPlacement`, the element of `doc.place_asset`'s `placements`, was followed: a placement that leaves out `translation` is placed at the world's origin (`placement.cpp` line 144; class A, the row's own example), one that leaves out `rotation` gets the identity, which is `Quat`'s own initializer (`core/math/include/core/math/math.h`, line 187), the null `id` is a derived one and the null `parent` a root (lines 150 and 152), and `name` is stored as given (line 142). `RenderCamera`'s `position` and `target` are the shape T319 mended on the camera methods and were not read; the rest were not followed.

## The field from one end to the other

1. **The reader fills only what was sent.** `read_struct` (`core/schema/src/json_reflect.cpp`, lines 381 to 419) walks the members the JSON object carries and refuses an unknown one; a field it never meets keeps the value the struct was constructed with.
2. **The language says so.** `schemas/README.md`: a field is "value-initialized when no default is given" (its example's comment, line 23), "A field without a default is value-initialized" (line 40), and `core/schema` "tolerates missing fields (defaults apply)" (line 144). That is the rule a store relies on too: a document, a scene or a save written before a field's `@since` reads with the field at its default, so a refusal of missing fields in the reader itself would refuse every older file. A rule for calls belongs where the params are read, not in `read_struct`.
3. **The protocol hands the struct on.** `typed_handler` (`rpc.h`, lines 243 to 251) constructs `P p{}` and calls `detail::read_params` (`domain/protocol/src/rpc.cpp`, lines 200 to 208), which returns at once for null or absent params, so a call with no params at all reaches the handler with every field at its zero; a deserialization problem is -32602 with `{path, message}` diagnostics.
4. **What `schema.describe` tells a client.** For every non-transient field it states a `default`, read from a default-constructed object (`methods.cpp`, lines 653 to 743): for these fields that is `""`, `0`, the null id or the origin, which is what the host does with a call that leaves them out. It says nothing of "required": a field's descriptor carries only `transient` and `deprecated` (`core/schema/include/core/schema/type_info.h`, lines 110 to 113 and 128 to 135).
5. **What schemac knows.** The language has `?` and defaults and no attribute for "required" (`schemas/README.md`, line 60, lists the attributes). "Required" exists in one place, the JSON Schema emitter, which lists every field with no default that is not `?`, an array or a map (`emit_json_schema.cpp`, lines 144 to 148). Its output, `<stem>.schema.json` under the build tree, is named by `cmake/EngineSchema.cmake` (line 49) and read by no source under `apps/` or `domain/`, so it is the one artefact that calls these 169 fields required, and nothing checks a call against it.
6. **What engine-mcp promises.** A tool's input schema starts from `schema.describe`'s description (`apps/mcp_bridge/schema_gen.cpp`) and carries no `required` of its own; it states a field's default only when it is worth stating, and never an empty string (lines 73 to 76 and 344 to 349). Each curated tool says which of its fields are required by hand (`apps/mcp_bridge/tools.cpp`, `require`, lines 50 to 60), and the bridge refuses a call that leaves one out before the host sees it (`bridge.cpp`, lines 956 to 961, "missing required argument '...' for ..."). So a client of engine-mcp is promised what the bridge checks, a client of the host is promised nothing either way, and only the build's JSON Schema promises more than the host does.

## The tests that hold today's behaviour

Cases that send a call with a counted field left out and assert today's answer, each line opened:

| Case | File and line | Call | Today's answer |
|---|---|---|---|
| protocol: typed params report diagnostics | `domain/protocol/tests/protocol_tests.cpp:209` | `doc.objects` with no params | 1000 |
| render: unload and scenes answer on a machine with or without a GPU | `apps/engine_cli/tests/render_tests.cpp:622` | `render.unload {}` | 1003 |
| ops: the five methods are in the catalogue with schema-typed params and results | `apps/engine_cli/tests/ops_tests.cpp:418` | `content.build {}` | refused (exit 1) |
| ops: engine.run_tests over a valid and an invalid document and two containers | `apps/engine_cli/tests/ops_tests.cpp:1330` | `engine.run_tests {}` | answered, nothing checked |
| blobs: put, read back checked, referenced, refused when unheld, collected | `domain/protocol/tests/history_tests.cpp:265` | `doc.put_blob {}` | 1004 |
| checkpoints: without git the methods say so | `domain/protocol/tests/history_tests.cpp:611` | `doc.checkpoint` with no label | 1006, because git is missing: an empty label is accepted (`checkpoint.cpp` line 415), so the case holds the answer to git, not to the field |
| ledger: a close that sent no digest records none it was decided at | `domain/protocol/tests/ledger_tests.cpp:2526` | `review.close` with no digest | closed, `decided_at` empty |
| camera door: the methods through a dispatcher, their gates and their refusals | `apps/engine_view/tests/camera_door_tests.cpp:225` | `camera.set` with no position | 1004 "position is missing" (T319's hand refusal) |
| listen: a client sets the camera, and the capture is a run started at that camera's | `apps/engine_view/tests/listen_view_tests.cpp:213` | the same over a socket | the same |

**Nine cases**, each of which any of the courses below moves or keeps by name. Beside them, `apps/mcp_bridge/tests/mcp_tests.cpp` holds the bridge's own refusals (lines 1236, 1306, 1371 and 1410), which no host rule moves.

**The calls that leave a field out without saying so** are many more. A read of every test source's calls (every tracked `*/tests/*.cpp`; each quoted method name, to the statement's first `;` or at most 1,500 characters, looking for each counted field's quoted name) finds **174 test cases** with at least one call whose text omits a counted field, 165 of them omitting a field other than `session` and `attribution`. That is an upper bound: a helper that adds a field after the call's text (the instantiate cases' `params` lambda adds `offset`) is counted as an omission, and the test harnesses that add `session` themselves make most of the `session` count. It is the scale of what the row's rule would move, not a list.

## The courses, side by side

Counted from the table; each cell says what the course would change. None is chosen here. The acted-on set the courses are sized on is the seven top-level A fields and `AssetPlacement.translation`, eight in all; the nested fields not followed (`RenderCamera`'s `position` and `target`, `engine.doc.Command`'s four, `ReviewSubject`'s two, `LayerPartition`'s `property`) may add more.

| Course | Schema | Source | Tests | Pages |
|---|---|---|---|---|
| **1. The row's rule**: in a params type, a field with no `?` and no default must be present; `read_params` refuses by the field's name | 76 fields (73 over distinct types: the M, F and S classes) keep today's behaviour only by declaring a default or a `?`. 42 of them (40 distinct) are strings and can take `= ""`. The other 34 (33 distinct: the 18 attributions, the 10 structs, 3 `id128` and 3 `json`) have no default form in the language, whose defaults are an integer, a float, a bool, a string, an enumerator, `[]`, `null` on an optional and a vector on `worldpos` and `dvec3` (`schemas/README.md` line 40; `DefaultKind`, `tools/schemac/src/model.h` line 41), so they can only become `?`. T319's two `position`s go back to `worldpos`. Whether the rule reaches `translation` turns on its words: read as the params type's own members, it does not reach a field of an array's element; read as every struct the params are read through, it does, and then it covers the 18 nested fields too, `Attribution`'s four included | `rpc.cpp`'s `read_params`, or the reader under it for the nested reading; a flag schemac writes and `FieldInfo` carries, since the reader cannot tell "no default" from a default equal to the zero (`type_info.h` lines 110 to 113); each of the 34 fields made `?` changes its C++ type to `std::optional`, and with it every handler line that reads the field (the attributions reach `resolve_caller` as `&params.attribution` today); the 94 R fields' own checks become unreachable for a missing field, and their answers change from 1000, 1003 or 1004 to -32602 | The nine named cases' answers move; the 174-case scan bounds the calls that would need the field spelled out or a declared default | `schemas/README.md` lines 23, 40 and 144 for params types; `protocol.md`; `apps.md` (engine-mcp's `required` could then come from `schema.describe`) |
| **2. A marker a field carries** (an attribute such as `@required`, compiled into a field flag, refused where the field is read, stated by `schema.describe`) | Only the fields given it: the eight acted-on fields, or those and any R field whose refusal should name the field. A flag on `translation` is met wherever `AssetPlacement` is read, inside `placements`' elements included | schemac's parser and its three emitters, `core/schema`'s field flags and reader, `schema.describe`, engine-mcp's generator | The cases that omit a marked field (`task.create`'s goal and `client.hello`'s name and attribution among the scan's hits); the nine keep their answers unless a marked field is theirs | `schemas/README.md`'s attribute list, `protocol.md`, `apps.md` |
| **3. Refused by hand, as T319's two** | `offset` becomes `dvec3?`, `translation` `worldpos?`, `client.hello`'s `attribution` `Attribution?` and `review.raise`'s `report` `json?`; the four strings need no schema change (an empty string is checked as it is) | Seven handlers for the eight fields: `client.hello`, `doc.instantiate_template`, `doc.place_asset`, `doc.put_blob`, `task.create`, `review.raise`, `editor.test_report` | The cases that omit those eight fields | `protocol.md` and the eight fields' comments |
| **4. As things are** | None | None | None | The eight fields' comments say what their zero does, as the 48 M fields' do; a line in `protocol.md` that a missing field is its zero |

*The survey's reading, and no more: the row's rule declares 76 stated meanings again (34 of them only as `?`) and changes 94 answers that already refuse, to reach eight acted-on fields that a marker or seven hand refusals reach alone, so the second or third course reaches the hazard with the least moved; the choice is the owner's.*
## What this survey did not do

It ran nothing: no host answered a call for it, so every "left out" above is read from the code at the commit this page was written on. It did not follow the nested fields beyond `AssetPlacement`, `store.query`'s empty statement past its first checks, nor `session.events`' `parse_cursor` for an empty cursor (its schema comment says an empty cursor starts at `since`). The fields' own defaults (a field with `= 0` or `= ""`) are outside its count: they say what their zero is by declaration.
