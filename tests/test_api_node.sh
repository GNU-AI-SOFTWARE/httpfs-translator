# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>

#!/bin/sh
set -u
cd "$(dirname "$0")/.."
BIN=src/gnuai-api-translator
[ -x "$BIN" ] || { echo "api-node: SKIP: $BIN not built"; exit 77; }
# the Hurd trivfs build only runs as a mounted translator; its stdio
# mode answers "Must be started as a translator" -> SKIP (77), the
# mounted /api node is covered by the VM e2e instead
if printf 'GET /health HTTP/1.1\r\n\r\n' | "$BIN" 2>&1 | grep -q 'Must be started as a translator'; then
    echo "api-node: SKIP: translator build has no stdio mode"
    exit 77
fi
D=$(mktemp -d /tmp/api-node-XXXXXX)
trap 'rm -rf "$D"' EXIT
printf '{"state": "done", "run_id": 42}\n' > "$D/orch"
: > "$D/db"
FAIL=0
# POST /run with body -> forwarded to orch node
printf 'POST /run HTTP/1.1\r\nContent-Length: 11\r\n\r\n{"a": 1234}' | "$BIN" --orchestrate "$D/orch" --db "$D/db" > "$D/r1"
grep -q 'HTTP/1.1 200 OK' "$D/r1" || { echo "FAIL status"; cat "$D/r1"; FAIL=1; }
grep -q '"run_id": 42' "$D/r1" || { echo "FAIL body"; cat "$D/r1"; FAIL=1; }
grep -q '{"a": 1234}' "$D/orch" || { echo "FAIL node got command"; FAIL=1; }
# GET /health needs no node
printf 'GET /health HTTP/1.1\r\n\r\n' | "$BIN" --orchestrate /nope --db /nope > "$D/r2"
grep -q '"status": "ok"' "$D/r2" || { echo "FAIL health"; cat "$D/r2"; FAIL=1; }
# 404
printf 'GET /nope HTTP/1.1\r\n\r\n' | "$BIN" --orchestrate "$D/orch" > "$D/r3"
grep -q '404 Not Found' "$D/r3" || { echo "FAIL 404"; FAIL=1; }
# 502 when node absent
printf 'POST /run HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}' | "$BIN" --orchestrate /nope > "$D/r4"
grep -q '502 Bad Gateway' "$D/r4" || { echo "FAIL 502"; cat "$D/r4"; FAIL=1; }
# malformed request -> 400
printf 'garbage' | "$BIN" > "$D/r5"
grep -q '400 Bad Request' "$D/r5" || { echo "FAIL 400"; cat "$D/r5"; FAIL=1; }
[ $FAIL = 0 ] && echo "api-node: OK" || exit 1
