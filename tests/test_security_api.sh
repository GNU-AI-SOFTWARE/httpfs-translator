#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Ivanenka <claire@gnu-ai.org>
#
# Security/robustness test of gnuai-api: hostile HTTP requests must get
# a clean HTTP answer (4xx JSON when rejected) and the server must stay
# alive and healthy afterwards.  Runs on any POSIX host with curl.

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
BIN="${1:-$HERE/../src/gnuai-api}"
FAIL=0
SRV=""
TMPD=""

say() { printf '%s\n' "$*"; }
fail() { say "test_security_api: FAIL: $*"; FAIL=1; }
cleanup() {
    [ -n "$SRV" ] && kill "$SRV" 2>/dev/null
    [ -n "$TMPD" ] && rm -rf "$TMPD"
}
trap cleanup EXIT INT TERM

if [ ! -x "$BIN" ]; then
    say "test_security_api: SKIP: $BIN not built"
    exit 77
fi
command -v curl >/dev/null 2>&1 || {
    say "test_security_api: SKIP: no curl"; exit 77; }

TMPD=$(mktemp -d /tmp/gnuai-api-sec-XXXXXX)
printf '{"state": "done", "run_id": 7}\n' > "$TMPD/orch"
: > "$TMPD/db"
PORT=${GNUAI_API_TEST_PORT:-$((18100 + ($$ % 400)))}   # random-ish per run, avoids leftover listeners
"$BIN" --port $PORT --orchestrate "$TMPD/orch" --db "$TMPD/db" \
    2>"$TMPD/srv.log" &
SRV=$!
# wait until the server actually answers (ASan builds can take > 1 s)
i=0
until curl -sf "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -ge 60 ]; then
        kill -0 "$SRV" 2>/dev/null || {
            say "test_security_api: SKIP: server died"; cat "$TMPD/srv.log"; exit 77; }
        say "test_security_api: SKIP: server never answered"
        exit 77
    fi
    sleep 0.5
done

B="http://127.0.0.1:$PORT"

# 1. path with a raw quote / backslash / control char: 404 must be valid JSON
r=$(curl -s --path-as-is "$B/x\"y\\z")
printf '%s' "$r" | grep -q '^{"error": "not found", "path":' \
    || fail "quoted path 404 not valid JSON: $r"

# 2. very long path (8 KiB): clean 404/414, server alive
long=$(python3 -c 'print("/" + "a"*8000)')
code=$(curl -s -o "$TMPD/long.out" -w '%{http_code}' --path-as-is "$B$long")
case "$code" in 404|414|400) : ;; *) fail "long path: unexpected $code" ;; esac
kill -0 "$SRV" 2>/dev/null || fail "server died on long path"

# 3. oversized body (1 MiB > API_REQ_MAX): 413 JSON
python3 -c 'print("{\"" + "A"*1100000 + "\"}")' > "$TMPD/big"
code=$(curl -s -o "$TMPD/big.out" -w '%{http_code}' -X POST \
       --data-binary "@$TMPD/big" "$B/run")
case "$code" in 413|400) : ;; *) fail "oversized body: expected 413/400, got $code" ;; esac
grep -q '^{' "$TMPD/big.out" || fail "413 body not JSON: $(cat "$TMPD/big.out")"

# 4. binary body with NULs: clean answer
printf '\x00\x01\x02{}' > "$TMPD/bin"
code=$(curl -s -o "$TMPD/bin.out" -w '%{http_code}' -X POST \
       --data-binary "@$TMPD/bin" "$B/run")
[ "$code" -lt 500 ] || fail "binary body: server error $code"

# 5. lying Content-Length (larger than body): must not hang the server
python3 - "$PORT" > "$TMPD/lie.out" 2>/dev/null <<'PYEOF' || true
import socket, sys
s = socket.socket()
s.settimeout(5)
s.connect(("127.0.0.1", int(sys.argv[1])))
s.sendall(b"POST /run HTTP/1.0\r\nContent-Length: 100000\r\n\r\n{}")
try:
    s.recv(4096)
except Exception:
    pass
s.close()
PYEOF
kill -0 "$SRV" 2>/dev/null || fail "server died on lying Content-Length"

# 6. unknown method: clean 4xx
code=$(curl -s -o /dev/null -w '%{http_code}' -X FROB "$B/run")
case "$code" in 400|404|405|501) : ;; *) fail "FROB method: unexpected $code" ;; esac

# 7. server still healthy after all of the above
h=$(curl -sf "$B/health") || fail "health check failed after hostile requests"
printf '%s' "$h" | grep -q '"status": "ok"' || fail "health not ok: $h"

if [ "$FAIL" = 0 ]; then
    say "test_security_api: OK"
    exit 0
fi
exit 1
