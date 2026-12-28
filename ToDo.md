<!--
SPDX-License-Identifier: GPL-3.0-or-later
SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
-->

- [x] Phase 5.3: API routes `/agent`, `/upgrade` (→ /orchestrate) and
      `/train` (→ /db) added to gnuai-api (2026-12-02).  Tests:
      `test_api.sh` (host, 11/11), `test_api_e2e.sh` (Hurd VM, python3
      client): /health, POST /run+/conversation+/agent+/train+/upgrade,
      GET /metrics consistent with /db, clean 404.
