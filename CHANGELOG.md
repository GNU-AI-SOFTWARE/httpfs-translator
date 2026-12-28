<!--
SPDX-License-Identifier: GPL-3.0-or-later
SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
-->

# CHANGELOG — httpfs

Keep a Changelog format, semantic versioning. Frozen contracts never change
silently: every evolution goes through a `version` bump.

## [0.2.2] — 2026-12-21

## [0.2.0] — 2026-12-08

### Fixed
- gnuai-api: HTTP version validated, duplicate Content-Length refused, Transfer-Encoding refused, 413 instead of a silent clamp; the GET path is escaped in the command object (anti-JSON-injection)

## [0.1.1] — 2026-11-22

## [0.1.0] — 2026-11-22

## [Unreleased]

### Fixed
- build Hurd: `processor_name_array_t` declared before any mach header
  in api-trivfs-hooks.c
- `api-core.c` node_roundtrip: support for .in/.out pairs (node-host
  emulation), read offset taken BEFORE the write, real sleep
  anti busy-spin, NODE_READ_TIMEOUT_MS 3 s -> 30 s

### Added
- `tests/test_api_e2e.sh` also runs on the host (shared harness
  orchestrator/tests/e2e-env.sh) — no more SKIP outside the VM


### Added (post-0.1.2)

- **Robustness**: `parserfs` — no more writes beyond the 64 KiB dirent
  mapping, no more `..` deadlock at the root; `gnuai-api` — request
  line > 4 KiB answers 414 (anti-deadlock), unknown methods → 405,
  send_all lengths fixed, 404 with path escaped in JSON
- `tests/test_security_api.sh`: hostile HTTP (quoted/long paths,
  1 MiB body, lying Content-Length, forbidden method)

### Changed

- **Version reset to 0.1.0**: v1.0.0 had been cut by the tail of a
  failed bootstrap (before the versioning PRs were merged). `VERSION` goes back to
  0.1.0, the `## [1.0.0]` section becomes `## [0.1.0]` and the `v1.0.0` tag is
  deleted; iterative versioning restarts from 0.1.0 → 0.1.1 → …

### Added

- **Iterative versioning**: `scripts/release.sh iterate` (auto patch bump at
  each iteration: 0.1.0 → 0.1.1 → 0.1.2 …, `--all` for the whole stack),
  helper `scripts/version.sh` (`--next`, `--check`), doc `docs/VERSIONING.md`
  (section "Iterative versioning").

### Fixed

- **`src/http.c` — `parse_ll` signed-overflow UB**: a digit run longer than
  `LLONG_MAX` in an attacker-controlled `Content-Length` / `Content-Range`
  header made the multiply overflow (confirmed under UBSan). Out-of-range
  values are now refused.
- **`src/http.c` — `size_total_of` read the wrong redirect hop**: with
  redirect following, the header buffer holds one block per hop; the search
  now starts at the *last* status line, so a 302's `Content-Length` can no
  longer mask the final response's size.
- **`src/netfs.c` — `fetch_block` index wraparound**: a seek near the top of
  the 64-bit address space made `idx * HTTPFS_BLOCK_SIZE` wrap and serve
  block 0 at a huge offset; it now returns an empty block (EOF).
- **Probe HEAD with GET fallback (`http_probe`)**: signed CDN URLs behind
  `huggingface.co/.../resolve/` (Xet bridge `cas-bridge.xethub.hf.co`) can
  refuse HEAD (403/405) or lose it on a redirect hop, which left
  `/page/status` unreadable forever. `ensure_metadata` now calls
  `http_probe`: HEAD first, then on transport failure or a 403/405/501
  answer a 1-byte ranged GET capped to 1 MB of body (`HTTP_MODE_META`;
  `CURLE_FILESIZE_EXCEEDED` in that mode publishes the headers instead of
  failing).
