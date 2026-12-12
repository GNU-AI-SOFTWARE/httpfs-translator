<!--
SPDX-License-Identifier: GPL-3.0-or-later
SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
-->

- [x] Phase 5.3 : routes API `/agent`, `/upgrade` (→ /orchestrate) et
      `/train` (→ /db) ajoutées à gnuai-api (2026-12-02).  Tests :
      `test_api.sh` (hôte, 11/11), `test_api_e2e.sh` (VM Hurd, client
      python3) : /health, POST /run+/conversation+/agent+/train+/upgrade,
      GET /metrics cohérent avec /db, 404 propre.
