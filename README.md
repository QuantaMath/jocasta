# Jocasta

Desktop document manager: one library, content-addressed storage, full-text
search, a PDF and image viewer, classification rules, and storage control.

The core is C++20, the interface is C99 on top of CUI, and the two meet at a
plain C facade (`include/jocasta_api.h`). Data lives in SQLite with FTS5.

## Build

Requirements: CMake 3.20+, a C++20 compiler, a C99 compiler, SQLite3
development files. Everything else is vendored under `third_party/`.

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
```

Sanitizer build:

```
cmake -S . -B build-asan -DJOCASTA_SANITIZE=ON
cmake --build build-asan -j && ASAN_OPTIONS=detect_leaks=1 ./build-asan/jocasta_tests
```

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
the job to CUPS or writes the same composition to a PDF.

Options: destination printer with state and default marker, copies, sheet range
(`1-3,7`), paper (A4, A3, A5, Letter, Legal, custom mm), portrait/landscape,
fit/fill/100%/custom scale, 1–16 pages per sheet, margins, grayscale, duplex,
header and footer text with `{title} {date} {page} {pages} {printer}`, page
numbers, and a job title.

The preview renders the composed PDF itself, so the sheet on screen is the
sheet that prints. Printing uses the `lp` and `lpstat` commands; without CUPS
the dialog still exports PDF. `--send` in the CLI submits the job instead of
writing a file.

## Create a PDF from images

Select some images in the library and press **Create PDF** in the selection
bar to start from what is already imported: the wizard opens with those pages
loaded and the title, category and tags taken from the first one. Ctrl+Shift+P,
the library toolbar button, or the command palette start it empty instead.

Four steps:

1. **Images** — add files or a whole folder of images; drag the rows to set the
   page order.
2. **Process** — per page: rotate, autocrop, clear shadows, enhance contrast,
   strength, and a free cropper. **Apply to all pages** copies the setup.
3. **PDF** — A4, Letter, or a page per image aspect ratio, plus the margin.
4. **Organize** — title, category and tags.

The PDF is built in the background, imported like any other document (hash,
dedup, thumbnail, text) and filed under the chosen category and tags.

Headless:

```
./build/jocasta-cli <library> makepdf --images a.jpg,b.png [--rotate 90] [--autocrop]
                    [--enhance] [--shadow] [--strength 0.6] [--page a4|letter|image]
                    [--margin 10] [--category ID] [--tags a,b] [--title "Album"]
```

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
