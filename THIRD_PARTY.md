# Third-party software

Jocasta keeps its dependency set small. Every entry states where it is used and
its license. The library is vendored under `third_party/` so a build needs no
network access; versions are pinned.

| Component | Version | Where | License |
| --- | --- | --- | --- |
| CUI | 1.5.0 | `third_party/cui` (window, widgets, canvas, fonts, renderers) | MIT |
| MuPDF | 1.27.0 | `third_party/mupdf` (PDF rendering and text) | **AGPL-3.0** |
| gumbo | 0.13.0 | `third_party/mupdf/lib/libgumbo.so.3` (MuPDF HTML/EPUB parser dependency) | Apache-2.0 |
| SQLite | 3.46.1 (system) | Metadata, FTS5 and trigram search | Public domain |
| doctest | 2.4.11 | `third_party/doctest` (tests) | MIT |
| stb_image, stb_image_write | 2.30 / 1.16 | `third_party/stb` (image decode, PNG thumbnails) | Public domain or MIT |
| OpenCV core, imgproc, imgcodecs | 4.10 (system) | Page detection, perspective warp, Lab colour (auto-edit) | Apache-2.0 |
| Leptonica | 1.86 (system) | `pixFindSkew` deskew, background normalisation, Sauvola/Otsu (auto-edit) | Apache-2.0 |
| libjpeg-turbo | system | Reduced-scale JPEG decode, reached through OpenCV imgcodecs (MuPDF bundles its own v90) | IJG / BSD-3-Clause |
| Inter, Geist, Geist Mono | CUI subsets | Embedded by CUI | SIL Open Font License 1.1 |
| Lucide icons | CUI subset | Embedded by CUI | ISC |
| Unicode data | 17.0.0 | Embedded by CUI | Unicode License V3 |

License texts: `third_party/cui/LICENSE`, `third_party/cui/licenses/`,
`third_party/mupdf/licenses/COPYRIGHT`, `third_party/gumbo/COPYRIGHT`.

## MuPDF is AGPL

MuPDF is strong copyleft. This build links the Ubuntu `libmupdf` shared library.
Fine for private use and for the source-available project you are reading. **Before
distributing Jocasta to others, switch the PDF engine to PDFium (BSD-style) or
comply with the AGPL for the whole combined work.** The code confines MuPDF to
`core/render/pdf_engine.cpp` behind `IViewEngine`, so the swap is contained.

## Build-time-only

CMake, Ninja, GCC/Clang and the system X11 development headers are build tools,
not shipped inside the application.

OpenCV and Leptonica are found by CMake at configure time. On Linux that is
`libopencv-dev` and `libleptonica-dev`, or `-DJOCASTA_OPENCV_ROOT=` /
`-DJOCASTA_LEPTONICA_ROOT=` for a local prefix. On Windows (MSYS2) they come
from pkg-config as `opencv5` and `lept`, because MSYS2 ships OpenCV 5 with its
headers under `include/opencv5`. The build fails loudly when either is missing;
nothing else in the app depends on them.
