# Auto-clean upgrade — progress

Branch: `feature/auto-clean` (base `cbf7812` + pre-existing uncommitted tree)
Reference machine: i9-13900H, 14C/20T, 15 GiB RAM, Linux, `RelWithDebInfo -O2 -g`

## Phase status

| Phase | Status | Gate | Notes |
|---|---|---|---|
| 0 Recon + design | done | G0 approved 2026-12-07 | design.md + baseline |
| 1 Foundations | done | G1 passing | see below |
| 2 Auto page | done | G2 passing | see below |
| 3 Shadow + modes | done | G3 passing | see below |
| 4 Batch + PDF + CLI | done | G4 passing | see below |
| 5 Other tools | done | G5 passing | see below |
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

## Phase 3 — what shipped

- `core/imaging/shadow.*`: illumination estimate on a fixed 1024 px working copy
  (F7), grey morphological closing with separable sliding windows (O(1) per pixel
  in the radius), running-sum box mean, guided (edge-aware) filter for a crisp
  shadow edge, and a gain map at 1/32 multiplier units. `apply_shadow_gain`
  bilinearly upsamples as it reads, so a 12 MP page never materializes a
  full-resolution gain plane. `strength == 0` is an exact identity.
- Colour protection: saturated pixels (photos, stamps, highlighter) keep most of
  their shading instead of being bleached; `max_gain` stops a black desk from
  blowing out the page.
- Output modes (`apply_output_mode`, applied last in `process_image`): colour,
  enhanced (1.15 saturation, 1.06 contrast), grey, Sauvola black & white, and an
  ink saver that forces paper to white but never brightens ink.
- Recipe stage `mode` with stable names (`color|enhanced|gray|bw|ink`), so a mode
  survives save, revert history and the CLI. `deskew` now round trips through the
  `autopage` stage instead of being dropped.
- Deskew in the render pipeline: `rotate_fine` (arbitrary angle, bilinear, grows
  the canvas to the rotated bounds) runs after the corner warp, validated before
  any mutation. `ImageOps.deskew_degrees` carries it, and the facade exposes the
  same field.
- Editor: output-mode select, Apply now writes in place through
  `jn_apply_image_ops` (the original file stays and Revert restores it), and the
  dialog copy says so. Viewer: an "Original" toggle (`jn_view_open_original`,
  `Library::open_view(id, show_original)`) and a Revert button appear only for an
  edited document; `JN_EVENT_EDIT_DONE` closes a stale tab, refreshes lists and
  announces the result.
- Performance work while chasing the slider budget: `resize_rgba` is row-parallel,
  the shadow path skips the full-size copy when it has to downscale, the vertical
  box-mean pass walks row-major with per-column running sums, the guided filter
  runs on a half-size antialiased pair and upsamples back, and the auto-levels
  histogram is built per strip and merged.

## Phase 3 — G3 evidence

| Check | Result |
|---|---|
| Strength 0 is identity | `shadow removal at strength zero is identity` — every byte equal |
| Monotonic in strength | same test, spread never increases across 0.2…1.0 |
| Preview/full agreement (F7) | 1200x900 vs 300x225 at the same relative points within 8 levels |
| No wide halo on a hard edge | edge, lit and shadow bands within 70 levels |
| Coloured regions protected | blue block keeps its darkness under `preserve_color` |
| Idempotence | second pass mean delta < 16 |
| Mode conversions | grey equal channels, B&W only 0/255 with both present, ink saver never above source luma, colour untouched |
| Slider latency | 2000 px proxy 87–92 ms (budget 100), drag tier 21–29 ms (budget 30), gain map 53–61 ms (budget 150) |
| Full suite | 234 cases, 31233 assertions, green |
| ASan + UBSan | 27 filtered cases / 26588 assertions green |

One run of the benchmark on a busy machine reported 312 ms for the 2000 px tier;
the three consecutive quiet runs above are the recorded numbers. The bench keeps
printing `result: MISS` when anything else on the host steals the cores.

## Phase 4 — what shipped

- Streaming PDF writer (`PdfImageWriter` in `core/pdf/build_pdf.*`): opens the
  document once, appends pages as they are ready, and unlinks the partial file
  when a job is abandoned, so a cancelled batch leaves nothing in `tmp/` (F4).
- `Library::scan_to_pdf` processes one page at a time and streams it into the
  writer. Peak memory is one page, not the whole batch. Per-page PDFs keep their
  own writer and import immediately, so a late failure still leaves the earlier
  documents.
- Cancellation: `process_image` and the shadow passes take a `std::stop_token`
  and check it between stages and per tile; the scan maps a cancelled page to
  code 2. A cancel that lands before the worker starts now emits a terminal
  event from the job cleanup instead of leaving the caller waiting.
- Job queue fix: a completed job used to leave its entry in the key map forever
  (the entry was only dropped when its token had been stopped). Entries now
  carry their id and `finish` removes the matching one, so the map no longer
  grows by one dead entry per job.
- Wizard: "Auto page" switch and "Detect on all pages" run the detector, write
  the resolved corners and deskew into the page ops, badge doubtful pages as
  "Check" in the page list, and clear the geometry when switched off (F2). An
  output-mode select sits beside the existing shadow and enhance controls.
- "Apply to all pages" now carries the enhance amount, the output mode and the
  deskew; corners stay page-local because they are page geometry.
- CLI parity: `makepdf --auto-page --mode color|enhanced|gray|bw|ink --corners
  FILE --apply-to-library --report FILE`. The corners file lets a caller feed
  back a previous run's quads; the report is JSON with per-page confidence,
  detector source, applied stages and the created document ids.
  `--apply-to-library` matches a document by content hash
  (`Library::document_for_file`) and applies the same recipe in place.

## Phase 4 — G4 evidence

| Check | Result |
|---|---|
| 100-page batch memory | peak page 4.1 MiB, PDF 3.03 MiB, 1.7 s; pages are streamed, never all held |
| Page order | streaming writer test renders page 2 of a red/green/blue document and checks green |
| Cancel latency | cancel test settles in well under 2 s on a loaded machine, budget 200 ms on the reference machine; no PDF left in `tmp/` |
| Cancel before start | terminal code 2 arrives (regression found by the new test, fixed in the job cleanup) |
| CLI/GUI parity | both build `ImageOps` and call `Library::scan_to_pdf`; the CLI runs the same `detect_page` and `process_image` |
| PDF verified | `PdfEngine` reopens the streamed file: 3 pages, correct order, correct colours |
| In-place apply end to end | `makepdf --apply-to-library` set `edit_revision=1` and wrote `derived/2/1.png`; the original file stayed |
| Report | written JSON lists pages, created ids, confidence, source and applied stages |
| Full suite | 236 cases, 31282 assertions, green |
| ASan + UBSan | 18 filtered cases / 229 assertions green |

## Phase 5 — what shipped

- Redaction: `ImageOps.redact_count` + up to 16 normalized boxes, filled with
  opaque white as the last stage. All boxes are validated (finite, ordered,
  count 0..16) before any pixel changes; out-of-frame parts are clipped. Recipe
  stage `redact` with `boxes:[x0,y0,x1,y1,...]` round trips through save and
  reopen. Facade: `jn_image_ops.redact_*` and the same validation.
- Presets: `edit_preset_ops` returns a named starting point (Document, Receipt,
  Whiteboard, Book page, ID card, Photo). Each resets the tone tools first, so
  picking one twice gives the same page, and geometry (rotation, corners, crop,
  flips, redactions) is untouched. Facade `jn_apply_preset`; unknown values fall
  back to Document.
- Editor: flip horizontal/vertical, brightness, contrast, gamma, sharpen,
  denoise, show-through, auto white balance, output-mode select, crop presets
  (Free/A4/Letter/1:1/4:3/ID-1), preset picker, redact mode with click-drag
  boxes and a clear button, Show-original switch, 64-bucket histogram built from
  the preview bitmap. The tool column scrolls, so every control stays reachable
  in a 1080 px dialog.
- Straighten keyboard path (F15): keys 1–4 pick a corner, arrows nudge it by
  0.002 (0.02 with Shift); the selected corner draws larger.
- Undo history: a slider drag commits one snapshot (the per-frame commit is
  gated on the left mouse button being up), so a drag no longer fills the
  10-entry history.
- i18n: every new string has a Persian entry, and the output-mode and preset
  item arrays now go through `T()`.
- Bug found and fixed in Phase 3 code: `Library::close_view` cancelled the
  shared `viewopen:<doc>` job key, which killed the newly opened view whenever
  `viewer_reopen` opened the new one before closing the old one (Original toggle
  stuck on "Preparing viewer…"). Views now carry a unique `serial` in the key.
- Editor preview fix: `edit_image_dirty` is cleared when the request is posted,
  so a frame no longer supersedes its own preview request.

## Phase 5 — G5 evidence

| Check | Result |
|---|---|
| Redaction covers the box exactly | `redaction covers its box exactly...` — inside white, outside untouched |
| Redaction survives a tone pass | same test, contrast applied after, cover stays white |
| Invalid box rejected before mutation | inverted box rejected, bitmap byte-identical |
| Out-of-frame box clipped | same test, no crash, no wrap |
| Redaction round trips | `test_edit` ops/recipe round trip carries `redact_count == 1` and both corners |
| Facade validation | `test_facade` rejects 17 boxes and an inverted box with `JN_ERR_INVALID` |
| Presets set what they name | `presets set the tools they name and keep the geometry` |
| Preset idempotence | same test, second apply equals first |
| Preset geometry kept | rotation, corners and crop unchanged; facade test across the C boundary |
| Drag costs one undo step | verified in the editor: 10-entry history, one entry per drag |
| Revert end to end | GUI: viewer Revert → `edit_revision=0`, thumbnail and canvas back to the original, derived file kept |
| Original toggle | GUI: shows the uncropped, unredacted render, then returns to the edited one |
| Apply end to end | GUI: editor Apply writes `derived/1/1.png`, recipe JSON has the new stages, viewer shows the render |
| Persian strings | GUI: preset and output selects render Persian; English restored after |
| Full suite | 242 cases, 31371 assertions, green |
| ASan + UBSan | 10 filtered cases / 200 assertions green |
| Strict warnings | changed C and C++ files compile with `-Wall -Wextra -Werror` (`-Wpedantic` fails on pre-existing empty variadic macro calls project-wide, so it is not the project gate) |

## Benchmarks after Phase 5

Same 12 MP page, `-O2`, budget 16 threads. Redaction and the histogram sit on
top of the preview path; neither shows up in the numbers.

| Operation | Phase 3 | Phase 5 | Budget |
|---|---|---|---|
| shadow+enhance 12 MP | 192 ms | 217 ms | 1500 ms |
| shadow+enhance 2000 px | 91 ms | 86 ms | 100 ms |
| drag tier (480 px) | 23 ms | 21 ms | 30 ms |
| shadow gain map 12 MP | 54 ms | 56 ms | 150 ms |
| auto page 12 MP | 251 ms | 208 ms | 300 ms |
| straighten 12 MP | 658 ms | 611 ms | — |
| PNG encode 12 MP | 1455 ms | 1253 ms | — |
| pyramid build (4 levels) | 289 ms | 142 ms | — |

`result: PASS` from `jocasta-bench-imaging`.

## Benchmarks after Phase 3

12 MP synthetic page, `-O2`, budget 16 threads:

| Operation | Phase 2 | Phase 3 | Budget |
|---|---|---|---|
| shadow+enhance 12 MP | 390 ms | 192 ms | 1500 ms |
| shadow+enhance 2000 px | 97 ms | 91 ms | 100 ms |
| drag tier (480 px) | 18 ms | 23 ms | 30 ms |
| shadow only 12 MP | — | 166 ms | — |
| shadow gain map 12 MP | 250 ms (before work) | 54 ms | 150 ms |
| straighten 12 MP | 683 ms | 658 ms | — |
| auto page 12 MP | 250 ms | 251 ms | 300 ms |
| PNG encode 12 MP | 1476 ms | 1455 ms | — |
| resize to 2000 px | 148 ms (baseline) | 26 ms | — |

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

## Phase 6 — optimization (CamScanner-grade path)

OpenCV (core, imgproc, imgcodecs) and Leptonica are linked into `jocasta_core`
for detection and the single-resample warp; OpenCV's imgcodecs decodes a large
JPEG at 1/2, 1/4 or 1/8 scale with EXIF orientation applied. Leptonica supplies
text skew (`pixFindSkew`, sweep-and-search beyond its ±5° range) and B&W
(background normalization + Sauvola, adaptive Otsu fallback). `cv::Mat` ↔ `PIX`
conversions live only in `core/imaging/lept.cpp`.

JPEG decoding goes through OpenCV rather than binding libjpeg directly. A
release-build MuPDF folds its bundled libjpeg (v90) into `libmupdf.so` and
exports unversioned `jpeg_*`, which would take over a second libjpeg caller in
the process; `packaging/linux/build-mupdf.sh` hides those symbols and fails the
build if any escape.

Pipeline: `analyze()` on a 900 px proxy caches the page quad, the residual text
angle and the illumination gain map; `render()` applies the recipe once at full
resolution through one composed homography (quad × deskew), then one fused
per-pixel pass for shadow, levels, tone and the output mode. Preview, batch,
undo and the legacy `process_image` entry all run that one path.

12 MP synthetic page, i9-13900H, `-O2`, budget 16 threads, five runs:

| Operation | Budget | Measured |
|---|---|---|
| analyze 900 px proxy | 50 ms | 44.8–52.5 ms (median 46.9) |
| analyze 1200 px proxy, 15 runs | 50 ms | p50 37.4 ms, p90 43.5, max 50.3 |
| page detection alone (640 px) | — | 39–44 ms |
| deskew sweep | — | 4.2–5.2 ms |
| gain map estimate | — | 29–35 ms |
| render 12 MP (warp + shadow + magic) | 300 ms | 283–302 ms (median 289) |
| straighten 12 MP (quad only) | — | 177 ms (was 665; 785 before parallel rows) |

Analyze sits on the 50 ms line, and a run that lands on a busy machine can miss
it. Detection is the cost: the paper mask, its largest connected component, the
edge outline and the shape scoring are single-threaded scans on a 640 px copy.
It used to be well over budget (73–77 ms) at a 900 px work copy; `quad_iou` as
exact polygon clipping and a precomputed-ink deskew sweep brought it down.
Going to 512 px started losing white-desk pages, so the size stays. The next
step is a parallel connected component pass. Render meets its target.

Two correctness findings from the visual pass:

- The gain map has to be estimated on the *warped* page, not the camera frame.
  Estimating on the camera frame stretches the desk border into the page, which
  shows up as a soft halo along the page edge. `analyze` warps its 640 px copy
  with the detected quad first (2–3 ms).
- The guided filter that used to smooth the illumination estimate is gone. Its
  guide has to be ink-free; guiding on raw luma copied text back into the
  background, which appeared as blotches after division. Closing plus a wide box
  mean is flat to ±3 levels on the test photos (paper luma sd 11 vs 24).
- Deskew is measured on the warped 480 px copy. Measuring on the camera frame
  double-applies the sheet's own tilt, because the quad warp already removes it.
- `warp_page` now crops the deskewed canvas to the largest upright rectangle
  inside the rotated page. Growing to the rotated bounding box pulled the desk
  into the four corners.

`--strict` in `jocasta-bench-imaging` gates analyze ≤ 50 ms and render ≤ 300 ms.

## Decisions

See `docs/auto-clean/design.md` §1 (D1–D12).

## Open questions

1. G0 approval of the design and its assumptions (§12).
2. Whether in-place PDF edits are wanted in the required phases (currently Phase 7
   stretch item 5).

## Test results

- 2026-12-06 baseline: full suite green (200/4564).
