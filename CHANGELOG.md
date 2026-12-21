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
- gnuai-api : version HTTP validée, Content-Length dupliqué refusé, Transfer-Encoding refusé, 413 au lieu d'un clamp silencieux ; le chemin GET est échappé dans l'objet commande (anti-injection JSON)

## [0.1.1] — 2026-11-22

## [0.1.0] — 2026-11-22

## [Unreleased]

### Fixed
- build Hurd : `processor_name_array_t` déclaré avant tout header mach
  dans api-trivfs-hooks.c
- `api-core.c` node_roundtrip : support des paires .in/.out (émulation
  host des nœuds), offset de lecture pris AVANT l'écriture, vrai sleep
  anti busy-spin, NODE_READ_TIMEOUT_MS 3 s -> 30 s

### Added
- `tests/test_api_e2e.sh` tourne aussi sur le host (harnais partagé
  orchestrator/tests/e2e-env.sh) — plus de SKIP hors VM


### Ajouté (post-0.1.2)

- **Robustesse** : `parserfs` — plus d'écriture au-delà du mapping
  dirent 64 Ko, plus de deadlock `..` à la racine ; `gnuai-api` — ligne de
  requête > 4 Ko répond 414 (anti-deadlock), méthodes inconnues → 405,
  longueurs de send_all corrigées, 404 avec chemin échappé en JSON
- `tests/test_security_api.sh` : HTTP hostile (chemins cités/longs,
  body 1 MiB, Content-Length menteur, méthode interdite)

### Modifié

- **Reset de version à 0.1.0** : la v1.0.0 avait été coupée par le tail d'un
  bootstrap raté (avant le merge des PRs de versioning). `VERSION` repasse à
  0.1.0, la section `## [1.0.0]` devient `## [0.1.0]` et le tag `v1.0.0` est
  supprimé ; le versionnage itératif repart de 0.1.0 → 0.1.1 → …

### Ajouté

- **Versionnage itératif** : `scripts/release.sh iterate` (bump patch auto à
  chaque itération : 0.1.0 → 0.1.1 → 0.1.2 …, `--all` pour toute la pile),
  helper `scripts/version.sh` (`--next`, `--check`), doc `docs/VERSIONING.md`
  (section « Versionnage itératif »).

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
