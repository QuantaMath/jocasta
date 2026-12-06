# Auto-clean upgrade — progress

Branch: `feature/auto-clean` (base `cbf7812` + pre-existing uncommitted tree)
Reference machine: i9-13900H, 14C/20T, 15 GiB RAM, Linux, `RelWithDebInfo -O2 -g`

## Phase status

| Phase | Status | Gate | Notes |
|---|---|---|---|
| 0 Recon + design | done, awaiting G0 | G0 pending | design.md complete, baseline recorded |
| 1 Foundations | not started | — | |
| 2 Auto page | not started | — | |
| 3 Shadow + modes | not started | — | |
| 4 Batch + PDF + CLI | not started | — | |
| 5 Other tools | not started | — | |
| 6 Optimization | not started | — | |
| 7 Stretch | not started | — | only after G6 |

## Baseline (before any change)

Full suite: `./build/jocasta_tests` → 200 cases, 4564 assertions, all passed.

Imaging baseline, 12 MP synthetic page (4000x3000), scratch probe:

| Operation | Time / size |
|---|---|
| resize to 2000 px | 148 ms |
| process shadow+enhance, full 12 MP | 578 ms |
| process shadow+enhance, 2000 px | 127 ms |
| warp 12 MP (bilinear) | 512 ms |
| detect_regions 12 MP | 2.7 ms |
| write 10-page PDF | 6461 ms, 4.5 MiB |
| 100 pages held at once | 4578 MiB |

Search bench: insert 100k docs 31.0 s; `invoice` 48.9 ms avg.

## Decisions

See `docs/auto-clean/design.md` §1 (D1–D12).

## Open questions

1. G0 approval of the design and its assumptions (§12).
2. Whether in-place PDF edits are wanted in the required phases (currently Phase 7
   stretch item 5).

## Test results

- 2026-12-06 baseline: full suite green (200/4564).
