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
preview, the PDF export and the CUPS submission, so the three cannot drift:
the preview rasterizes the composed PDF rather than drawing a second time.

Options: CUPS destination with state and default marker, copies, sheet range,
paper (A4/A3/A5/Letter/Legal/custom), orientation, fit/fill/100%/custom scale,
N-up (1, 2, 4, 6, 9, 16), margins, grayscale, duplex, header/footer templates
(`{title} {date} {page} {pages} {printer}`), page numbers, job title.

`core/print/layout.cpp` is pure sheet arithmetic; `core/print/composer.cpp`
runs MuPDF once per source, places pages, draws chrome, and writes the PDF;
`core/print/cups.cpp` parses `lpstat` and builds `lp` arguments. The facade
exposes `jn_print_defaults`, `jn_printers`, `jn_print_preview`,
`jn_print_preview_page`, `jn_print_start` and `jn_print_export`, plus the
`JN_EVENT_PRINT_PROGRESS` and `JN_EVENT_PRINT_DONE` events.

`jocasta-cli print` writes a PDF or sends it with `--send`; `printers` lists
destinations.

Deviations: the preview is one sheet at a time at 110 dpi, with async arrival
driven by frame wakeups. Export uses the native save dialog. Duplex is passed
to the driver; the exported PDF stays single-sided. CUPS is reached through
`lp`/`lpstat`, so there is no libcups dependency and no job status tracking
beyond submission.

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

## Test runs

```
$ ./build/jocasta_tests
[doctest] test cases:  70 |  70 passed | 0 failed | 0 skipped
[doctest] assertions: 516 | 516 passed | 0 failed
[doctest] Status: SUCCESS!

$ cmake --build build-asan -j8 && ASAN_OPTIONS=detect_leaks=1 ./build-asan/jocasta_tests
[doctest] test cases:  70 |  70 passed | 0 failed | 0 skipped
[doctest] assertions: 516 | 516 passed | 0 failed
[doctest] Status: SUCCESS!
```

## Known gaps

- Drag and drop from a file manager is unverified; Xvfb has no drag source.
- Duplicates smart view is missing; the counter is kept in `meta`.
- Tag autocomplete uses the plain text field, not `cui_tag_input`.
- Windows and macOS builds are untested; the vendored MuPDF binary is Linux.
- Scan-only PDFs need OCR, which is not built.
- The scan wizard adds one image per file-dialog pick, or a whole folder; the
  native dialog is single-select.
- Print dialog verification ran on Xvfb with a stub `lp`/`lpstat`; a real print
  on hardware is unverified.
