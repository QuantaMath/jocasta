# Changelog and milestone report

Each milestone below records what shipped, the tests run, and deviations from
`docs/spec.md`. Measured on Linux x86-64, SQLite 3.46.1, RelWithDebInfo.

## M0 Spike

`docs/spike-findings.md` answers all eight questions. CUI builds from the
vendored copy, canvas textures display PDF pages, the timer-based wakeup works
for worker events, C99 and C++20 link in one project, MuPDF renders page 1 in
3.4 ms at 100% and 3.1 ms at 200%, drop API confirmed, Turkish text renders.

Deviation: CUI is vendored under `third_party/cui` instead of fetched with
`FetchContent`, so the build works offline. MuPDF 1.27 (AGPL) is vendored the
same way; see `THIRD_PARTY.md`.

## M1 Core and ingest

Library creation, migrations, SHA-256 content store with crash-safe stage and
commit, duplicate detection, MIME sniffing, text extraction, rule hook. Tests:
`test_blob_store`, `test_repo`, `test_ingest`, `test_facade`. CLI harness:

```
./build/jocasta-cli /tmp/lib import tests/data
```

## M2 UI shell and list

Three-pane library: sidebar, data grid, preview pane, dropzone and native file
dialog import with progress, pagination, inline metadata. Verified with Xvfb
screenshots and XTest input.

## M3 Viewer

PDF and image viewer: async render, page cache, zoom, fit width/page, rotation,
continuous mode, page strip, copy page text, find in page. A page render is
cancelled by key when the user scrolls or zooms.

## M4 Organization

Category tree, tags, single and bulk edit, trash and restore, audit log, undo
toasts.

Deviation: category drag-to-move is not implemented; the category select in the
edit dialog and the sidebar cover the same operation. Bulk edit does not push
an undo entry.

## M5 Search

FTS5 unicode61 plus trigram name search, query syntax, Turkish folding,
snippets, filters, async worker execution. Benchmark at 100,000 documents:

| Query | avg ms |
| --- | --- |
| `invoice` | 44.7 |
| `budget report` | 36.0 |
| `"budget report"` | 5.2 |
| `invoice -meeting` | 39.0 |
| `tag:Finance` | 19.5 |
| `type:pdf` | 7.9 |
| `size:>1mb` | 3.2 |
| `before:2026-01-01` (empty) | 46.9 |
| `u999` | 0.17 |
| `zebr` | 0.14 |
| `budget` (38% of docs) | 57.9 |
| list page | 1.1 |

Insert: 23–31 s for 100,000 documents (3,200–4,300 docs/s).

Ending searches under target: every listed query is under 50 ms except a
single word present in 38% of the corpus. FTS5 must rank every match to order
by bm25; that query spends 39 ms inside the virtual table. Result totals are
capped at 10,000 (`jn_result_total_capped`) so a common word does not pay a
full count. Search runs on its own warm read connection, so point reads on the
UI thread are never blocked by a long query.

## M6 Thumbnails and grid

Background thumbnail generation on import, thumbnail grid, scroll over 10,000
items.

## M7 Storage control

Trash and purge with confirmation, integrity check (missing, orphan, size and
hash mismatch, optional full rehash), storage dashboard with charts and tag
facets, backup via `VACUUM INTO`, rules manager with dry-run preview, audit
dialog.

Settings has a **Library folder** row with a folder picker and Open button that
switches the running app to another library (the previous one is left untouched
on disk), and a **Documents folder** row that moves originals, staging and
trash to another volume while `library.db` and thumbnails stay in the library.
The choice is stored as `files_dir` in `config.json` and applies on the next
start; existing documents are not moved. `jn_library_root`, `jn_files_root` and
`jn_switch_library` expose the same through the C facade.

Deviation: changing the documents folder after documents exist leaves the old
originals in place; a move or re-link migration is not built.

## M8 Polish and packaging

Command palette, shortcuts help, settings dialog, theme toggle, error toasts.

Selection: every list row and grid card has a checkbox; clicking a row replaces
the selection, Ctrl/Super-click toggles one, Shift-click extends from the
anchor, and the header checkbox selects the page. The footer shows the count
with Print, Edit, Trash and Clear actions; Delete trashes the whole selection
and Undo restores every document in it.

Deviation: installers are not built. The tree ships a portable build
(`cmake --build build`, run `./build/jocasta <library>`); `README.md` covers
the runtime layout. CI configuration files are not included; the sanitizer
build is a local CMake option (`-DJOCASTA_SANITIZE=ON`).

## M9 Printing

Print dialog with a live sheet preview, reached from Ctrl+P, the viewer
toolbar, the selection bar, and the command palette. One `SheetPlan` feeds the
preview, the PDF export and the printer submission, so the three cannot drift:
the preview rasterizes the composed PDF rather than drawing a second time.

Options: destination with state and default marker, copies, sheet range,
paper (A4/A3/A5/Letter/Legal/custom), orientation, fit/fill/100%/custom scale,
N-up (1, 2, 4, 6, 9, 16), margins, grayscale, duplex, header/footer templates
(`{title} {date} {page} {pages} {printer}`), page numbers, job title.

`core/print/layout.cpp` is pure sheet arithmetic; `core/print/composer.cpp`
runs MuPDF once per source, places pages, draws chrome, and writes the PDF;
`core/print/cups.cpp` parses `lpstat` and builds `lp` arguments, and
`core/print/win_print.cpp` enumerates the Windows spooler and draws each
composed sheet onto a GDI printer DC. The facade
exposes `jn_print_defaults`, `jn_printers`, `jn_print_preview`,
`jn_print_preview_page`, `jn_print_start` and `jn_print_export`, plus the
`JN_EVENT_PRINT_PROGRESS` and `JN_EVENT_PRINT_DONE` events.

`jocasta-cli print` writes a PDF or sends it with `--send`; `printers` lists
destinations.

Deviations: the preview is one sheet at a time at 110 dpi, with async arrival
driven by frame wakeups. Export uses the native save dialog. Duplex is passed
to the driver; the exported PDF stays single-sided. Linux reaches CUPS through
`lp`/`lpstat`, so there is no libcups dependency. Windows lists destinations
with `EnumPrintersW` and renders each sheet to a printer DC through GDI, so
paper and duplex come from the printer driver rather than the dialog. Neither
path tracks job status beyond submission.

## M10 Scan to PDF

A four-step wizard turns photos and scans into a filed PDF: Images, Process,
PDF, Organize. It opens from the library toolbar (**Create PDF**), Ctrl+Shift+P
and the command palette.

1. Images: add one file per pick, or every JPEG/PNG/BMP/TIFF/WebP in a folder.
   The list is drag-reorderable and each row can be removed; page numbers show
   the final order.
2. Process, per page: rotate left/right/180, autocrop the paper border, clear
   uneven lighting, enhance contrast and strength (0–1), plus a free cropper
   (`cui_cropper_ex`) over the processed page. **Apply to all pages** copies
   the active page's settings. The preview is the real processed bitmap.
3. PDF: A4, Letter, or each page at the image's own aspect ratio, and the
   margin for the fixed sizes.
4. Organize: title, category and comma-separated tags.

`core/imaging/process.cpp` is pure image math (rotation, normalized crop,
border autocrop, box-blur illumination flattening, percentile auto-levels);
`core/imaging/load.cpp` decodes through stb_image; `core/pdf/build_pdf.cpp`
writes one image per page with MuPDF's document writer, compositing alpha on
white. `Library::scan_to_pdf` runs on the job queue, emits
`JN_EVENT_SCAN_PROGRESS` per page and `JN_EVENT_SCAN_DONE` with the new
document id, writes into `tmp/` first, then imports through the normal ingest
path so hashing, dedup, thumbnails and text extraction all apply, and finally
sets the title, category and tags.

The facade adds `jn_scan_to_pdf` and `jn_scan_preview` with `jn_image_ops`,
`jn_pdf_options` and `jn_scan_page`. `jocasta-cli makepdf` runs the same path
headless:

```
jocasta-cli <library> makepdf --images a.jpg,b.png [--rotate 90] [--autocrop]
                  [--enhance] [--shadow] [--strength F] [--page a4|letter|image]
                  [--margin MM] [--category ID] [--tags a,b] [--title TEXT]
```

Selecting images in the library and pressing **Create PDF** in the selection
bar opens the wizard with those documents already loaded, in result order, and
prefills the title, category and tags from the first one. `jn_doc_path`
resolves a document's stored original so the wizard reads the files the
library already holds. Non-images in the selection are skipped with a count in
the toast.

Verified on Xvfb: three images through all four steps with shadow and contrast
on, a cropper drag, category "Scans" and tag `scansarchive`; the new PDF
appeared in the library and under the category, and opened as 3 pages. A second
run started from Ctrl+A on three imported images, listed them by title, and
produced a 3-page PDF named after the first selection.

## M11 Split a scan into pages

One photo or flatbed scan can hold several sheets. `core/imaging/detect.cpp`
finds them: it isometrically downsamples to 320 px, measures the border ring
for the desk or lid colour, thresholds against it, dilates once to close JPEG
pin holes, takes four-way connected components, merges boxes within 1.5% of a
box, and returns the survivors in a stable reading order (top-to-bottom bands,
left to right inside a band, same-column rows ascending by y).

Three guards keep ordinary pages from being shredded. When the border colour
covers most of the frame the scan is paper-filled: the mask is inverted so the
page itself is the content, and large ink blocks or text are not reported as
separate documents. A single component covering more than 85% of the frame is
the whole image. A page full of wide graphics, table rows or other ink blocks
can still produce several components, so candidates must cover at least 2% of
the frame and have a width-to-height ratio between 0.12 and 2.0 to count as
sheets; if fewer than two survive, the page stays whole. Sheets that touch the
frame edges are still reported as sheets, and only a real gap separates them,
so a sheet's width is never mistaken for the narrow desk strip between two
sheets.

`ImageOps` gained a `region` rect that is applied after rotation. The pipeline
order is rotate, region, autocrop, clear_shadow, enhance, crop: the cleaning
steps work on the selected piece and crop runs last, so the wizard cropper's
normalized rectangle maps onto the cleaned preview it was drawn on. Non-finite
rectangles are rejected with `invalid_argument` before the bitmap is touched.

Wizard: the Process step has **Split this scan** and an **Edge sensitivity**
slider. A split that finds fewer than two sheets is refused and the page stays
whole; the pieces otherwise replace the active page in reading order, each
carrying the source path plus its own region, rotation and crop, and **Clear
split** restores the unsplit original. **Apply to all pages** copies rotation,
autocrop, clear_shadow, enhance and strength only; region and crop stay local
to the page they were drawn on. The PDF step has **One PDF per page**: with it
off the pieces become one multi-page PDF, with it on each piece is imported as
its own document and pages already in the library are skipped as duplicates.

Facade (API version 2): `JN_API_VERSION` is 2. `jn_image_ops` appends the four
`region_*` fields after the crop fields, so version 1 initializers and call
sites keep working. `jn_scan_to_pdf` keeps its original nine arguments and
behaves as `jn_scan_to_pdf_ex` with `pdfs_per_page` 0;
`jn_scan_to_pdf_ex(..., generation, pdfs_per_page)` puts the new flag after
`generation`. `jn_detect_regions` zeroes `*count` on entry, rejects a
non-finite sensitivity, clamps finite values to 0..1, truncates at `cap` and is
blocking; it always returns at least one region.

Event contract: `scan_progress` totals pages + batches. A success emits one
`scan_done` per created document with code 0, `current` 1..N, `total` N and a
summary message. A failure or cancellation after some documents were created
reports those documents first with `total = created + 1`, then one terminal
event with code 1/2, `document_id` 0 and `current == total == created`. A scan
whose pages all duplicate emits a single code 3 event with current = total = 0.
Every exit checkpoints the database, temporaries are named with pid, generation
and a random token under `files_root/tmp/`, config is read through a snapshot,
and exceptions become terminal events.

An identical piece is a duplicate; the import loop skips it and keeps the rest
of the pages instead of failing the whole batch.

CLI: `--split` runs the detector with the library's megapixel limit and applies
regions only when it finds at least two; `--sensitivity` sets the threshold.
`--rotate` must be a multiple of 90. Numeric options parse strictly (finite, in
range; a missing or option-like value exits 2). `--per-page` writes one
document per page and skips duplicates. The command collects every `scan_done`
event, prints every created id and the terminal message; an all-duplicate scan
exits 0, an error or cancellation exits 1.

Tests: `test_imaging` covers crop-after-autocrop (40x40, not 80x80),
enhance-then-crop, non-finite rejection, paper-filled pages, edge-touching
sheets, reading order, sensitivity, extreme aspect and 1x1. `test_facade` covers
`jn_scan_to_pdf_ex` two-document creation plus the validation and truncation
rules. `test_library` covers per-page titles and events, duplicate mixes,
all-duplicate code 3, and partial failure with temp cleanup.

Verified on Xvfb: a 900×1200 photo of two sheets, opened from the selection bar,
split into Page 1 (dark) and Page 2 (maroon), then filed twice — with **One PDF
per page** as "scan two 1" and "scan two 2" (two one-page A4 PDFs whose page
middles measure RGB 18/18/18 and 60/18/18), and without it as one PDF.
`jocasta-cli --split` produces the same two pages headless.

## Test runs

```
$ ./build/jocasta_tests
[doctest] test cases:  89 |  89 passed | 0 failed | 0 skipped
[doctest] assertions: 724 | 724 passed | 0 failed
[doctest] Status: SUCCESS!

$ cmake --build build-asan -j8 && ASAN_OPTIONS=detect_leaks=1 ./build-asan/jocasta_tests
[doctest] test cases:  89 |  89 passed | 0 failed | 0 skipped
[doctest] assertions: 724 | 724 passed | 0 failed
[doctest] Status: SUCCESS!
```

## M12 Continuous integration and release packaging

`.github/workflows/ci.yml` builds and tests Linux (including ASAN/UBSAN) and
Windows (MSYS2 UCRT64) on every push and pull request. `release.yml` builds an
AppImage and an NSIS installer on a `v*` tag and attaches both to the GitHub
release; `workflow_dispatch` builds the same artifacts without publishing.

The vendored MuPDF library was built on this development machine and requires
its glibc, so CI compiles MuPDF 1.27.0 from source with the runner toolchain
(`packaging/linux/build-mupdf.sh`) and links against that prefix. The AppImage is
built on Ubuntu 22.04 to keep the glibc floor low. Ubuntu 22.04's SQLite 3.37
predates FTS5 `contentless_delete`, so the AppImage also builds SQLite 3.46.1
with FTS5 (`packaging/linux/build-sqlite.sh`) and links it statically. The
Windows build uses the MSYS2 `libmupdf` package, bundles the runtime DLLs with
`packaging/windows/collect-dlls.sh`, and NSIS writes the installer.

## M13 Multi-select facets and the Windows crash

Filtering accepts any number of categories and tags. Ids are stored as lists
(`jn_search_filter` / `jn_search_filtered`); a document matches when it carries
any selected category (descendants included) or any selected tag, and the two
facets are ANDed. Category and tag popovers gained a search field, Select all
and Clear; the sidebar sets one id and clears the other facet. Facet checkboxes
stretch to the popover width so the whole row is clickable, and `pad_y` spaces
the rows.

Fixed: deleting a category crashed the app. The Persian catalog carried
`٪d` (U+066A) in the two delete-dialog strings, so `snprintf` read the document
count as a `char *`. Both entries use `%d`, and `test_i18n` now fails when a
translation drops a printf conversion.

Other fixes in this release: rule evaluation skips text rules at import when no
text exists yet, and a timed-out rule pass leaves the import unclassified;
PDF deadlines are polled by the rendering thread instead of a watchdog thread
writing MuPDF's cookie; page text extraction reports cancellation and size caps
as incomplete instead of a valid short body; edit and revert jobs are ordered by
a per-document epoch so a stale job cannot publish over a newer one; page-cache
keys include the editor/original view; print previews use unique temp names.

Verified: 273 test cases / 89626 assertions pass in `build` and `build-asan`.
On Xvfb with the library locale set to `fa`, deleting a category renders
"1 سند به «بدون دسته» منتقل می‌شود", removes the row, moves documents to
Uncategorized, and leaves the process running; a parent with two children
promotes both to root. Removing a file from a category (context menu → Category
→ Uncategorized) clears `category_id` without a crash.

## M14 Undo a category move and print on Windows

Moving a document out of a category had no way back: the context menu, drag to
the sidebar and the bulk dialog changed `category_id` and only notified. Those
three paths now keep the previous category per document and offer **Undo** on
the toast. A per-document list covers a batch, documents whose category did not
change are skipped, and re-assigning the current category records nothing, so
an entry always has something to restore. `app_push_undo_categories` and
`app_restore_ids` are the two seams. Deleting a category still promotes its
documents with no undo; the category row no longer exists to return to.

Printing worked only where CUPS was installed: `core/print/cups.cpp` ran
`lpstat` and `lp`, so the Windows dialog listed no destinations and every job
failed after composing. `core/print/win_print.cpp` adds a Windows backend:
`EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, level 2)` lists
the spooler with offline, paused and error states, `GetDefaultPrinterW` marks
the default, and `Library::print_start` renders each composed sheet into a
`CreateDCW("WINSPOOL", …)` printer DC through `StretchDIBits`. `cups.cpp`
dispatches on `_WIN32`, so the POSIX path is unchanged and the C facade,
dialog and CLI need no branch. Paper, duplex and grayscale come from the
printer driver and the composed PDF; the dialog no longer names CUPS.

Verified: 273 test cases / 89628 assertions pass in `build` and `build-asan`.
On Xvfb with the library locale set to `fa`, one document moves Work →
uncategorized and Undo returns it, three documents move and Undo restores
`[1,1,None]` from `[1,1,1]`, and re-assigning the current category leaves no
undo entry. CI run 48899188152 passes on Linux and on Windows, where the new
backend compiles and `jocasta_tests.exe` passes. A print on Windows hardware is
unverified.

## M15 Tag rename and delete, a placed tab back arrow, a tag picker

Tags were create-only: the sidebar listed them and nothing could correct a
typo or retire one. `IDocumentRepo::rename_tag` and `delete_tag` already
existed but had no path out, so `Library::rename_tag`, `jn_rename_tag` and
API version 9 expose them. Rename re-normalizes the display name, rejects a
collision with another tag and reindexes every document carrying it, so the
FTS tags column follows. Delete relies on the `document_tags` cascade, leaves
the documents and their files alone, and lets the `rules.add_tag_id` foreign
key null out any rule that added the tag. The sidebar's tag rows gained the
right-click menu the category rows already had, with a dialog pair that
reports how many documents lose the tag and states that nothing is deleted.

Tabs had an `X` at the end of each label. The arrow that replaces it can sit
ahead of the tab, ahead of **Library** or ahead of **Command**, chosen in
Settings and stored as `back_pos` in the view prefs alongside the other
layout choices.

The viewer's metadata panel took tags only by typing. A dropdown of the
existing tags now appends to the same CSV the tag input shows, so one buffer
stays the source of truth and a pick cannot duplicate a tag that normalizes
to one already present.

Verified: 274 test cases / 89674 assertions pass. `test_repo` covers deleting
a tag (documents and their other tags survive, the tag list shrinks, `tag:`
search finds the kept tag and not the dropped one); `test_facade` covers
`jn_rename_tag` rejecting a collision with `JN_ERR_EXISTS`, renaming,
the document's tag text following, and a delete clearing it. `test_view_prefs`
covers `back_pos` defaulting to 0, round-tripping and clamping to 2. The
dialogs themselves were not driven in a live window in this environment: the
full link needs OpenCV development headers, which this machine lacks.

## Known gaps

- Drag and drop from a file manager is unverified; Xvfb has no drag source.
- Duplicates smart view is missing; the counter is kept in `meta`.
- Tag autocomplete uses the plain text field, not `cui_tag_input`.
- macOS builds are untested; Windows builds and runs the test suite in CI.
- The vendored MuPDF binary under `third_party/mupdf/lib` is Linux-only and
  needs a recent glibc; release builds use the source-built library instead.
- Scan-only PDFs need OCR, which is not built.
- The scan wizard adds one image per file-dialog pick, or a whole folder; the
  native dialog is single-select.
- Print dialog verification ran on Xvfb with a stub `lp`/`lpstat`; a real print
  on hardware is unverified. The Windows backend is compiled and tested by CI
  only; it has not printed on a real Windows machine.
