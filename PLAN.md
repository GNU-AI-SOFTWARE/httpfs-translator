<!--
SPDX-License-Identifier: GPL-3.0-or-later
SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
-->

# Development Plan & Roadmap

## Phase 1: Foundation & Deterministic Testing Environment
- [ ] Prepare GitHub Actions workflow to run Debian GNU/Hurd inside QEMU.
- [ ] Write the core C test suite using **`libmicrohttpd` v1** to simulate a loopback (`127.0.0.1`) embedded HTTP server.
- [ ] Implement specific test endpoints: `Range` header support, truncated responses, HTTP error codes, static raw files for post-read SHA256 checksum validation.
- [ ] Ensure tests model atomic POSIX calls and remain completely environment-agnostic.

## Phase 2: Refactoring Core `httpfs` (Raw Transport)
- [x] Strip all HTML parsing code from the current `httpfs` implementation.
- [x] Optimize `libnetfs` callbacks to map POSIX calls cleanly and performantly to the network.
- [x] Implement a robust seek mechanism using HTTP `Range` headers to faithfully map `lseek`/`pread`.
- [x] Validate `httpfs` against the Phase 1 test suite (must reliably yield 100% raw bytes while handling EOF, timeouts, and disconnects).

## Phase 3: Content-Type Translators Architecture (The Parser Chain)
- [x] **`htmlfs`:** Develop the standalone DOM/HTML parsing translator and interface it to be stacked via `settrans` on top of `httpfs` (tolerant single-pass extractor: title, visible text, meta, headings, links).
- [x] **`jsonfs`:** Design and build the JSON translator to map JSON trees into Mach file system nodes (objects → directories, arrays → numbered entries, scalars → files).
- [x] **`csvfs` / `tsvfs`:** Develop interfaces to dynamically interpret structured text tables (RFC 4180 dialect, delimiter sniffing, row and column views; `tsvfs` is `csvfs` under its tab default).
- [x] Write dedicated test suites to verify correct I/O interactions between the transport translator (`httpfs`) and parser translators (`test_json`, `test_html`, `test_csv` unit tests plus the stacking section of `tests/smoke.sh`).
- [ ] Cluster operation from this phase onward: `httpfs` and the parser chain must be usable in a multi-node Hurd cluster — mounted on the orchestrator node, serving concurrent multi-user fetches with one seek/Range cursor per open file per reader, and the stacking behaviour (`httpfs` under `htmlfs`/`jsonfs`/`csvfs`) must not depend on a single-node topology.

## Phase 4: Evolution & Hardening
- [ ] Controlled migration of embedded tests from `libmicrohttpd` v1 to **`libmicrohttpd` v2**, leveraging new APIs for increased I/O determinism (e.g., complex fault-injection scenarios).
- [ ] Multi-task and multi-user operation: `httpfs` and the parser chain (`htmlfs`, `jsonfs`, `csvfs`/`tsvfs`) must serve concurrent readers and several users at once — one seek/Range cursor per open file per reader, no shared mutable state without locking, no user-serialized global state.
- [ ] Optimize Mach IPC and minimize buffer-copy overhead (memory-to-memory I/O) between `httpfs` and upstream content translators.

## Phase 5: Production Cluster & Performance
- [ ] Complete the cluster item from Phase 3: `httpfs` and the parser chain serve concurrent multi-user fetches on a multi-node Hurd cluster (2–5 nodes) — one seek/Range cursor per open file per reader, and stacking behaviour (`httpfs` under `htmlfs`/`jsonfs`/`csvfs`) independent of single-node topology.
- [ ] Production-level multi-task/multi-user hardening from Phase 4: locking audit, no user-serialized global state, fault-injection scenarios with libmicrohttpd v2.
- [ ] Optimize Mach IPC between `httpfs` and the stacked parser translators (zero-copy where possible), measured with the Phase 1 post-read SHA-256 endpoints.
- [ ] Range cache with coherence (ETag/Last-Modified revalidation), bounded memory.
- [ ] Acceptance: concurrent readers on 2+ nodes get byte-identical content (SHA-256), no cursor cross-talk between readers, no regression in the Phase 2 raw-transport suite.

## Phase 6: LLM Context Acquisition (Feeding the LLM)
- [ ] Fetched documents become the **context** of LLM prompts: the orchestrator (its phase 3) mounts `httpfs` on each URL of `/inference/request`, reads the raw bytes (or a parsed view via `htmlfs`/`jsonfs` stacked on top), and injects the excerpts as `params.context`, grounded in `/db/training_data`.
- [ ] Non-200 responses follow the documented retry/skip/abandon policy and never block the LLM answer (`grounded: "empty"` instead of a silent failure).
- [ ] Acceptance: in the Hurd VM, a prompt containing a URL yields an `/orchestrate/result` whose `sources` cite the fetched `source_url` with a checksum verifiable via `/db/training_data/<id>`; byte-identical fetches (SHA-256) across concurrent readers, per Phase 5.

## Design Notes

- **Cluster from phase 3**: as of orchestrator phase 3, the stack runs on multi-node Hurd clusters. `httpfs` itself needs no new contract — a translator mounted on the orchestrator node serves fetches for the remote instances too. The design rule is that neither the transport nor the parser chain may assume a single-node topology: one seek/Range cursor per open file per reader, no shared mutable state without locking.

