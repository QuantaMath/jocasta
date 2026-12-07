# Review: image and PDF editing — crop, enhance, shadow removal, straighten page

Date: 2026-12-06
Reviewer: Grok
Scope: working tree at commit `cbf7812` with uncommitted changes
Method: code review of the image pipeline, facade, image editor, scan wizard, PDF writer,
and tests; full test suite run. No GUI session was driven for this review.

## Verdict

The raster editing core is compact and sensible. Rotation, region selection, auto-crop,
shadow flattening, enhancement, brightness and crop run in one explicit order, with
normalized coordinates and unit tests that pin the ordering down. The single-image editor
exposes every requested operation, including straighten page.

The two largest gaps are scope and delivery:

1. PDF editing of existing pages does not exist. PDFs can be rendered, printed, and
   created from images, but their pages cannot be rotated, cropped, enhanced, straight-
   ened, reordered or deleted.
2. Straighten page is available only in the single-image editor. The multi-page scan-to-
   PDF wizard and `jocasta-cli makepdf` do not expose it, even though the core and facade
   already support the page corners.

The main engineering risks are UI-thread preview work, unbounded page memory in the scan
job, self-intersecting page corners being accepted, and crop rectangles silently changing
meaning when auto-crop or "apply to all" changes the frame.

## What exists today

| Capability | Implementation | Exposed in | State |
|---|---|---|---|
| Decode JPEG/PNG/BMP/GIF/TGA/PSD/PNM/HDR | `core/imaging/load.cpp` (stb_image, Reinhard HDR) | viewer, scan wizard, image editor | Works |
| Decode TIFF/SVG/JPX and MuPDF formats | `load.cpp` `decode_with_mupdf` | same | Works |
| Rotate 0/90/180/270 | `rotate_image`, `process.cpp:255` | viewer (display only), editor, scan wizard | Works |
| Manual crop | `crop_region`, `process.cpp:230`; `cui_cropper_ex` | editor, scan wizard | Works |
| Auto-crop border | `autocrop_border`, `process.cpp:107` | editor, scan wizard | Works |
| Split one scan into regions | `detect_regions`, `core/imaging/detect.cpp` | scan wizard | Works |
| Enhance / auto-levels | `auto_levels`, `process.cpp:91` | editor, scan wizard | Works |
| Shadow removal (illumination flattening) | `flatten_lighting`, `process.cpp:45` | editor, scan wizard | Works |
| Brightness | `process.cpp:309` | editor only | Works |
| Separate enhance amount | `ops.enhance_strength` | editor only | Works |
| Straighten page (projective warp) | `warp_quad`, `process.cpp:159` | image editor only | Works manually |
| Save edit as new PNG document | `Library::save_image_edit`, `library.cpp:1404` | image editor | Works |
| Images to PDF | `write_image_pdf`, `core/pdf/build_pdf.cpp` | scan wizard, CLI | Works |
| Print/export composition to PDF | `write_pdf`, print path | print dialog | Works |
| Edit pages of an existing PDF | — | — | Missing |
| Viewer rotate persistence | `doc_tab.rotation` | viewer | Display only, lost on close |

## Pipeline behavior

`process_image` applies the enabled steps in this fixed order (`core/imaging/process.cpp:286`):

1. rotate
2. warp the page quad
3. crop the selected region
4. auto-crop the border
5. flatten lighting
6. auto-levels
7. brightness shift
8. crop

The order is deliberate and tested. Two consequences matter for the UI:

- The quad is interpreted in the rotated frame, and region/crop rectangles are normalized
  to the frame produced by the steps before them.
- Any change that alters the frame before the crop stage changes what an existing crop
  rectangle selects.

## Findings

### F1 — PDF page editing is missing (High)

Evidence: the facade has `jn_scan_to_pdf`, `jn_scan_to_pdf_ex`, `jn_print_export`,
`jn_view_*`, and `jn_save_image_edit`. `jn_save_image_edit` rejects non-images
(`core/api/jocasta_api.cpp:485`), and `Library::save_image_edit` requires `mime_is_image`
(`core/app/library.cpp:1409`). The viewer shows the Edit button only for `image/*`
(`ui/screen_viewer.c:248`). No API rotates, crops, enhances, reorders or deletes a PDF page.

Impact: scanned PDFs are the natural input for shadow removal and straighten, and they
cannot be cleaned in place. The scan wizard accepts image files only.

Recommendation: define the intended scope. If PDF cleanup is required, add a facade call
that rasterizes selected PDF pages through MuPDF, runs `process_image` on each page, and
writes a new PDF. Reuse the existing temp-file, dedup, ingest and event patterns. Add
tests that open the result with `PdfEngine` and compare page count and page size.

### F2 — Straighten page is absent from the batch scan path (High)

Evidence: `warp_quad` and the facade quad fields exist, and the image editor exposes a
corner view (`ui/dialog_image_edit.c:176-244, 371-387`). The scan wizard has no quad
controls (`ui/dialog_scan.c`), and `jocasta-cli makepdf` has no straighten flag
(`tools/jocasta_cli.cpp:266-310`). The image MIME editor is per document.

Impact: a user who photographs ten pages cannot straighten them in the scan workflow,
which is the workflow designed for phone photos. Applying straighten later means editing
each stored image individually and recreating the PDF.

Recommendation: add the same four-corner view to the scan wizard's Process step, keyed per
page. Add `--quad` or a repeatable `--corners` option to the CLI. Reuse
`edit_paint_warp`/`edit_corner_hit` logic rather than duplicating it.

### F3 — Preview work blocks the UI thread (High)

Evidence: `jn_scan_preview` decodes the full image synchronously
(`core/api/jocasta_api.cpp:414`), downscales it, then processes it (`:418-425`). The image
editor calls that blocking API from the draw path (`ui/dialog_image_edit.c:116-146`), and
runs it again after every widget change (`:417`). The preview side changes during a drag
but the full decode still happens first.

Impact: opening the editor on a large photo, or dragging a shadow/enhance slider, freezes
the window until decode plus processing finishes. A 100 MP image allocates and processes
hundreds of megabytes per preview. The scan wizard avoids repeating the call every frame
through an ops hash, but each accepted change still blocks once.

Recommendation: move preview generation to the job queue with a generation token, keep
only the latest request, and debounce slider changes. Alternatively decode once into a
cached working bitmap and process only that bitmap per preview, with the source path used
once. Show the existing "Preparing preview…" state while the first preview runs.

### F4 — Scan-to-PDF keeps every processed page in memory (High)

Evidence: `Library::scan_to_pdf` decodes and processes every page into
`std::vector<Bitmap> pages` before writing any PDF (`core/app/library.cpp:1287-1296`), then
passes the whole vector to `write_image_pdf` (`:1326-1333`). The request limit is 4096
pages (`core/api/jocasta_api.cpp:353`). A 12 MP page costs about 48 MB as RGBA; 100 pages
cost about 4.8 GB before PDF writing starts. A 50 MP page costs about 200 MB.

Recommendation: stream the writer. Add a `PdfWriter` helper that begins the document, then
accepts one processed `Bitmap` at a time. For `pdfs_per_page`, process and write one page
per iteration. This also allows releasing each page immediately after it is embedded.

### F5 — Self-intersecting page corners pass validation (Medium)

Evidence: `validate_ops` accepts a quad when its absolute shoelace area is at least `1e-4`
(`core/api/jocasta_api.cpp:297-307`). A crossed "bowtie" quad can have a non-zero signed
area and passes. Concrete example:

```
(0.0,0.0), (1.0,0.0), (0.2,1.0), (1.0,1.0)
signed area 0.2 -> accepted
edge cross signs: +1, -0.8, -0.8, +1
```

The editor clamps each corner to `[0,1]` but does not preserve corner order, so a user can
drag the bottom-right corner above the bottom-left corner and save.

Impact: `warp_quad` maps the unit square to a folded quadrilateral. The output is mirrored
or pinched, and the failure is silent.

Recommendation: reject any quad whose four consecutive edge cross products do not share a
sign (with a small epsilon), in both `validate_ops` and `warp_quad`. Add a facade test for
the example above and a core test that the bitmap is untouched on rejection.

### F6 — Crop and region rectangles survive frame changes (Medium)

Evidence: in the image editor, toggling "Auto-crop the border" changes `ops->autocrop` and
marks the preview dirty (`ui/dialog_image_edit.c:355-361`), but it does not clear the crop
and does not invalidate the cached crop-mode source texture. In crop mode the source is
built with the current auto-crop (`:94-98`), so the crop rectangle was measured on one
frame and is saved against another.

In the scan wizard, "Apply processing to all pages" copies rotation, auto-crop, enhance,
shadow and strength (`ui/dialog_scan.c:334-348`) but leaves each page's region and crop
untouched. Rotating a page that has a region changes that page's frame without rotating or
clearing the region. Auto-crop likewise changes the crop frame.

Impact: the saved output crops a different area than the preview showed. With regions from
"Split this scan", a rotated target page can select a different sheet entirely.

Recommendation: treat any frame-changing edit as invalidating crop and region. Clear the
crop (and region where appropriate) when auto-crop or rotation changes. For "apply to all",
compute the rotation delta per page and rotate each region/crop with `scan_rotate_rect`, or
skip pages whose frames differ and report that. In the editor, set the crop-mode source
dirty when auto-crop changes.

### F7 — Shadow preview and saved output can differ (Medium)

Evidence: `flatten_lighting` sets the blur radius to
`clamp(min(width,height)/40, 8, 80)` (`core/imaging/process.cpp:46`). Previews are
downscaled before processing (`core/api/jocasta_api.cpp:418-423`), so a 1200 px preview uses
a radius near 30 px while a 6000 px original is clamped to 80 px. The relative blur
footprint is about 2.5% of the short side in the preview and about 1.3% in the saved file.

Impact: the illumination estimate, and therefore the shadow correction, is not the same at
preview and full resolution. The user approves one look and saves another. The difference
is largest on high-resolution phone photos, exactly the target input.

Recommendation: make the working radius proportional to the image with no absolute clamp,
or run the shadow step at a fixed working resolution (for example a copy limited to 2000
px) and apply the resulting gain map to the full-resolution image. Add a test that
compares preview-scale and full-scale output within a tolerance.

### F8 — Edited images cannot be written on Windows paths outside the ANSI codepage (Medium)

Evidence: `write_png_file` calls `stbi_write_png(path.string().c_str(), ...)`
(`core/render/thumbs.cpp:46-49`). On Windows, `std::filesystem::path::string()` returns the
narrow native encoding, and `stbi_write_png` opens the file with a narrow `fopen`. The edit
temp file is created under the library root (`core/app/library.cpp:1431-1434`).

Impact: a library under a path with characters outside the active code page, for example a
Persian user name, fails at "Could not encode the edited image". The app already has
`path_to_utf8` for SQLite and MuPDF, and Persian is a supported locale, so this is a
realistic configuration.

Recommendation: encode to memory with `stbi_write_png_to_func` and write the bytes through
`std::ofstream` on an `std::filesystem::path` (or a wide-path wrapper). Apply the same
pattern anywhere `stbi_*` receives a path.

### F9 — EXIF orientation is ignored and metadata is dropped on save (Medium)

Evidence: the stb decode path calls `stbi_info` and `stbi_load` directly
(`core/imaging/load.cpp:200-216`), and `stb_image` does not apply EXIF orientation. No EXIF
parsing exists anywhere in `core`, `include` or `ui`. The save path writes a fresh PNG
(`library.cpp:1434`), so EXIF, XMP, ICC and the original date are lost.

Impact: portrait phone photos can open sideways and require manual rotation. The edited
copy loses the capture date and camera metadata that a document manager would use.

Recommendation: read the JPEG orientation tag during load and apply it after decode (or use
a decoder that does). Decide whether to preserve selected metadata in the edited copy; at
minimum, record the source document id, original date and a note that the copy is derived.

### F10 — Straighten drops alpha (Low)

Evidence: `warp_quad` samples only channels 0–2 and writes `p[3] = 255` for every output
pixel (`core/imaging/process.cpp:223`). Rotation and crop preserve alpha.

Impact: straightening a transparent PNG flattens it onto opaque black/white RGB values.
Photographed pages are opaque, so the common path is unaffected.

Recommendation: sample alpha like the color channels, or document that straighten is for
opaque page photos and disable it for images with transparency.

### F11 — Core `process_image` can mutate the bitmap before a late quad failure (Low)

Evidence: `process_image` validates only the region and crop rectangles up front
(`core/imaging/process.cpp:286-292`). It rotates the bitmap at `:294`, then calls
`warp_quad` at `:297`, which validates the quad and can fail. The facade validates first, so
API callers are protected; direct core callers are not.

Recommendation: validate the rotation and quad before any mutation, matching the existing
region/crop contract and its test ("invalid request leaves the bitmap untouched").

### F12 — Edit-save result handling is optimistic (Low)

Evidence: the editor closes the dialog as soon as the job is queued
(`ui/dialog_image_edit.c:404-415`). The shared ingest handler shows code 3 (duplicate) with
the success tone (`ui/main.c:46-48`, message from `library.cpp:1444-1446`).
`Library::save_image_edit` ignores failures from title, category and tag updates
(`library.cpp:1453-1457`).

Impact: a duplicate save is announced as success, a failed save loses the edit settings,
and metadata can silently fail to apply.

Recommendation: keep the dialog open until the terminal event, or preserve the ops so Retry
is possible. Map code 3 to an informational/warning tone. Check and report the metadata
update results as the scan path does.

### F13 — Viewer rotation is not carried into the editor (Low)

Evidence: the viewer stores rotation per tab (`ui/ui.h` `doc_tab.rotation`) and applies it
for display only. `dialog_open_image_edit` receives the document id and starts with
rotation 0. The Edit tooltip says "Crop, enhance and clear shadows" and omits straighten
(`ui/screen_viewer.c:249-251`).

Impact: a user who rotated the view and then clicks Edit sees the unrotated image, and the
saved copy does not include the view rotation. For PDFs, rotation is lost when the tab
closes.

Recommendation: pass the tab rotation into the editor as the initial `ops.rotation`, or
state that the editor starts from the stored original. Update the tooltip.

### F14 — PDF output has arbitrary physical size and no photo codec control (Low)

Evidence: `write_image_pdf` assumes 96 dpi (`core/pdf/build_pdf.cpp:17, 66-67, 87-90`).
In `PageSizing::image_size` mode a 300 dpi scan gets a page 3.125 times too large in each
dimension. The writer is opened with only the `compress` option (`:53`), with no image
quality or JPEG choice.

Impact: image-size PDFs have surprising physical dimensions, and photographic scans can
produce very large files because the embedded image is not tuned for lossy compression.

Recommendation: read the source DPI from EXIF/PNG/TIFF metadata when present, offer a
"source pixels at 300 dpi" default, and choose a lossy path for opaque photos when the user
accepts it.

### F15 — Straighten has no keyboard or automatic path (Low)

Evidence: the corner view handles pointer hit-testing and dragging only
(`ui/dialog_image_edit.c:184-244`). There is no keyboard handler for the four corners and
no automatic page-corner detector; `detect_regions` finds document boxes, not quads.

Impact: the feature is unusable without a pointing device, and every page needs four
manual drags.

Recommendation: add arrow-key nudging for the selected corner and a "detect corners"
action. A simple edge/Hough pass or the existing region boxes can seed the quad.

## Other observations

- The scan wizard defaults to `strength = 0.6` with enhance and shadow off
  (`ui/dialog_scan.c:90, 159`), while the image editor defaults to auto-clean on. Consider
  matching the defaults or explaining the difference.
- `scan_ops_hash` omits the quad, brightness and `enhance_strength`
  (`ui/dialog_scan.c:38-56`). The scan UI does not expose those fields today, so this is
  latent; add them before adding the controls.
- `jn_detect_regions` decodes and scans on the calling thread
  (`core/api/jocasta_api.cpp:447-465`). The header documents this, but a click on a large
  scan will still freeze the UI.
- `mime_is_image` lists AVIF/HEIC/JXL/EXR/DDS/QOI (`core/ingest/mime_sniff.cpp:268-273`),
  while decode relies on stb_image plus MuPDF. There is no explicit codec registration or
  test for those formats, so Edit can open such a document and then fail with "no decoder".
- The cropper initializes a default rectangle but does not report it as a change, so
  entering crop mode and pressing Save without dragging stores no crop. This is standard
  cropper behavior; a short hint would avoid confusion.

## Tests and verification

- Full suite: `./build/jocasta_tests` — 200 test cases, 4564 assertions, all passed on
  2026-12-06. The relevant subset (image, warp, crop, enhance, shadow, scan) passed 30 cases
  and 490 assertions.
- Covered by `tests/test_imaging.cpp`: rotation direction and dimensions; normalized crop;
  auto-crop; enhance stretching; shadow flattening; crop-after-auto-crop; enhance-then-crop
  equivalence; warp of an angled page; degenerate quad rejection; brightness clamping;
  separate enhance strength; non-finite rejection without mutation; region selection;
  region detection and ordering; PDF page counts and sizes.
- Covered by `tests/test_facade.cpp`: image-edit save as a new PNG with original untouched;
  invalid ops, missing document and non-image rejection; degenerate/out-of-range quad,
  brightness and enhance-strength validation; preview and detect argument validation;
  scan-to-PDF and one-document-per-page flows.
- Not covered: a valid non-trivial quad saved through the facade; a crossed quad; quad plus
  rotation plus crop ordering at the facade level; alpha preservation through warp;
  preview-versus-full-resolution shadow consistency; Windows non-ASCII save paths; scan job
  memory use; editor frame invalidation when auto-crop changes; PDF page editing because it
  does not exist.
- This review did not drive the GUI. UI findings come from reading the draw and event
  paths. The performance and memory claims are derived from the code and image sizes, not
  from a profiled session.

## Recommended order

1. Settle the PDF scope. If existing PDFs must be cleaned, add a rasterize → process →
   write-PDF path. If the product is image-only, state that in the UI and docs.
2. Move preview generation off the UI thread and stream scan PDF pages, so large inputs
   stay responsive and bounded.
3. Add straighten to the scan wizard and CLI, and reject crossed quads.
4. Invalidate crop and region when the frame changes; fix "apply to all" rotation.
5. Make shadow correction scale-consistent, and fix Windows path handling for PNG writes.
6. Add EXIF orientation and metadata handling.
7. Polish the result handling: duplicate tone, dialog lifetime, metadata warnings, keyboard
   corner editing, tooltip copy.
