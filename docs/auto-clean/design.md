# Auto-clean editing upgrade — design (Phase 0)

Status: awaiting Gate G0 approval
Branch: `feature/auto-clean`
Baseline commit: `cbf7812` plus the existing uncommitted working tree (32 modified,
10 untracked files, all pre-dating this task; the branch adds only new work on top).

## 1. Scope and decisions

The review (`docs/review-image-pdf-edit.md`) drives this work. F1 (PDF page editing)
stays out of scope for the required phases; it is Phase 7 stretch item 5. Everything
else maps into Phases 1–6.

Decisions taken without asking (recorded here per the workflow rules):

| # | Decision | Reason |
|---|---|---|
| D1 | Derived renders live at `<root>/derived/<doc-id>/<revision>.png` and recipe metadata in the `documents` table, not a new `doc_edits` table | Revert is one column reset; revision history is capped at 10 rows in a small side table only if needed. Keeps the migration tiny and reversible. |
| D2 | The rendered edit is a PNG for images and a PDF rebuilt from rasterized pages for PDFs (stretch). Images only in Phases 1–5. | Preserves the current viewer/thumb/export seams and the one-decoder rule. |
| D3 | "Current version" resolution is a single helper, `Library::current_path(doc)`, used by viewer, thumbnails, print/export, search indexing and the PDF creator | One seam, so no surface can drift. |
| D4 | The edit recipe is versioned JSON with explicit stage order, stored as `documents.edit_recipe`; `edit_revision` (monotonic int) and `edit_sha256` are separate columns | Deterministic cache key; revert clears all three atomically. |
| D5 | Auto-page, shadow and deskew run in a new `core/imaging/` module set (`autopage.*`, `shadow.*`, `stages.*`, `pyramid.*`) and keep `process_image` as the leaf implementation | Pure math stays testable without DB/UI; the old ops map onto new stages 1:1. |
| D6 | Threading uses the existing `JobQueue`/`ThreadPool`, extended with a small `ParallelFor` helper and a `MemoryGovernor`; no new pool | Meets "one shared pool, no nested pools". |
| D7 | The interactive tier works on a proxy limited to `min(2000, long side)`; detection works at 1000 px long side; shadow gain map at 1024 px long side | Matches the required budgets and keeps the estimation cost fixed. |
| D8 | No SIMD in Phases 1–5; Phase 6 adds one isolated module only if profiling shows a win | Avoids unproven complexity. |
| D9 | `ImageOps`/`jn_image_ops` stay source compatible; new fields are appended | Backward compatibility requirement. |
| D10 | EXIF orientation is read with a small in-tree parser for JPEG (APP1) only; other formats are left as decoded | No new dependency, covers phone photos which are the target input. |
| D11 | PNG writes go through memory (`stbi_write_png_to_func`) plus `std::ofstream` on a `std::filesystem::path` | F8 fix, Unicode-safe on Windows. |
| D12 | Benchmarks are built into `tools/jocasta_bench.cpp` behind `--imaging` and into `tests/bench` sources; results land in PROGRESS.md | One harness, no new tooling. |

## 2. Revision model and storage layout

Library root layout after Phase 1:

```
<root>/library.db
<root>/config.json
<root>/thumbs/<sha>.png            # thumbnails of the current version
<root>/derived/<doc-id>/<rev>.png  # rendered edit; one file per revision
<root>/derived/<doc-id>/recipe.json  # last 10 recipes, newest first
<files_root>/files/aa/bb/<sha>.ext # immutable original, unchanged
<files_root>/trash/...
<files_root>/tmp/...
```

`documents` gains:

```sql
ALTER TABLE documents ADD COLUMN edit_revision INTEGER NOT NULL DEFAULT 0;
ALTER TABLE documents ADD COLUMN edit_recipe   TEXT;     -- JSON, NULL when none
ALTER TABLE documents ADD COLUMN edit_sha256   TEXT;     -- hash of the rendered file
ALTER TABLE documents ADD COLUMN edit_mime     TEXT;     -- image/png today
CREATE INDEX idx_doc_edit ON documents(edit_revision) WHERE edit_revision > 0;
```

Semantics:

- `edit_revision = 0` means no edit; the original is the current version.
- `edit_revision > 0` means `derived/<id>/<edit_revision>.png` is current.
- Recipe history is `derived/<id>/recipe.json`: `{"version":1,"entries":[{"rev":3,"recipe":{...}},...]}`,
  newest first, capped at 10. Reverting to the original clears the columns but keeps the
  history file so the user can re-apply. A "step back" action re-applies entry N.
- Deleting (purge) removes `derived/<id>/` recursively after the row is gone.
- Trash leaves derived files in place; restore works unchanged.
- Dedup and counts use `documents.sha256` (original) and never look at derived files.
- Derived files are never staged through `BlobStore`, so they can never appear in
  `files/` or the integrity scan's orphan list.

## 3. Recipe schema

```json
{
  "version": 1,
  "stages": [
    {"name": "orient",   "source": "exif", "rotation": 0},
    {"name": "autopage", "enabled": true, "confidence": 0.87,
     "quad": [0.06,0.05, 0.95,0.08, 0.93,0.94, 0.05,0.92],
     "deskew": -0.42, "crop": [0.01,0.01,0.99,0.99]},
    {"name": "shadow",   "strength": 0.6, "preserve_color": true, "whiten": 0.0},
    {"name": "enhance",  "strength": 0.4},
    {"name": "mode",     "value": "color"},
    {"name": "rotate",   "degrees": 0},
    {"name": "crop",     "rect": [0.0,0.0,1.0,1.0]},
    {"name": "brightness", "value": 0.0},
    {"name": "contrast",   "value": 0.0},
    {"name": "gamma",      "value": 1.0},
    {"name": "sharpen",    "value": 0.0}
  ]
}
```

Rules:

- Stage order is fixed by the array. `autopage` stores resolved geometry, so the render
  never re-detects; the UI can re-run detection and rewrite the stage.
- Any stage that changes the frame (orient, autopage, rotate, crop) resets downstream
  geometry stages; the recipe writer enforces this so a crop cannot reference a
  different frame than the preview (F6).
- Unknown stage names are ignored on read and preserved on write (forward compatible).
- `edit_sha256` is the hash of the rendered PNG, used to invalidate thumbnails and
  caches and to prove revert produced the original bytes.

## 4. Facade API

Added to `include/jocasta_api.h` (`JN_API_VERSION` 6):

```c
/* Edit recipe as opaque JSON; the caller never parses it. */
jn_status jn_get_edit(jn_lib *lib, jn_id doc, char *json, int cap, int *has_edit);
jn_status jn_apply_edit(jn_lib *lib, jn_id doc, const char *recipe_json, uint64_t *generation);
jn_status jn_apply_image_ops(jn_lib *lib, jn_id doc, const jn_image_ops *ops, uint64_t *generation);
jn_status jn_revert_edit(jn_lib *lib, jn_id doc, uint64_t *generation);
jn_status jn_export_original(jn_lib *lib, const jn_id *documents, int count, const char *path);
jn_status jn_current_path(jn_lib *lib, jn_id doc, char *out, int cap);  /* edit or original */
```

Events: `JN_EVENT_EDIT_DONE` (18) with `code` 0 ok, 1 failed (message carries the reason
and the recipe stays applied as before), 2 cancelled, 3 no-op (identical render).
`document_id` is the edited document and `generation` is the request id. Applying also
emits `JN_EVENT_THUMB_READY` after the thumbnail is regenerated and
`JN_EVENT_INDEX_DONE` after text re-extraction when applicable.

`jn_apply_image_ops` maps the legacy `jn_image_ops` onto a recipe, which keeps the
existing UI working before it is upgraded and lets the CLI use one path.

## 5. Stage graph and cache keys

```
decode(key=path+exif) -> orient -> autopage(resolved) -> shadow(gain map) -> enhance
   -> mode -> rotate -> crop -> brightness -> contrast -> gamma -> sharpen -> encode
```

- Each stage result is cached in a per-document `StageCache` keyed by
  `(parent_key, stage_name, canonical_params, level)` where `level` is the proxy tier
  (`0` full, `1` 2000 px, `2` 1000 px). `parent_key` is a rolling 64-bit hash, so a
  brightness change invalidates brightness and later stages only.
- Detection results (`quad`, `deskew`, `gain map`) are computed once at the detection
  resolution and stored in the recipe; changing brightness never re-runs them.
- The cache holds at most four entries per document and is cleared on apply/revert,
  document close, and library close.
- Slider drags write only the stage that changed and request the proxy level; on
  release the final level is scheduled after a 150 ms idle debounce.

## 6. Threading and memory model

- One `JobQueue` for everything; new `ParallelFor(count, fn)` splits an image into
  horizontal strips sized to L1/L2 and runs them on the same pool with a shared
  concurrency budget (`hardware_concurrency - 1`, clamped 2..16).
- Cancellation is checked per tile, so a cancel returns within ~20 ms for a 12 MP page.
- `MemoryGovernor` tracks reserved bytes; a batch job reserves
  `page_pixels * bytes_per_pixel` per in-flight page and blocks (not fails) above the
  configured cap (default 1.5 GB). `LibraryConfig.edit_memory_mb` exposes it.
- Deterministic output: reductions are per-tile with fixed tile order and no
  floating-point accumulation across threads; a 1-thread and N-thread render must be
  byte-identical for integer stages and within 1 LSB for float stages.
- `ImagePyramid` caches 1/1, 1/2, 1/4, 1/8 levels under a byte budget; thumbnails and
  previews read from it. Decode uses JPEG DCT scaling through MuPDF when the source is
  JPEG and a reduced level is requested.

## 7. Module layout

New files (core unless noted):

```
core/imaging/pyramid.{h,cpp}     levels, scaled decode, LRU budget
core/imaging/stages.{h,cpp}      stage table, recipe parse/serialize, cache keys
core/imaging/autopage.{h,cpp}    quad candidates, scoring, deskew
core/imaging/shadow.{h,cpp}      gain map (morph close + guided filter), blend
core/imaging/modes.{h,cpp}       color/gray/bw/ink-saver
core/imaging/tools.{h,cpp}       rotate/flip/crop/brightness/contrast/gamma/sharpen/denoise
core/imaging/pipeline.{h,cpp}    orchestration, proxy vs final, stage cache
core/edit/recipe_store.{h,cpp}   JSON, revision files, history
core/app/library_edit.cpp        apply/revert/get/export original, cache invalidation
core/jobs/parallel.{h,cpp}       ParallelFor + MemoryGovernor
ui/dialog_image_edit.c           upgraded editor (tools, presets, history, toggles)
ui/dialog_scan.c                 batch wizard (auto-clean, review queue, layout)
tools/jocasta_cli.cpp            makepdf parity flags + report
tests/test_autopage.cpp, test_shadow.cpp, test_pipeline.cpp, test_edit_store.cpp,
tests/test_bench.cpp             golden/tolerance and budget checks
```

`core/imaging/process.cpp` keeps its API and is reimplemented on top of the stage
functions so the old tests stay valid.

## 8. Test plan

| Area | Tests |
|---|---|
| Revision model | apply keeps count, original bytes/hash unchanged; revert byte-identical; repeated apply idempotent; 10-revision cap; delete removes derived; trash/restore keeps derivation; migration from a v5 DB copy |
| Facade | new calls validate, return accurate codes, keep the recipe on failure, emit one terminal event; `jn_export_original` writes original bytes |
| Auto page | synthetic generator (perspective, rotation, lighting, shadows, noise, blur, blank, filled, multi-page); corner error and IoU over 40 seeds; safety set returns unchanged or valid; crossed quad rejected without mutation; detection budget |
| Shadow | strength 0 identity; monotonic; preview/full agreement; halo limit on hard-edge shadows; colored-region protection; slider latency |
| Pipeline | stage cache hit/miss; frame invalidation; proxy vs final agreement; 1 vs N thread equality; cancel latency |
| Batch | 100-page order and memory cap; cancellation; CLI/GUI parity; PDF verified with PdfEngine |
| Paths | non-ASCII library path round trip (skipped with a message off Linux) |

Thresholds for G2 (stated up front): corner error mean ≤ 1.5% of the short side and
95th percentile ≤ 4%; quad IoU ≥ 0.92 mean; success rate ≥ 90% on the synthetic corpus;
residual angle ≤ 0.5° on pages with |true angle| ≤ 10°.

## 9. Performance budgets and baseline

Reference machine: 13th Gen Intel Core i9-13900H, 14 cores / 20 threads, 15 GiB RAM,
Linux 6.x, RelWithDebInfo `-O2 -g -DNDEBUG`, MuPDF 1.27.0 vendored.

Baseline measured today with the scratch probe (12 MP synthetic page, 4000x3000):

| Operation | Time |
|---|---|
| resize to 2000 px proxy | 148 ms |
| process shadow+enhance at full 12 MP | 578 ms |
| process shadow+enhance at 2000 px | 127 ms |
| warp 12 MP (bilinear) | 512 ms |
| detect_regions 12 MP | 2.7 ms |
| write 10-page PDF (holds all pages) | 6461 ms |
| memory for 100 pages held at once | 4578 MiB |

Search benchmark (`jocasta-bench`): insert 100k docs 31 s, `invoice` 49 ms.

Targets for this work (from the brief, confirmed here): slider < 100 ms on a 2000 px
proxy; first preview < 300 ms; detection < 300 ms; shadow gain map < 150 ms;
full render < 1.5 s; 100-page batch under a 1.5 GB cap with linear core scaling; cancel
within 200 ms.

## 10. Risks

| Risk | Mitigation |
|---|---|
| Auto-page false positives on blank or desk-only images | confidence gate + "needs review" flag; detection never fails a page, it only declines |
| Guided filter cost on 100 MP inputs | fixed 1024 px working copy for estimation; tile the apply pass |
| Proxy/final disagreement (F7) | all estimation at fixed resolution; apply the resulting maps at full resolution; tolerance tests |
| Migration on user data | migration adds nullable columns only; tests run it on a copied DB; no destructive SQL |
| Existing uncommitted tree | branch created from the current tree; the unrelated modified files stay untouched |
| Windows path safety | PNG encode to memory + `ofstream` on `std::filesystem::path`; non-ASCII test |
| Stage cache memory growth | four entries per document, byte-budgeted, cleared on close |

## 11. Files to change

Phase 1: `core/db/migrations.cpp`, `core/db/repo.h`, `core/db/sqlite_repo.cpp`,
`core/app/library.{h,cpp}` (+ new `library_edit.cpp`), `core/api/jocasta_api.cpp`,
`include/jocasta_api.h`, `core/render/thumbs.cpp`, `core/imaging/{load,process}.cpp`,
`core/imaging/pyramid.*`, `core/jobs/parallel.*`, `core/edit/recipe_store.*`,
`ui/{main.c,screen_viewer.c,dialog_image_edit.c,ui.h}`, `tools/jocasta_cli.cpp`,
`tools/jocasta_bench.cpp`, `CMakeLists.txt`, tests.
Phase 2: `core/imaging/autopage.*`, tests, wizard/CLI wiring.
Phase 3: `core/imaging/shadow.*`, `modes.*`, tests, editor wiring.
Phase 4: `core/pdf/build_pdf.*` (streaming writer), wizard, CLI, tests.
Phase 5: `core/imaging/tools.*`, editor, tests.
Phase 6: profiling-driven, no API changes.

## 12. Assumptions to confirm at G0

1. Images only for in-place edits in Phases 1–5; PDFs remain read-only there.
2. "Bake in" is out of scope until Phase 7.
3. English plus Persian catalogs are updated for new UI strings; other locales inherit
   English.
4. The reference machine above is accepted for budget numbers.
