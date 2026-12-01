# Jocasta: Build Specification for a Coding Agent

Version 1.1 · 30 November 2026 · C++20 core, CUI (C99) user interface

## 1. Mission

Build **Jocasta**, a standalone desktop document management application. It must provide document organization (categories), tagging, classification (rule-based), full-text search, controlled file storage, and a built-in **image and PDF viewer and previewer**. It runs on one machine first. A later phase adds LAN use by putting a server in front of the same core, so the core must be built for that from day one.

**Name.** Jocasta is named after Jocasta Nu, the chief librarian of the Jedi Archives in Star Wars, who catalogs, protects, and retrieves the Order’s records. That is this program’s job too. Star Wars names are Lucasfilm and Disney trademarks: acceptable for a private project, but choose a different name before any public release.

UI library: CUI (https://github.com/yappologistic/CUI), a C99, MIT-licensed, immediate-mode native UI library with about 150 components, a 2D canvas API, and Win32, Cocoa and X11 backends.

## 2. Final decisions (do not re-open without evidence from the spike)

| Area | Decision | Reason |
| --- | --- | --- |
| Core language | C++20 | User requirement. |
| UI language | C99 files using CUI directly | C++20 designated initializers must follow declaration order and cannot nest or index arrays the way C99 can, and CUI’s scope macros are written for C99. Keeping the UI in C99 files avoids the problem. |
| UI to core boundary | A plain C facade (`jocasta_api.h`) | The UI never includes C++ headers. The same facade can later wrap a network client. |
| Metadata database | SQLite 3.45 or newer (vendored amalgamation) | Embedded, fastest for single-user, one file. |
| Full-text search | SQLite FTS5 plus an FTS5 trigram table | One engine, no extra process. Turkish text is handled by a folding function (section 10). |
| DB abstraction | `IDocumentRepo` interface | PostgreSQL backend can be added for the LAN phase. |
| File storage | Content-addressed (SHA-256) managed library folder | Duplicate detection, integrity checks, simple backup. |
| PDF engine | MuPDF behind an `IPdfEngine` interface | Simple API, rendering plus text with bounding boxes. AGPL: fine for private use. Swap to PDFium if the app will be distributed. |
| Image decoding | stb\_image and stb\_image\_resize2 (CUI already uses stb) | No extra dependency. |
| Hashing | SHA-256, single-file implementation | Streaming, computed during copy. |
| Threading | Worker thread pool and a result queue | The CUI frame loop must never block. |
| Build | CMake with FetchContent for CUI; C++20 required, compiler extensions off | Documented by CUI. |
| Tests | Catch2 or doctest for the core, plus CUI headless render tests where practical | Core logic must be testable without a window. |
| C++20 features | In the core: std::span, concepts, std::jthread with std::stop\_token for cancelable jobs, std::format, std::filesystem. Not used: coroutines, modules. | Spans and stop tokens fit the viewer and job design. Coroutines and modules have uneven toolchain support. |
| C++20 toolchain | Verify std::format and std::jthread on every target in the spike. Where missing, fall back to the {fmt} library and a small own stop token. | Library support differs between GCC, Clang with libc++, and MSVC. |

Not in v1: OCR, semantic search, MongoDB, a web UI, mobile. Do not add them.

## 3. Hard rules

1. The `core/` directory must not include any CUI header or any UI code.
2. Files under `ui/` are C99 and include only `jocasta_api.h` plus CUI. No C++ in `ui/`.
3. The frame function must never perform a SQLite query that can take more than about 1 ms, decode an image or PDF, hash a file, or touch the disk for more than a stat. Use jobs, and have the UI poll cached results.
4. All stored paths are relative to the library root. Never store absolute paths in the database.
5. SQLite is the single source of truth. The FTS index, trigram index, and thumbnails must be rebuildable from the database plus the stored files.
6. Every file operation follows a crash-safe order (section 9). A crash may leave an orphan file, never a database row pointing at a missing file.
7. Every public core function returns a result type with an error code and message. No exceptions across the C facade.
8. Treat all document content as untrusted input. Never execute it. Set size, page, and pixel limits when decoding (section 12).
9. Record third-party licenses in `THIRD_PARTY.md` and flag the MuPDF AGPL implication.

## 4. Repository layout

```
jocasta/
  CMakeLists.txt
  THIRD_PARTY.md
  docs/ spike-findings.md  architecture.md
  third_party/ sqlite3/  sha256/  mupdf/ (or pdfium/)
  include/jocasta_api.h       (C facade, the only header the UI sees)
  core/
    db/        sqlite_repo.cpp  migrations.cpp  repo.h
    storage/   blob_store.cpp  integrity.cpp
    ingest/    ingest.cpp  mime_sniff.cpp  text_extract.cpp
    search/    query_parser.cpp  fold.cpp  search_service.cpp
    rules/     rule_engine.cpp
    render/    image_engine.cpp  pdf_engine.cpp  page_cache.cpp  thumbs.cpp
    jobs/      job_queue.cpp  thread_pool.cpp
    api/       jocasta_api.cpp   (implements the C facade)
  ui/          (C99)
    main.c  state.c  screen_library.c  screen_viewer.c  screen_storage.c
    dialogs.c  canvas_viewer.c
  tests/
```

## 5. Phase 0: spike (must pass before any other work)

Create a tiny CUI app and answer these questions. Write the answers, with code snippets, in `docs/spike-findings.md`. The rest of the plan depends on them.

1. Build CUI with CMake FetchContent on the target OS. Run the `hello` and `notes` examples.
2. **How do you draw a bitmap on a CUI canvas?** Read `docs/custom-components.md`, `docs/rendering.md`, and `include/cui`. Find the texture or image upload call, or establish that you must supply pixels through the vertex path. Show a PNG displayed, scaled, and panned.
3. **How does a worker thread wake the event-driven UI loop?** CUI idles at 0 percent CPU and is event driven. Find or build the mechanism to request a redraw from another thread (for example a posted event). This is required for async thumbnails and renders.
4. Confirm the C99 UI plus C++20 core links cleanly with one CMake project, and that the C facade header is included correctly by both languages.
5. Render page 1 of a PDF with MuPDF into an RGBA buffer and show it on the canvas. Measure render time at 100 percent and 200 percent.
6. Confirm file drop works with the CUI dropzone and returns full paths.
7. Confirm UTF-8 text with Turkish characters (ç ğ ı İ ö ş ü) renders in the chosen font.
8. Report the data grid, tree, tag input, filter bar, split view, sidebar, tabs, dialog, toast and command palette APIs you will use, with the exact function names.
9. **C++20 toolchain.** Compile a small test using `std::format`, `std::span`, `std::jthread` with `std::stop_token`, and `std::filesystem` on every target compiler. Record which are missing and which fallback you used.

If any answer blocks the design (for example, no way to show a bitmap), stop and report the options instead of improvising.

## 6. Architecture

```
UI (C99, CUI)  ->  jocasta_api.h (C facade)  ->  C++20 core
                                                DocumentService  SearchService
                                                TagService       RuleEngine
                                                BlobStore        IngestPipeline
                                                RenderService    JobQueue
                                                   |
                               IDocumentRepo (SqliteRepo now, PostgresRepo later)
```

### C facade sketch (`include/jocasta_api.h`)

```c
typedef struct jn_lib jn_lib;              /* opaque library handle */
typedef int64_t jn_id;
typedef struct { int code; char msg[256]; } jn_status;

jn_status jn_open(const char* root, jn_lib** out);
void      jn_close(jn_lib*);

/* Non-blocking: queue work, poll results each frame. */
jn_status jn_import_paths(jn_lib*, const char** paths, int n, jn_id* batch_out);
jn_status jn_poll_events(jn_lib*, jn_event* buf, int cap, int* n); /* ingest done, thumb ready, page ready, job error */

/* Queries return a snapshot the UI owns until released. */
jn_status jn_search(jn_lib*, const jn_query*, jn_result_page** out);
void      jn_result_free(jn_result_page*);
jn_status jn_get_doc(jn_lib*, jn_id, jn_doc* out);
jn_status jn_update_doc(jn_lib*, jn_id, const jn_doc_patch*);
jn_status jn_set_tags(jn_lib*, jn_id, const char** names, int n);

/* Viewer: returns pixels if cached, else queues a render and returns JN_PENDING. */
jn_status jn_view_open(jn_lib*, jn_id, jn_view** out);
jn_status jn_view_get_page(jn_view*, int page, float scale, jn_bitmap* out);
jn_status jn_view_page_text(jn_view*, int page, const char* needle, jn_rect* hits, int cap, int* n);
void      jn_view_close(jn_view*);
```

The agent may refine names and signatures, but must keep these properties: opaque handles, no C++ types, no blocking calls on the UI path, and results owned by the caller until freed.

## 7. Data model

Use `PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON; PRAGMA temp_store=MEMORY;`. Keep a `schema_version` table and numbered migrations, each in a single transaction.

```sql
CREATE TABLE documents (
  id           INTEGER PRIMARY KEY,
  sha256       TEXT NOT NULL UNIQUE,
  title        TEXT NOT NULL,
  orig_name    TEXT NOT NULL,
  rel_path     TEXT NOT NULL,            -- files/ab/cd/<sha256>.<ext>
  mime         TEXT NOT NULL,
  size_bytes   INTEGER NOT NULL,
  page_count   INTEGER,
  width        INTEGER, height INTEGER,  -- images
  category_id  INTEGER REFERENCES categories(id) ON DELETE SET NULL,
  doc_date     TEXT,                     -- date of the document itself (ISO 8601)
  added_at     TEXT NOT NULL,
  modified_at  TEXT NOT NULL,
  status       TEXT NOT NULL DEFAULT 'active',  -- active | trashed
  trashed_at   TEXT,
  created_by   INTEGER REFERENCES users(id),
  notes        TEXT,
  extra_json   TEXT                      -- per-type metadata (EXIF, PDF info)
);
CREATE INDEX idx_doc_cat    ON documents(category_id, status);
CREATE INDEX idx_doc_added  ON documents(added_at);
CREATE INDEX idx_doc_docdate ON documents(doc_date);
CREATE INDEX idx_doc_mime   ON documents(mime);

CREATE TABLE doc_text (                  -- kept out of the hot table
  document_id INTEGER PRIMARY KEY REFERENCES documents(id) ON DELETE CASCADE,
  body TEXT NOT NULL,                    -- extracted text, original form
  has_text_layer INTEGER NOT NULL        -- 0 for scans that need OCR later
);

CREATE TABLE categories (
  id INTEGER PRIMARY KEY,
  parent_id INTEGER REFERENCES categories(id) ON DELETE CASCADE,
  name TEXT NOT NULL,
  sort_order INTEGER DEFAULT 0,
  UNIQUE(parent_id, name)
);

CREATE TABLE tags (
  id INTEGER PRIMARY KEY,
  name TEXT NOT NULL UNIQUE COLLATE NOCASE,
  color INTEGER
);
CREATE TABLE document_tags (
  document_id INTEGER REFERENCES documents(id) ON DELETE CASCADE,
  tag_id      INTEGER REFERENCES tags(id) ON DELETE CASCADE,
  PRIMARY KEY (document_id, tag_id)
);
CREATE INDEX idx_dt_tag ON document_tags(tag_id, document_id);

CREATE TABLE rules (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL, priority INTEGER DEFAULT 100,
  match_field TEXT NOT NULL,             -- filename | text | mime | folder
  match_type  TEXT NOT NULL,             -- contains | regex | ext | equals
  pattern     TEXT NOT NULL,
  set_category_id INTEGER REFERENCES categories(id),
  add_tag_id      INTEGER REFERENCES tags(id),
  enabled INTEGER NOT NULL DEFAULT 1
);

CREATE TABLE jobs (
  id INTEGER PRIMARY KEY, kind TEXT NOT NULL,   -- ingest | thumb | extract | verify
  document_id INTEGER, payload TEXT, state TEXT NOT NULL,
  attempts INTEGER DEFAULT 0, error TEXT, created_at TEXT NOT NULL
);

CREATE TABLE users (                     -- present now, used in the LAN phase
  id INTEGER PRIMARY KEY, name TEXT UNIQUE NOT NULL,
  pw_hash TEXT, role TEXT NOT NULL DEFAULT 'admin'
);

CREATE TABLE audit_log (
  id INTEGER PRIMARY KEY, at TEXT NOT NULL, user_id INTEGER,
  action TEXT NOT NULL, document_id INTEGER, detail TEXT
);

-- Search (see section 10). Both tables hold FOLDED text.
CREATE VIRTUAL TABLE doc_fts USING fts5(
  title, notes, body, tags,
  content='', contentless_delete=1,
  tokenize='unicode61 remove_diacritics 2');
CREATE VIRTUAL TABLE doc_tri USING fts5(
  name, content='', contentless_delete=1, tokenize='trigram');
```

Use the document id as the FTS rowid. Update the FTS rows in the same transaction as the document, tag, and text changes.

## 8. Storage layout and control

```
<library>/
  library.db
  files/ab/cd/<sha256>.<ext>      managed originals, never modified
  thumbs/ab/cd/<sha256>_256.png   generated, rebuildable
  trash/                          soft-deleted files
  tmp/                            ingest staging, cleared on startup
  config.json
```

- Originals are immutable. Editing metadata never touches the file.
- Import mode is selectable: copy (default) or move.
- Soft delete: set `status='trashed'`, move the file to `trash/`. Purge after a configurable number of days, or on demand.
- **Integrity job** (manual, plus an optional weekly schedule): reports missing files, orphan files (on disk, not in the database), size mismatches, and hash mismatches (full re-hash on request). Offers repair actions: re-import orphan, remove dangling row.
- **Storage dashboard:** total size, count and size by type, by category, by tag, and by year; duplicate attempts avoided; trash size; free disk space. Use CUI chart components.
- **Backup:** a function that writes a consistent database snapshot (`VACUUM INTO` or the SQLite backup API) and can copy the library to a destination folder. Restore is a documented manual step in v1.
- Refuse to open a library with a newer schema version than the application knows.

## 9. Ingest pipeline (crash-safe order)

For each file, as a background job:

1. Validate: regular file, readable, size under the configured limit (default 2 GB).
2. Sniff the type by magic bytes, not by extension. Supported in v1: PDF, JPEG, PNG, GIF, BMP, WebP if available. Other types import as generic files with an icon and no preview.
3. Copy to `tmp/` while computing SHA-256.
4. If the hash exists: do not store a second copy. Report a duplicate to the UI (offer: skip, or add tags and category to the existing document).
5. Create the destination folder and `rename` from `tmp/` into `files/` (same volume, atomic).
6. Open a single transaction: insert the document, run the rule engine, insert tags, insert the FTS rows. Commit.
7. Queue follow-up jobs: thumbnail, and text extraction for PDFs.
8. Emit events to the UI: per-file progress, final summary (imported, duplicates, failed with reasons).

Failure at any step cleans `tmp/`. If the rename succeeded but the commit failed, the integrity job finds the orphan.

Batch import must be cancelable, and one failed file must never stop the batch.

## 10. Search

**Folding function** `fold(utf8) -> utf8`: Unicode normalize (NFKD), strip combining marks, lowercase, and map the Turkish letters so that search is forgiving: `ı`, `İ`, `I` to `i`; `ş` to `s`; `ğ` to `g`; `ü` to `u`; `ö` to `o`; `ç` to `c`. Apply it identically when indexing and when parsing queries. Keep original text in `doc_text.body`, folded text only in the FTS tables. Unit-test with Turkish and English samples.

**Query syntax** (parsed by `query_parser.cpp`):

- plain words (all must match), `"exact phrase"`, `-word` to exclude, `word*` prefix
- `tag:invoice`, `cat:finance`, `type:pdf`, `before:2026-01-01`, `after:2025-06-01`, `size:>5mb`
- A name fragment search (trigram) is used when the query is a single short token with no operators, and its results are merged with FTS results.

**Ranking:** `bm25()` weighted (title 10, tags 5, notes 3, body 1). Return `snippet()` excerpts for the result list and highlight matches in the UI.

**Performance targets** on 100,000 documents: search under 50 ms for typical queries, list page under 20 ms. Add a benchmark that generates synthetic data to verify this. Queries run on a worker, results are paged (50 per page), and the UI shows the last results until new ones arrive.

## 11. Classification rules

The rule engine runs on import and on demand over selected documents. Rules apply in `priority` order. A rule can set a category (first match wins) and add tags (all matches add). Matching: filename contains or regex, extracted text contains, mime or extension, source folder. Provide a dry-run preview in the UI showing which documents a rule would change, before applying it to existing documents. Regex rules must have a match time limit to avoid catastrophic backtracking.

## 12. Viewer and previewer

Two engines behind one interface in `core/render/`:

```cpp
struct IViewEngine {
  virtual ~IViewEngine() = default;
  virtual Status open(const std::string& path) = 0;
  virtual int  pageCount() const = 0;
  virtual SizeF pageSize(int page) const = 0;               // at 100 percent
  virtual Status render(int page, float scale, Bitmap& out) = 0;   // worker thread only
  virtual std::vector<RectF> findText(int page, const std::string& needle) = 0;
  virtual std::string pageText(int page) = 0;
};
```

**PageCache:** an LRU keyed by (document, page, scale bucket, rotation), bounded by bytes (default 256 MB). Pre-render the neighbors of the visible page. While the sharp render is pending, show the nearest cached lower-resolution render, or a CUI skeleton.

**Viewer features (v1):** fit width, fit page, 100 percent, wheel zoom with Ctrl, drag pan, keyboard page navigation, go to page, rotate 90 degrees, single page and continuous scroll modes, in-document text search with highlights (PDF), page thumbnails strip, copy page text. For images: fit, zoom, pan, rotate, and show dimensions and EXIF if present.

**HiDPI:** render at zoom multiplied by the display scale so the output is sharp on 2x screens.

**Safety limits:** reject images over a pixel limit (default 100 megapixels), cap PDF render size per page, set timeouts for PDF operations, and treat parser failures as a per-document error shown in the preview pane, never as a crash. Run engine calls so that a failure cannot take down the UI thread.

**Preview pane vs full viewer:** the preview pane in the library screen shows a thumbnail or first page, with a basic zoom. Double-click or Enter opens the full viewer in a tab.

## 13. User interface

Three-pane library screen, plus viewer tabs and a storage screen.

```
+-----------+--------------------------------+------------------+
| Sidebar   | [ search ........ ] [filters]  | Preview pane     |
| All       | list or thumbnail grid         | thumbnail / page |
| Inbox     | (virtualized, sortable)        | title, tags,     |
| Categories|                                | category, notes, |
| Tags      | page controls and count        | [Open] [Edit]    |
| Trash     |                                |                  |
| Storage   |                                |                  |
+-----------+--------------------------------+------------------+
```

- **Sidebar:** tree of categories (drag a document onto a category to move it), tag list with counts, smart views (Inbox = untagged or uncategorized, Recent, Duplicates found), Trash, Storage.
- **List:** data grid with columns title, type, category, tags, date, size. Multi-select. A segmented control switches to a thumbnail grid.
- **Search bar:** the search field plus a filter bar for tag, category, type, and date range. Show the parsed query as removable chips.
- **Import:** a dropzone covering the main area, an Import button with a native file picker, and a progress and result dialog.
- **Editing:** a tag input with autocomplete, category picker, title and notes, a bulk edit sheet for the selection.
- **Command palette** (Ctrl+K): import, search focus, new category, run rules, run integrity check, toggle theme.
- **Keyboard first:** every action has a shortcut, listed in a help dialog. Follow CUI conventions.
- **Theme:** follow system light or dark, with a setting to override.
- **Toasts** for completed jobs, **dialogs** only for destructive or multi-field actions, and an undo toast for tag, category, and trash changes (keep a small in-memory undo stack).

## 14. Jobs and threading

- A fixed thread pool (default: cores minus one, at least 2). All DB writes go through a single writer thread or a mutex-protected connection. Readers use separate read-only connections (WAL allows this).
- Jobs are persisted in the `jobs` table so interrupted work resumes on startup.
- Workers post events to a thread-safe queue. The UI calls `jn_poll_events` once per frame, and the wake mechanism from spike question 3 triggers a redraw when events arrive.
- Page and thumbnail renders are cancelable by key. When the user scrolls away or changes zoom, cancel stale requests.

## 15. Configuration

`config.json` in the library root plus a per-user settings file in the OS config directory: library path, import mode, thumbnail size, cache size, theme and accent, trash retention days, max file size, rendering limits, worker count. Validate on load and fall back to defaults with a warning.

## 16. LAN roadmap (design now, build later)

1. Implement the `IDocumentRepo` interface with `SqliteRepo`. No SQL outside `core/db/`.
2. Add `jocastad`, a server executable linking the same core, exposing a REST API over HTTP (cpp-httplib), with token authentication, TLS option, and per-user roles (admin, editor, viewer). It owns the library. Clients never open the SQLite file over a network share.
3. Add a remote implementation behind the same C facade (`jn_open` accepts a server URL), so the CUI app works unchanged against a server.
4. File download endpoints stream with range support. Thumbnails are cached client side.
5. If concurrency demands it, add `PostgresRepo` and move search to PostgreSQL full-text search. Keep the interface identical.

Write `docs/architecture.md` describing these seams so they stay intact.

## 17. Milestones and acceptance criteria

| # | Milestone | Done when |
| --- | --- | --- |
| M0 | Spike | `docs/spike-findings.md` answers all eight questions with working code. |
| M1 | Core and ingest | Library creation, migrations, ingest of PDF and image files with hashing, duplicate detection, rules hook. Unit tests pass. CLI test harness can import a folder. |
| M2 | UI shell and list | Sidebar, data grid, dropzone import with progress, preview pane showing metadata. |
| M3 | Viewer | Image and PDF viewing with all v1 viewer features, async rendering, page cache, HiDPI sharp output. A 500-page PDF scrolls smoothly and stays under the memory cap. |
| M4 | Organization | Categories tree, tags, bulk edit, drag to category, undo toasts, audit log. |
| M5 | Search | FTS5 and trigram search, query syntax, Turkish folding, snippets, filters. Benchmark meets the targets in section 10. |
| M6 | Thumbnails and grid | Background thumbnail generation, thumbnail grid, smooth scrolling over 10,000 items. |
| M7 | Storage control | Trash and purge, integrity check, storage dashboard, backup, rules manager with dry-run. |
| M8 | Polish and packaging | Command palette, shortcuts help, settings, error messages, installers or portable builds per OS, README. |

Later (not now): M9 OCR via Tesseract as a background job, M10 LAN server and client.

## 18. Testing

- Core unit tests: fold function, query parser, rule engine, blob store crash-safety (simulate failure between steps), migrations (up and from an older fixture), search ranking on a fixed corpus.
- Property or fuzz tests for the query parser and for ingest of malformed PDFs and images (corrupt, truncated, huge dimensions).
- Benchmarks: 100,000 synthetic documents for search and list queries.
- Build and run with AddressSanitizer and UndefinedBehaviorSanitizer in CI, as CUI itself does.
- Manual test script covering import, search, view, edit, delete, restore, integrity check.
- CI on Windows, Linux, and macOS if the target includes them.

## 19. Working agreement for the agent

- Start with M0 and report the spike findings before writing application code.
- Work milestone by milestone. Each milestone ends with: passing tests, a short changelog entry, and a note of any deviation from this specification and why.
- When the specification and reality disagree (for example, a CUI API does not work as assumed), stop and report with evidence and options. Do not silently change a Section 2 decision.
- Do not claim a feature works without running it. Include the commands run and their output in reports.
- Keep dependencies minimal. Any new dependency needs a one-line justification and a license entry.
- Prefer small, readable modules over clever abstractions. Comment the why, not the what.

## 20. Open items for the owner to decide

1. Target operating systems (Windows, Linux, macOS), which affects the PDF library build and packaging.
2. Will the app ever be distributed to others? If yes, switch the PDF engine to PDFium (permissive license) before M3.
3. Expected scale (number of documents) and main languages, to tune search and the benchmark.
4. Whether to add OCR early because many documents are scans.
