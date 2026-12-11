cmake_minimum_required(VERSION 3.20)

project(jocasta VERSION 0.6.1 LANGUAGES C CXX)

# In an MSYS2 shell this points CMake at the chosen MINGW_PREFIX (/ucrt64).
if(DEFINED ENV{MINGW_PREFIX})
    list(APPEND CMAKE_PREFIX_PATH "$ENV{MINGW_PREFIX}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(JOCASTA_BUILD_TESTS "Build the core test suite" ON)
option(JOCASTA_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

if(JOCASTA_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

# CUI is vendored (MIT). Vendoring keeps the build reproducible without network
# access; the version is CUI 1.5.0.
set(CUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CUI_WITH_APP ON CACHE BOOL "" FORCE)
set(CUI_STB_IMAGE ON CACHE BOOL "" FORCE)
set(CUI_IMAGE_ALL_FORMATS ON CACHE BOOL "" FORCE)   # BMP and GIF previews
set(CUI_TEXT_SHAPING ON CACHE BOOL "" FORCE)        # Persian/Arabic joining
add_subdirectory(third_party/cui EXCLUDE_FROM_ALL)

set(JOCASTA_SQLITE_ROOT "" CACHE PATH "SQLite prefix with include/ and lib/ (Linux release builds)")
if(JOCASTA_SQLITE_ROOT)
    set(SQLite3_INCLUDE_DIR "${JOCASTA_SQLITE_ROOT}/include")
    set(SQLite3_LIBRARY "${JOCASTA_SQLITE_ROOT}/lib/libsqlite3.a")
endif()
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

# OpenCV (core, imgproc, imgcodecs) and Leptonica do the page detection, the
# one-resample warp and the B&W thresholding. Only the headers and the runtime
# shared libraries are needed; no contrib modules. A distro puts both under
# /usr, so the default search works. Builds against a locally extracted pair of
# -dev packages set JOCASTA_OPENCV_ROOT / JOCASTA_LEPTONICA_ROOT to their prefix.
set(JOCASTA_OPENCV_ROOT "" CACHE PATH "OpenCV prefix with include/opencv4 and lib/")
set(JOCASTA_LEPTONICA_ROOT "" CACHE PATH "Leptonica prefix with include/leptonica and lib/")
# MSYS2 keeps both under MINGW_PREFIX (/ucrt64), whose pkg-config files carry
# the right include and link flags for whichever OpenCV major ships there.
if(WIN32)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(OPENCV REQUIRED IMPORTED_TARGET opencv5)
    pkg_check_modules(LEPTONICA REQUIRED IMPORTED_TARGET lept)
    set(JOCASTA_IMAGING_LIBS PkgConfig::OPENCV PkgConfig::LEPTONICA)
else()
    set(JOCASTA_DEP_HINTS
        "${JOCASTA_OPENCV_ROOT}/include/opencv4" "${JOCASTA_OPENCV_ROOT}/include"
        "${JOCASTA_LEPTONICA_ROOT}/include"
        "/usr/include/opencv4")
    set(JOCASTA_LIB_HINTS
        "${JOCASTA_OPENCV_ROOT}/lib" "${JOCASTA_OPENCV_ROOT}/lib/x86_64-linux-gnu"
        "${JOCASTA_LEPTONICA_ROOT}/lib" "${JOCASTA_LEPTONICA_ROOT}/lib/x86_64-linux-gnu")
    find_path(OPENCV_INCLUDE_DIR opencv2/core.hpp HINTS ${JOCASTA_DEP_HINTS})
    # The dev symlink is missing on a runtime-only install, so accept the
    # versioned soname too. Both resolve to the same library.
    find_library(OPENCV_CORE_LIB NAMES opencv_core libopencv_core.so.410 HINTS ${JOCASTA_LIB_HINTS})
    find_library(OPENCV_IMGPROC_LIB NAMES opencv_imgproc libopencv_imgproc.so.410 HINTS ${JOCASTA_LIB_HINTS})
    find_library(OPENCV_IMGCODECS_LIB NAMES opencv_imgcodecs libopencv_imgcodecs.so.410 HINTS ${JOCASTA_LIB_HINTS})
    find_path(LEPTONICA_INCLUDE_DIR leptonica/allheaders.h HINTS ${JOCASTA_DEP_HINTS})
    find_library(LEPTONICA_LIB NAMES lept libleptonica.so.6 HINTS ${JOCASTA_LIB_HINTS})
    if(NOT OPENCV_INCLUDE_DIR OR NOT OPENCV_CORE_LIB OR NOT OPENCV_IMGPROC_LIB OR NOT OPENCV_IMGCODECS_LIB)
        message(FATAL_ERROR "OpenCV headers or libraries not found; install libopencv-dev "
                            "(or set JOCASTA_OPENCV_ROOT)")
    endif()
    if(NOT LEPTONICA_INCLUDE_DIR OR NOT LEPTONICA_LIB)
        message(FATAL_ERROR "Leptonica headers or library not found; install libleptonica-dev "
                            "(or set JOCASTA_LEPTONICA_ROOT)")
    endif()
    set(JOCASTA_IMAGING_INCLUDES "${OPENCV_INCLUDE_DIR}" "${LEPTONICA_INCLUDE_DIR}")
    set(JOCASTA_IMAGING_LIBS
        "${OPENCV_CORE_LIB}" "${OPENCV_IMGPROC_LIB}" "${OPENCV_IMGCODECS_LIB}" "${LEPTONICA_LIB}")
endif()
# MuPDF is vendored as a shared library on Linux and comes from the system
# (MSYS2 pkg-config) on Windows. Release builds point JOCASTA_MUPDF_ROOT at a
# MuPDF compiled on the build machine, which keeps the AppImage's glibc floor
# aligned with the runner instead of this development machine.
# The library is AGPL-3.0; see THIRD_PARTY.md.
set(JOCASTA_MUPDF_ROOT "" CACHE PATH "MuPDF prefix with include/ and lib/ (Linux)")
set(JOCASTA_MUPDF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mupdf")
if(WIN32)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MUPDF REQUIRED IMPORTED_TARGET mupdf)
    set(JOCASTA_PDF_LIBS PkgConfig::MUPDF)
elseif(JOCASTA_MUPDF_ROOT)
    add_library(mupdf SHARED IMPORTED)
    set_target_properties(mupdf PROPERTIES
        IMPORTED_LOCATION "${JOCASTA_MUPDF_ROOT}/lib/libmupdf.so"
        INTERFACE_INCLUDE_DIRECTORIES "${JOCASTA_MUPDF_ROOT}/include")
    set(JOCASTA_PDF_LIBS mupdf)
else()
    add_library(mupdf SHARED IMPORTED)
    set_target_properties(mupdf PROPERTIES
        IMPORTED_LOCATION "${JOCASTA_MUPDF_DIR}/lib/libmupdf.so.27.0"
        IMPORTED_SONAME "libmupdf.so.27"
        INTERFACE_INCLUDE_DIRECTORIES "${JOCASTA_MUPDF_DIR}/include")
    add_library(gumbo SHARED IMPORTED)
    set_target_properties(gumbo PROPERTIES
        IMPORTED_LOCATION "${JOCASTA_MUPDF_DIR}/lib/libgumbo.so.3")
    set(JOCASTA_PDF_LIBS mupdf gumbo)
endif()
if(JOCASTA_MUPDF_ROOT AND NOT WIN32)
    set(JOCASTA_MUPDF_RPATH "${JOCASTA_MUPDF_ROOT}/lib")
else()
    set(JOCASTA_MUPDF_RPATH "${JOCASTA_MUPDF_DIR}/lib")
endif()

add_library(jocasta_core STATIC
    core/common.cpp
    core/i18n/jalali.cpp
    core/i18n/locale.cpp
    core/text/tag_norm.cpp
    core/db/sqlite_repo.cpp
    core/db/migrations.cpp
    core/storage/sha256.cpp
    core/storage/blob_store.cpp
    core/storage/integrity.cpp
    core/ingest/mime_sniff.cpp
    core/search/fold.cpp
    core/print/layout.cpp
    core/print/cups.cpp
    core/print/win_print.cpp
    core/print/composer.cpp
    core/imaging/process.cpp
    core/imaging/load.cpp
    core/imaging/detect.cpp
    core/imaging/autopage.cpp
    core/imaging/shadow.cpp
    core/imaging/filters.cpp
    core/imaging/lept.cpp
    core/imaging/autoedit.cpp
    core/imaging/pyramid.cpp
    core/edit/recipe_store.cpp
    core/jobs/parallel.cpp
    core/pdf/build_pdf.cpp
    core/rules/regex.cpp
    core/ingest/text_extract.cpp
    core/ingest/ingest.cpp
    core/search/query_parser.cpp
    core/search/search_service.cpp
    core/rules/rule_engine.cpp
    core/render/image_engine.cpp
    core/render/pdf_engine.cpp
    core/render/page_cache.cpp
    core/render/thumbs.cpp
    core/render/engine.cpp
    core/jobs/thread_pool.cpp
    core/jobs/job_queue.cpp
    core/api/jocasta_api.cpp
    core/app/library.cpp
    core/app/library_edit.cpp
    core/app/view_prefs.cpp
)
target_include_directories(jocasta_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb"
    ${JOCASTA_IMAGING_INCLUDES})
target_link_libraries(jocasta_core PUBLIC SQLite::SQLite3 Threads::Threads ${JOCASTA_PDF_LIBS}
    ${JOCASTA_IMAGING_LIBS})
# OpenCV's imgcodecs decodes a large JPEG at 1/2, 1/4 or 1/8 directly, which is
# what makes a proxy cheap. It is required above, so there is no second JPEG
# dependency to go stale.
target_compile_definitions(jocasta_core PUBLIC JOCASTA_HAVE_JPEG=1)
if(NOT WIN32)
    # libmupdf needs libgumbo at load time; keep it as a direct dependency.
    target_link_options(jocasta_core INTERFACE "LINKER:--no-as-needed")
else()
    # Printer enumeration (winspool) and GDI rendering (gdi32) for
    # core/print/win_print.cpp.
    target_link_libraries(jocasta_core PUBLIC winspool gdi32)
endif()
target_compile_options(jocasta_core PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
target_compile_definitions(jocasta_core PUBLIC JOCASTA_VERSION="${PROJECT_VERSION}")

add_executable(jocasta
    ui/main.c
    ui/state.c
    ui/i18n.c
    ui/font_data.c
    ui/autocomplete.c
    ui/screen_library.c
    ui/screen_viewer.c
    ui/screen_storage.c
    ui/dialogs.c
    ui/dialog_print.c
    ui/dialog_scan.c
    ui/dialog_image_edit.c
    ui/canvas_viewer.c
)
if(WIN32)
    enable_language(RC)
    configure_file(packaging/windows/jocasta.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/jocasta.rc" @ONLY)
    target_sources(jocasta PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/jocasta.rc")
endif()
target_include_directories(jocasta PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/ui")
target_link_libraries(jocasta PRIVATE jocasta_core cui::cui ${JOCASTA_PDF_LIBS})
target_compile_options(jocasta PRIVATE -Wall -Wextra -Wno-unused-parameter)
if(NOT WIN32)
    target_compile_definitions(jocasta PRIVATE _POSIX_C_SOURCE=200809L)
endif()
cui_app_target(jocasta)
if(NOT WIN32)
    set_target_properties(jocasta PROPERTIES
        BUILD_RPATH "${JOCASTA_MUPDF_RPATH}"
        INSTALL_RPATH "$ORIGIN/../third_party/mupdf/lib")
endif()

# Small CLI harness: import a folder without a window (M1 acceptance).
add_executable(jocasta-cli tools/jocasta_cli.cpp)
target_link_libraries(jocasta-cli PRIVATE jocasta_core)
if(NOT WIN32)
    set_target_properties(jocasta-cli PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_RPATH}")
endif()

add_executable(jocasta-bench tools/jocasta_bench.cpp)
target_link_libraries(jocasta-bench PRIVATE jocasta_core)
add_executable(jocasta-bench-imaging tools/jocasta_bench_imaging.cpp)
target_link_libraries(jocasta-bench-imaging PRIVATE jocasta_core)
if(NOT WIN32)
    set_target_properties(jocasta-bench-imaging PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_RPATH}")
endif()
if(NOT WIN32)
    set_target_properties(jocasta-bench PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_RPATH}")
endif()

# M0 spike program: proves textures, worker wakeups, PDF rendering, Turkish text.
add_executable(spike tests/spike.c)
target_link_libraries(spike PRIVATE jocasta_core cui::cui ${JOCASTA_PDF_LIBS})
cui_app_target(spike)
if(NOT WIN32)
    set_target_properties(spike PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_RPATH}")
endif()

if(JOCASTA_BUILD_TESTS)
    enable_testing()
    add_executable(jocasta_tests
        tests/test_main.cpp
        tests/test_fold.cpp
        tests/test_i18n.cpp
        tests/test_tag_norm.cpp
        tests/test_query_parser.cpp
        tests/test_regex.cpp
        tests/test_rules.cpp
        tests/test_blob_store.cpp
        tests/test_repo.cpp
        tests/test_ingest.cpp
        tests/test_search.cpp
        tests/test_library.cpp
        tests/test_facade.cpp
        tests/test_integration.cpp
        tests/test_print.cpp
        tests/test_imaging.cpp
        tests/test_edit.cpp
        tests/test_autopage.cpp
        tests/test_shadow.cpp
        tests/test_autoedit.cpp
        tests/synthetic_page.cpp
        tests/test_text_edit.cpp
        tests/test_view_prefs.cpp
    )
    target_include_directories(jocasta_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/doctest")
    target_link_libraries(jocasta_tests PRIVATE jocasta_core cui::cui)
    target_compile_definitions(jocasta_tests PRIVATE JOCASTA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    set_target_properties(jocasta_tests PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_RPATH}")
    add_test(NAME core COMMAND jocasta_tests)
endif()
