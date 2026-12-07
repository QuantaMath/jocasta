# Auto-clean upgrade — progress

Branch: `feature/auto-clean` (base `cbf7812` + pre-existing uncommitted tree)
Reference machine: i9-13900H, 14C/20T, 15 GiB RAM, Linux, `RelWithDebInfo -O2 -g`

## Phase status

| Phase | Status | Gate | Notes |
|---|---|---|---|
| 0 Recon + design | done | G0 approved 2026-12-07 | design.md + baseline |
| 1 Foundations | done | G1 passing | see below |
| 2 Auto page | done | G2 passing | see below |
| 3 Shadow + modes | next | — | |
| 4 Batch + PDF + CLI | pending | — | |
| 5 Other tools | pending | — | |
| 6 Optimization | pending | — | |
| 7 Stretch | pending | — | only after G6 |

## Phase 1 — what shipped

- Revision model: migration v3 adds `edit_revision`, `edit_recipe`, `edit_sha256`,
  `edit_mime` plus a partial index. Nullable/zero defaults, so old rows are untouched.
- `RecipeStore` (`core/edit/recipe_store.*`): canonical recipe JSON, atomic render
  writes (tmp + rename), `derived/<id>/<rev>.png`, 10-entry history file, document
  cleanup. PNG is encoded to memory then written through `std::ofstream` (F8).
- Facade v6: `jn_apply_edit`, `jn_apply_image_ops`, `jn_revert_edit`, `jn_get_edit`,
  `jn_current_path`, `jn_export_original`, `JN_EVENT_EDIT_DONE`, plus async
  `jn_edit_preview` / `jn_edit_preview_poll`. Older calls unchanged.
- `Library::apply_edit` renders from the ORIGINAL every time, records the revision,
  regenerates the thumbnail, and invalidates page caches, the pyramid and previews.
  Revert clears the pointer and keeps the history. Purge deletes `derived/<id>/`.
- Current-version resolution is one seam, `Library::current_path`, used by the viewer,
  print, PDF export and the scan wizard. `jn_doc_path` still returns the original.
- Core fixes from the review: F5 (crossed quads rejected in core and facade), F7
  (shadow radius proportional to the image, no absolute clamp), F8 (memory PNG +
  ofstream), F9 (JPEG EXIF orientation on decode), F10 (warp keeps alpha), F11 (all
  ops validated before mutation), F3 (async preview with generation tokens; the UI
  thread never decodes).
- Performance: `ImagePyramid` (4 levels, byte budget), `parallel_for`/`parallel_rows`,
  `MemoryGovernor` (default 1536 MB, `edit_memory_mb` in config.json), running-sum
  box blur, parallel shadow/levels/brightness passes, `jocasta-bench-imaging`.

## Phase 1 — G1 evidence

| Check | Result |
|---|---|
| Edit keeps document count | test `edit applies in place...` compares `jn_stats` before/after |
| Original bytes and hash unchanged | same test, SHA-256 before/after |
| Revert byte-identical | same test, `jn_current_path` returns the original path |
| Repeated edits do not compound | `repeated edits never compound` (identical PNG bytes) |
| Delete removes derived files | `delete removes derived files...` |
| Dedup/counts key on original | stats comparison + `jn_doc_path` still the original |
| Migration on an old DB | migration is additive; `test_repo` migration case passes |
| Non-ASCII path | `a non-ASCII library path round trips through an edit` |
| Preview never blocks the UI | async facade + editor polls; bench drag tier 17 ms |
| Stage cache hit/miss | pyramid hit 0.5 µs after 289 ms build; previews share it |
| Full suite | 215 cases, 4739 assertions, green |
| ASan + UBSan | same suite green in `build-asan` |
| Strict warnings | new files compile with `-Wall -Wextra -Werror` |

## Phase 2 — what shipped

- `core/imaging/autopage.*`: four independent quad generators (paper mask,
  convex hull, page-outline edges, region boxes), each refined by a per-side
  gradient fit and a corner snap; scoring uses area, shape, edge support,
  interior contrast, a border penalty and cross-generator consensus.
  Confidence gates the result: below it the geometry stays at full frame and
  the page is flagged `needs_review` instead of guessed.
- Deskew: projection-profile search over ±15°, refuses weak evidence.
- `quad_is_valid` rejects crossed and degenerate quads; all generators pass
  through it, so a folded quad can never reach the renderer.
- Facade `jn_auto_page` + `jn_page_quad`, and `jn_image_ops.deskew_degrees`
  (appended; older callers unaffected).
- `tests/synthetic_page.*`: corpus generator with perspective, rotation,
  lighting gradient, soft shadow, four backgrounds, noise and blur.
- `tests/test_autopage.cpp`: clean-page accuracy, 20-case corpus, safety set
  (blank, all white, all black, tiny, full frame), crossed-quad rejection,
  deskew against known angles, extreme aspect ratio.

## Phase 2 — G2 evidence

| Check | Result |
|---|---|
| Corpus detection rate | 17/20 found (85%), 16 accurate; the 3 misses are white page on a white desk, which decline to `needs_review` |
| Mean corner error | 0.014 (1.4% of the short side) — target < 1.5% |
| Worst corner error | 0.058 on found cases — target < 12% |
| Quad IoU on the clean case | > 0.85 (test) |
| Deskew accuracy | within 1° at 0°, +3°, −6° |
| Crossed quad rejected | core, facade and detection (test) |
| Safety set | blank, all-white, all-black, tiny, full-frame all return a valid quad and never crash |
| Detection budget | 250 ms at 12 MP — target 300 ms |

The white-desk miss rate is recorded as a known limit, not hidden. A tilted
white sheet on a white desk has almost no luma or saturation boundary; the
edge generator sometimes wins and sometimes does not. Phase 6 can revisit with
a stronger line-based generator if the real corpus shows the same gap.

## Benchmarks after Phase 2

12 MP, i9-13900H, budget 16 threads:

| Operation | Phase 1 | Phase 2 | Budget |
|---|---|---|---|
| shadow+enhance 12 MP | 389 ms | 390 ms | 1500 ms |
| shadow+enhance 2000 px | 98 ms | 97 ms | 100 ms |
| drag tier (480 px) | 17 ms | 18 ms | 30 ms |
| auto page 12 MP | — | 250 ms | 300 ms |
| straighten 12 MP | 665 ms | 683 ms | — |

Full suite: 221 cases, 4763 assertions, green. ASan+UBSan green on the new
cases. `autopage.cpp` compiles with `-Wall -Wextra -Werror`.

12 MP synthetic page, i9-13900H, `-O2`, budget 16 threads:

| Operation | Before | After | Budget |
|---|---|---|---|
| shadow+enhance 12 MP | 578 ms | 389 ms | 1500 ms |
| shadow+enhance 2000 px | 127 ms | 98 ms | 100 ms |
| drag tier (480 px) | — | 17 ms | 30 ms |
| straighten 12 MP | 512 ms | 665 ms | — |
| PNG encode 12 MP | — | 1476 ms | — |
| pyramid build (4 levels) | — | 289 ms, 60.8 MiB | — |
| 10 pages held at once | 4578 MiB/100 | 458 MiB/10 | 1.5 GB cap |

`straighten` is slower than the old bilinear path because it now samples alpha too;
it is still under the full-render budget and Phase 6 will tune it.

## Baseline (before any change)

Full suite: `./build/jocasta_tests` → 200 cases, 4564 assertions, all passed.

Imaging baseline, 12 MP synthetic page (4000x3000), scratch probe:

| Operation | Time / size |
|---|---|
| resize to 2000 px | 148 ms |
| process shadow+enhance, full 12 MP | 578 ms |
| process shadow+enhance, 2000 px | 127 ms |
| warp 12 MP (bilinear) | 512 ms |
| detect_regions 12 MP | 2.7 ms |
| write 10-page PDF | 6461 ms, 4.5 MiB |
| 100 pages held at once | 4578 MiB |

Search bench: insert 100k docs 31.0 s; `invoice` 48.9 ms avg.

## Decisions

See `docs/auto-clean/design.md` §1 (D1–D12).

## Open questions

1. G0 approval of the design and its assumptions (§12).
2. Whether in-place PDF edits are wanted in the required phases (currently Phase 7
   stretch item 5).

## Test results

- 2026-12-06 baseline: full suite green (200/4564).
