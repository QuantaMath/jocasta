cmake_minimum_required(VERSION 3.20)

project(jocasta VERSION 0.1.0 LANGUAGES C CXX)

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
add_subdirectory(third_party/cui EXCLUDE_FROM_ALL)

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

# MuPDF is vendored as a shared library and headers under third_party/mupdf.
# The Ubuntu package is AGPL-3.0; see THIRD_PARTY.md.
set(JOCASTA_MUPDF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mupdf")
add_library(mupdf SHARED IMPORTED)
set_target_properties(mupdf PROPERTIES
    IMPORTED_LOCATION "${JOCASTA_MUPDF_DIR}/lib/libmupdf.so.27.0"
    IMPORTED_SONAME "libmupdf.so.27"
    INTERFACE_INCLUDE_DIRECTORIES "${JOCASTA_MUPDF_DIR}/include")
add_library(gumbo SHARED IMPORTED)
set_target_properties(gumbo PROPERTIES
    IMPORTED_LOCATION "${JOCASTA_MUPDF_DIR}/lib/libgumbo.so.3")

add_library(jocasta_core STATIC
    core/common.cpp
    core/db/sqlite_repo.cpp
    core/db/migrations.cpp
    core/storage/sha256.cpp
    core/storage/blob_store.cpp
    core/storage/integrity.cpp
    core/ingest/mime_sniff.cpp
    core/search/fold.cpp
    core/print/layout.cpp
    core/print/cups.cpp
    core/print/composer.cpp
    core/imaging/process.cpp
    core/imaging/load.cpp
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
)
target_include_directories(jocasta_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")
target_link_libraries(jocasta_core PUBLIC SQLite::SQLite3 Threads::Threads mupdf gumbo)
# libmupdf needs libgumbo at load time; keep it as a direct dependency.
target_link_options(jocasta_core INTERFACE "LINKER:--no-as-needed")
target_compile_options(jocasta_core PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
target_compile_definitions(jocasta_core PUBLIC JOCASTA_VERSION="${PROJECT_VERSION}")

add_executable(jocasta
    ui/main.c
    ui/state.c
    ui/screen_library.c
    ui/screen_viewer.c
    ui/screen_storage.c
    ui/dialogs.c
    ui/dialog_print.c
    ui/dialog_scan.c
    ui/canvas_viewer.c
)
target_include_directories(jocasta PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/ui")
target_link_libraries(jocasta PRIVATE jocasta_core cui::cui gumbo)
target_compile_options(jocasta PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(jocasta PRIVATE _POSIX_C_SOURCE=200809L)
cui_app_target(jocasta)
set_target_properties(jocasta PROPERTIES
    BUILD_RPATH "${JOCASTA_MUPDF_DIR}/lib"
    INSTALL_RPATH "$ORIGIN/../third_party/mupdf/lib")

# Small CLI harness: import a folder without a window (M1 acceptance).
add_executable(jocasta-cli tools/jocasta_cli.cpp)
target_link_libraries(jocasta-cli PRIVATE jocasta_core)
set_target_properties(jocasta-cli PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_DIR}/lib")

add_executable(jocasta-bench tools/jocasta_bench.cpp)
target_link_libraries(jocasta-bench PRIVATE jocasta_core)
set_target_properties(jocasta-bench PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_DIR}/lib")

# M0 spike program: proves textures, worker wakeups, PDF rendering, Turkish text.
add_executable(spike tests/spike.c)
target_link_libraries(spike PRIVATE jocasta_core cui::cui gumbo)
cui_app_target(spike)
set_target_properties(spike PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_DIR}/lib")

if(JOCASTA_BUILD_TESTS)
    enable_testing()
    add_executable(jocasta_tests
        tests/test_main.cpp
        tests/test_fold.cpp
        tests/test_query_parser.cpp
        tests/test_regex.cpp
        tests/test_rules.cpp
        tests/test_blob_store.cpp
        tests/test_repo.cpp
        tests/test_ingest.cpp
        tests/test_search.cpp
        tests/test_library.cpp
        tests/test_facade.cpp
        tests/test_print.cpp
        tests/test_imaging.cpp
    )
    target_include_directories(jocasta_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/doctest")
    target_link_libraries(jocasta_tests PRIVATE jocasta_core)
    target_compile_definitions(jocasta_tests PRIVATE JOCASTA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    set_target_properties(jocasta_tests PROPERTIES BUILD_RPATH "${JOCASTA_MUPDF_DIR}/lib")
    add_test(NAME core COMMAND jocasta_tests)
endif()
