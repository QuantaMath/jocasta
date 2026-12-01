# M0 spike findings

Version 1.1 · 30 November 2026 · Linux (Ubuntu, GCC 15.2, CMake 4.2, Xvfb)

The spec asks nine questions. Each answer below was checked by building and
running code. Commands and observed output are included.

## Environment

```text
$ gcc --version | head -1
gcc (Ubuntu 15.2.0-16ubuntu1) 15.2.0
$ cmake --version | head -1
cmake version 4.2.3
$ pkg-config --modversion sqlite3
3.46.1
```

CUI 1.5.0 and MuPDF 1.27.0 are vendored under `third_party/`. The Ubuntu MuPDF
package (`libmupdf27.0`, 74 MB shared library) was extracted to
`third_party/mupdf/{include,lib}`. `libgumbo.so.3` is kept beside it and linked
directly so the loader finds it through the executable's RUNPATH.

## 1. CUI builds with CMake and its examples run

`third_party/cui` is built with `add_subdirectory` (`CUI_BUILD_EXAMPLES=OFF`).
For the spike the full upstream clone was built separately:

```text
$ cmake -S /tmp/cui-probe -B /tmp/cui-examples -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCUI_BUILD_EXAMPLES=ON -DCUI_BUILD_TESTS=OFF
$ cmake --build /tmp/cui-examples -j 8
[92/92] Linking C executable examples/gallery
$ CUI_SCREENSHOT=/tmp/cui-hello.png CUI_SCREENSHOT_FRAMES=20 xvfb-run -a /tmp/cui-examples/examples/hello
cui: saved /tmp/cui-hello.png
$ CUI_SCREENSHOT=/tmp/cui-notes.png CUI_SCREENSHOT_FRAMES=20 xvfb-run -a /tmp/cui-examples/examples/notes
cui: saved /tmp/cui-notes.png
```

`hello` (16,715 bytes PNG) and `notes` (77,897 bytes PNG) both rendered.

## 2. Drawing a bitmap on a CUI canvas

CUI has first-class textures. No vertex plumbing is required:

```c
cui_texture tex = cui_image_create(ui, w, h, rgba_pixels);  /* RGBA8 */
cui_image(ui, tex, .width = CUI_FILL, .height = CUI_PX(220));
cui_image_update(ui, tex, x, y, w, h, pixels, stride);      /* partial update */
cui_image_destroy(ui, tex);
```

Inside a paint callback (custom canvas) the same texture is drawn with:

```c
cui_draw_image(ui, tex, dest_rect, (cui_rect){0, 0, 1, 1}, CUI_CORNERS(0), white);
```

Spike evidence: a generated 128×96 RGBA gradient/checker was displayed through
`cui_image_create`; the screenshot's colored bounding box was `(24,132)-(404,416)`,
matching the requested 384×288 point area. The viewer uses the same path for a
300×400 PDF page and a 64×48 PNG. Scaling and panning are implemented on top of a
canvas (`cui_canvas` + `cui_draw_image`) with zoom/pan state; wheel input is taken
with `cui_wheel_region` / `cui_wheel_take`.

## 3. Waking the event-driven UI loop from a worker

`cui_request_redraw(ui)` only sets `ui->animating`; it is **not** safe to call
from a worker (it writes to `cui_ctx`). CUI's frame loop sleeps in `select()` until
input or the next wakeup. `cui_request_wakeup(ui, seconds)` is the public timer,
also UI-thread only.

Chosen mechanism: the UI posts a short wakeup while any background work is
outstanding, and polls the facade once per frame:

```c
if (state.importing || jn_pending_jobs(lib) > 0 || state.ntab > 0)
    cui_request_wakeup(ui, 0.05f);
/* each frame */
jn_poll_events(lib, events, 48, &count);
```

With no work, the loop sleeps indefinitely (0% CPU). While work is pending it
polls at 20 Hz. This is enough for thumbnail/text/render completion and keeps all
CUI calls on the UI thread.

Spike evidence: a worker incremented a tick counter every 100 ms; the screenshot
taken at frame 40 showed `worker ticks: 6 / 20`, i.e. the UI redrew from worker
state without input.

## 4. C99 UI + C++20 core in one CMake project

Yes. The top-level `CMakeLists.txt` sets `CXX_STANDARD 20`, `C_STANDARD 99` and
builds one `jocasta_core` static library (C++) and one `jocasta` executable
(C99). The facade header has `extern "C"` guards and is included by both the C
UI and the C++ implementation. The C++ test binary includes the same header.

```text
$ cmake --build build --target jocasta
[100%] Built target jocasta
$ file build/jocasta | cut -d, -f1-2
build/jocasta: ELF 64-bit LSB pie executable
```

## 5. PDF page rendering with MuPDF

`PdfEngine` renders through a draw device into an RGB pixmap, then converts to
RGBA. A 5-page test PDF (595×842) measured with `/tmp/mupdf_test.c`:

```text
pages=5
scale 100: 595x842 render 3.4 ms
scale 200: 1190x1684 render 3.1 ms
```

Cold cache includes page loading; both runs are after opening the document.
`PdfEngine` enforces a 40 MP per-page cap, a watchdog that sets `fz_cookie.abort`
after 10 s, and converts MuPDF exceptions into per-document errors. Text
extraction uses `fz_new_stext_page_from_page`; search uses `fz_search_page`
(quads → rectangles for highlights).

In the real viewer the PDF opened at fit-page 139% and the screenshot OCR read
`Jocasta invoice 42` and `Türkçe: Çağrı ışık İstanbul` from the page.

## 6. File drop

CUI provides a dropzone and the raw drop list:

```c
int n = cui_dropzone(ui, "import-zone", .title = "Drop files to import", .height = 200);
if (n > 0) for (int i = 0; i < n; i++) paths[i] = cui_dropped_file(ui, i);
/* or outside a dropzone: */
int n = cui_dropped_file_count(ui);
```

The UI imports the returned paths. A native picker fallback is
`cui_app_file_dialog`. The X11 backend implements XDND (`XdndEnter`,
`XdndDrop`, URI list conversion). The spike ran headless with Xvfb, which has no
drag source, so the drop path was not exercised end-to-end. The click-to-browse
path was used for imports; CLI import covers the same ingest pipeline.

## 7. UTF-8 Turkish text

CUI's embedded Inter subset covers Latin Extended-A. The spike displayed
`Türkçe: ç ğ ı İ ö ş ü — İstanbul`; OCR of the screenshot returned
`Tirkge: ¢ 9116 5 i —istanbul` at the small size (OCR confuses the glyphs), while
the PDF viewer screenshot at larger size read the line recognizably. Search
folding is unit-tested separately:

```text
$ ./build/jocasta_tests -tc="fold*"
[doctest] test cases: 4 | 4 passed
```

## 8. Component APIs used

Exact CUI functions (all called in `ui/`):

- Sidebar: `cui_nav_item`, `cui_nav_section`, `cui_scroll` (box scroll).
- List: `cui_data_grid_begin_ex`, `cui_data_grid_row`, `cui_data_grid_cell_text`,
  `cui_data_grid_end`; thumbnail grid uses `cui_card_begin`/`cui_card_end`.
- Tree: `cui_tree_table_begin_ex`, `cui_tree_table_row`, `cui_tree_cell`
  (categories are currently flattened into nav items; see deviations).
- Filter/search: `cui_search`, `cui_chip`, `cui_select`, `cui_filter_bar` is not
  used yet.
- Tag input: `cui_input` with a comma-separated hint; `cui_tag_input` is
  available but not wired into autocomplete.
- Split/sidebar/tabs: `cui_row`/`cui_column`, `cui_split_begin` (API confirmed,
  fixed panes used), `cui_button` tab strip, `cui_tabs` available.
- Dialogs/toasts/palette: `cui_dialog_begin`/`cui_dialog_end`,
  `cui_dialog_footer_begin`, `cui_toast_ex`, `cui_toast_action_clicked`,
  `cui_command_palette`.
- Viewer: `cui_canvas` + `cui_draw_image` + `cui_draw_rect`,
  `cui_image_viewer_ex` (available; custom canvas used for PDF pages),
  `cui_wheel_region`, `cui_wheel_take`, `cui_dpi_scale`.
- Storage: `cui_bar_chart`, `cui_donut_chart`, `cui_metric`, `cui_alert`.

## 9. C++20 toolchain

All required features compile with GCC 15.2:

```text
$ g++ -std=c++20 cxx20check.cpp -o cxx20check && ./cxx20check
3 4 ok
```

The test used `std::format`, `std::span`, `std::jthread` with `std::stop_token`
and `std::filesystem`. No fallback was needed. The core also uses `std::jthread`
for the worker pool and `std::stop_token` for cancelable renders.

## Consequences for the design

- The UI can draw async-rendered pages in a custom canvas; no fallback path is
  needed.
- Wakeups are timer-based while work is pending. If CUI later exposes a
  thread-safe wake event, replace `cui_request_wakeup(ui, 0.05f)` with it.
- The PDF engine is contained behind `IViewEngine`; switching to PDFium before
  distribution is a single-file change plus a CMake target.
- Drop support exists but needs a manual test on a desktop with a file manager
  before M2 is called complete.
