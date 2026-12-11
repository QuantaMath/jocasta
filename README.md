# Jocasta

[![CI](https://github.com/QuantaMath/jocasta/actions/workflows/ci.yml/badge.svg)](https://github.com/QuantaMath/jocasta/actions/workflows/ci.yml)

Desktop document manager: one library, content-addressed storage, full-text
search, a PDF and image viewer, classification rules, and storage control.

The core is C++20, the interface is C99 on top of CUI, and the two meet at a
plain C facade (`include/jocasta_api.h`). Data lives in SQLite with FTS5.

## Download

- Linux: [Jocasta-x86_64.AppImage](https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-x86_64.AppImage) — `chmod +x` and run.
- Windows: [Jocasta-Setup.exe](https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-Setup.exe).
- Checksums: [SHA256SUMS](https://github.com/QuantaMath/jocasta/releases/latest/download/SHA256SUMS).
- Every release: [github.com/QuantaMath/jocasta/releases](https://github.com/QuantaMath/jocasta/releases).

## Build

Requirements: CMake 3.20+, a C++20 compiler, a C99 compiler, SQLite3, OpenCV
(core, imgproc, imgcodecs) and Leptonica development files. CUI, stb and doctest
are vendored under `third_party/`; Linux uses the vendored MuPDF, Windows uses
the MSYS2 `libmupdf` package, and release builds compile MuPDF from source.

```
sudo apt install libsqlite3-dev libopencv-dev libleptonica-dev libx11-dev libxext-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
```

Sanitizer build:

```
cmake -S . -B build-asan -DJOCASTA_SANITIZE=ON
cmake --build build-asan -j && ASAN_OPTIONS=detect_leaks=1 ./build-asan/jocasta_tests
```

Windows (MSYS2 UCRT64; MuPDF comes from the package manager):

```
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,sqlite3,libmupdf,opencv,leptonica}
cmake -S . -B build-win -G Ninja
cmake --build build-win -j
./build-win/jocasta_tests.exe
```

## Packaging

`packaging/linux/build-appimage.sh` builds MuPDF and a static FTS5 SQLite with
the host toolchain, then packs `Jocasta-<version>-x86_64.AppImage`; building on
the oldest supported runner keeps the glibc requirement low. The Windows
installer is built from an MSYS2 UCRT64 tree with NSIS:

```
bash packaging/windows/collect-dlls.sh build-release/jocasta.exe dist-win
bash packaging/windows/build-installer.sh 0.1.0 dist-win .
```

GitHub Actions runs CI on every push and pull request. A `v*` tag builds both
packages and attaches them to a GitHub release; `workflow_dispatch` builds the
same artifacts without publishing. Cut a release with
`./scripts/release.sh 0.2.0`; [RELEASING.md](RELEASING.md) describes the flow.
MuPDF is AGPL-3.0, so distributed binaries carry that license; see
`THIRD_PARTY.md`.

## Run

```
./build/jocasta /path/to/library
```

The library directory is created on first use and holds `library.db`,
`files/`, `thumbs/`, `trash/`, and `config.json`. Without an argument the app
reads `JOCASTA_LIBRARY`.

Settings (Ctrl+,) can point the app at another library folder and move the
stored documents to a different disk. The documents folder is saved as
`files_dir` in `config.json`; an empty value keeps originals under the library
folder, and the change takes effect on the next start.

Headless commands:

```
./build/jocasta-cli /path/to/library import ~/Documents
./build/jocasta-cli /path/to/library search 'tag:Finance type:pdf'
./build/jocasta-cli /path/to/library stats
./build/jocasta-cli /path/to/library integrity --hash
./build/jocasta-cli /path/to/library printers
./build/jocasta-cli /path/to/library print --ids 1,2 --pdf out.pdf [--paper a4] [--landscape]
                                        [--nup 2] [--range 1-3] [--gray]
                                        [--duplex long|short] [--copies 2]
                                        [--printer NAME] [--header TEXT] [--footer TEXT]
                                        [--page-numbers] [--margin MM] [--title TEXT]
                                        [--send]
```

## Printing

Ctrl+P, the viewer toolbar, the selection bar, or the command palette opens the
print dialog. It composes sheets, shows a live preview of each sheet, and sends
the job to a printer or writes the same composition to a PDF.

Options: destination printer with state and default marker, copies, sheet range
(`1-3,7`), paper (A4, A3, A5, Letter, Legal, custom mm), portrait/landscape,
fit/fill/100%/custom scale, 1–16 pages per sheet, margins, grayscale, duplex,
header and footer text with `{title} {date} {page} {pages} {printer}`, page
numbers, and a job title.

The preview renders the composed PDF itself, so the sheet on screen is the
sheet that prints. Printing uses `lp` and `lpstat` on Linux; without CUPS the
dialog still exports PDF. On Windows the spooler lists destinations and each
composed sheet is drawn onto a GDI printer DC at the driver's resolution, so
paper and duplex come from the printer driver. `--send` in the CLI submits the
job instead of writing a file.

## Create a PDF from images

Select some images in the library and press **Create PDF** in the selection
bar to start from what is already imported: the wizard opens with those pages
loaded and the title, category and tags taken from the first one. Ctrl+Shift+P,
the library toolbar button, or the command palette start it empty instead.

Four steps:

1. **Images** — add files or a whole folder of images; drag the rows to set the
   page order.
2. **Process** — per page: rotate, autocrop, clear shadows, enhance contrast,
   strength, and a free cropper. The steps always run in that order, with the
   crop last, so the cropper's rectangle maps onto the cleaned preview.
   **Apply to all pages** copies rotation, autocrop, clear shadows, enhance and
   strength; the region and crop stay local to the page they were drawn on.
   **Split this scan** cuts one photo that holds several sheets into one page
   per sheet, using the edge sensitivity slider; the pieces replace the
   original in the list and can be rotated and cropped independently.
   **Clear split** removes the region from the current page; the pieces already
   added stay in the list.
   A split that finds fewer than two sheets is refused:
   the page is left whole, and a paper-filled single page stays one document
   instead of becoming an ink block. Sheets that touch the frame edges are
   still separated.
3. **PDF** — A4, Letter, or a page per image aspect ratio, plus the margin.
   **One PDF per page** files every page as its own document instead of one
   multi-page PDF; pages that already exist in the library are skipped as
   duplicates rather than failing the run.
4. **Organize** — title, category and tags.

The PDF is built in the background, imported like any other document (hash,
dedup, thumbnail, text) and filed under the chosen category and tags.

Headless:

```
./build/jocasta-cli <library> makepdf --images a.jpg,b.png [--rotate 90] [--autocrop]
                    [--enhance] [--shadow] [--strength 0.6] [--page a4|letter|image]
                    [--split] [--sensitivity 0.5] [--per-page]
                    [--margin 10] [--category ID] [--tags a,b] [--title "Album"]
```

`--split` runs the same detector on each input before building, so one photo of
two sheets becomes two pages; a page where the detector finds fewer than two
sheets is kept whole. `--per-page` writes one document per page and skips pages
that already exist in the library.

## Test and benchmark

```
./build/jocasta_tests
./build/jocasta-bench 100000
```

The benchmark generates a synthetic 100,000-document library, checkpoints it,
and prints average and worst times per query. `docs/changelog.md` records the
last numbers.

## Layout

```
include/jocasta_api.h   C facade, the only header the UI includes
core/                   C++20 core: db, storage, ingest, search, rules, render, jobs
ui/                     C99 CUI application
tools/                  CLI and benchmark
tests/                  doctest suite
docs/                   specification, architecture, spike findings, changelog
third_party/            vendored CUI, MuPDF, stb, doctest
```

See `docs/architecture.md` for the seams and the LAN roadmap, and
`THIRD_PARTY.md` for licenses. MuPDF is AGPL; the library must be replaced
with a permissive PDF engine before distributing binaries.
