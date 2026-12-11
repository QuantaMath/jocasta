# Jocasta architecture

This document records the seams the implementation keeps intact so the LAN
phase (spec §16) can be added without rewriting the app.

```
ui/ (C99, CUI)                 only sees include/jocasta_api.h
      |
include/jocasta_api.h          opaque handles, no C++ types
      |
core/api/jocasta_api.cpp       C facade: copies strings, owns errors
      |
core/app/library.cpp           composition root; the only object a server needs
      |
  +---+-----------+----------+-----------+---------+----------+
  |               |          |           |         |          |
IDocumentRepo  BlobStore  JobQueue  SearchService RenderService RuleEngine
      |                                                  |
SqliteRepo (now)                                   IViewEngine
PostgresRepo (later)                        MuPDF / stb image
```

## Layers and rules

`ui/` is C99 and includes only `include/jocasta_api.h` plus CUI headers. It
never sees a C++ type and polls `jn_poll_events` once per frame. Long ingest,
scan, print and render jobs run on the `JobQueue`, but a few facade calls are
still synchronous on the frame thread: the scan wizard's `jn_scan_preview`
and `jn_detect_regions`, printer enumeration (`jn_printers`, which runs
`lpstat` on Linux and `EnumPrintersW` on Windows), and PDF export
(`jn_print_export`). The scan wizard caches its
preview texture per page and processing revision so those calls do not repeat
every frame.

`include/jocasta_api.h` is the contract. Handles (`jn_lib`, `jn_view`,
`jn_result_page`) are opaque. Strings in returned structs live in fixed-size
arrays so the caller never frees them. Errors are copied into the library
handle, so the returned pointer stays valid until the next call.

`core/api/jocasta_api.cpp` is a thin translation layer: it converts handles,
copies input strings, and maps `jocasta::Status` to `jn_status`. No logic lives
here.

`core/app/library.cpp` is the composition root. It owns the repository, blob
store, job queue, search service, page cache, and viewer sessions, and it
publishes events. A LAN server (`jocastad`) would construct one `Library` and
expose it over HTTP; the CUI app would construct a remote implementation of the
same facade. Nothing above `Library` assumes a local filesystem.

## Persistence seam

`core/db/repo.h` declares `IDocumentRepo`. All SQL lives in
`core/db/sqlite_repo.cpp` and `core/db/migrations.cpp`. Callers only pass and
receive structs (`Document`, `DocPatch`, `SearchPage`, `Category`, `Tag`,
`Rule`, `AuditEntry`). A `PostgresRepo` implements the same interface; FTS
would move to PostgreSQL full-text search behind the same `search()` call.

Search, list, and name-fragment queries use short-lived read-only connections.
Writes go through one connection guarded by a mutex. That matches the spec's
single-writer plus WAL-readers rule, and it also maps cleanly onto a server
where the process owns the database.

## Storage seam

`BlobStore` owns every path under the library root: `files/aa/bb/<sha>.<ext>`,
`thumbs/`, `trash/`, `tmp/`. Paths are relative in the database and validated
before use, so a future server can hand out URLs instead of paths without
touching callers. Ingest stages into `tmp/`, commits with a rename, then writes
the database row; a crash leaves either an orphan blob (removed by integrity)
or no row at all.

## Job and event seam

`JobQueue` runs on a fixed `std::jthread` pool. Work is keyed, so a render or
thumbnail request can be cancelled by key when the user scrolls away. Workers
never touch the UI. They push `Event` values into a thread-safe queue; the UI
drains them through `jn_poll_events` and asks CUI for a wakeup while work is
pending. On a server the same events would become progress responses or
WebSocket messages.

## Rendering seam

`IViewEngine` covers open, page size, render, text extraction, and search.
`PdfEngine` (MuPDF) and `ImageEngine` (stb) implement it. `PageCache` is a
byte-bounded LRU keyed by `(document, page, scale bucket, rotation)`. The C
facade returns a borrowed bitmap; a server would serialize the same bitmap.

## LAN roadmap, in seam order

1. `jocastad`: a server executable linking `jocasta_core`, constructing
   `Library`, exposing REST over HTTP with token auth, optional TLS, and roles.
   It owns the library; clients never open the SQLite file over a share.
2. A remote implementation of `jn_*`: `jn_open` accepts a server URL, the rest
   of the facade maps to HTTP. `ui/` is unchanged.
3. Download endpoints stream originals with range support; thumbnails are
   cached on the client.
4. If concurrency demands it, `PostgresRepo` behind `IDocumentRepo`, with
   search moved to PostgreSQL full-text search.

Each step replaces one seam. None requires changes above it.
