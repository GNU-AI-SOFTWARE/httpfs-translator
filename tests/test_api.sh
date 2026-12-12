# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>

#!/bin/sh
# test_api.sh — phase E4: gnuai-api serves the translator nodes over
# HTTP/JSON.  The test uses plain files as fake nodes (the API writes
# the command into the file and reads the file back, so the seeded
# answer is part of the response), plus /health and a 404 route.
set -u
cd "$(dirname "$0")/.."
BIN=src/gnuai-api
[ -x "$BIN" ] || { echo "test_api: SKIP: $BIN not built"; exit 77; }
command -v curl >/dev/null 2>&1 || { echo "test_api: SKIP: no curl"; exit 77; }

TMPD=$(mktemp -d /tmp/gnuai-api-test-XXXXXX)
trap 'kill $SRV 2>/dev/null; rm -rf "$TMPD"' EXIT
PORT=18099

# fake /orchestrate node: the answer the node would give
printf '{"state": "done", "run_id": 7}\n' > "$TMPD/orch"
: > "$TMPD/db"

"$BIN" --port $PORT --orchestrate "$TMPD/orch" --db "$TMPD/db" 2>"$TMPD/srv.log" &
SRV=$!
sleep 1
kill -0 $SRV 2>/dev/null || { echo "FAIL: server died"; cat "$TMPD/srv.log"; exit 1; }

FAIL=0
check() { # check <desc> <haystack-file> <needle>
    if ! grep -qF "$3" "$2"; then
        echo "FAIL: $1 (missing: $3)"; cat "$2"; FAIL=1
    fi
}

# /health needs no node
curl -sf "http://127.0.0.1:$PORT/health" > "$TMPD/health.out"
check "health" "$TMPD/health.out" '"status": "ok"'

# POST /run forwards the body to the node and returns its answer
curl -sf -X POST "http://127.0.0.1:$PORT/run" \
     -d '{"instances": 1, "topologies": ["2,4,1"], "input": [0.5, 0.3], "aggregate": "mean"}' \
     > "$TMPD/run.out"
check "run returns node answer" "$TMPD/run.out" '"run_id": 7'
# the command was written to the node file
check "command reached the node" "$TMPD/orch" '"topologies": ["2,4,1"]'

# GET /status sends a default command object
curl -sf "http://127.0.0.1:$PORT/status" > "$TMPD/status.out"
check "status returns node answer" "$TMPD/status.out" '"run_id": 7'
check "status sent default command" "$TMPD/orch" '{"command": "status"}'

# POST /feedback goes to the /db node
curl -sf -X POST "http://127.0.0.1:$PORT/feedback" -d '{"good": true}' > "$TMPD/fb.out"
check "feedback reached /db" "$TMPD/db" '{"good": true}'

# GET /metrics is forwarded with a Prometheus content type
printf '# TYPE gnuai_runs_total counter\ngnuai_runs_total 3\n' > "$TMPD/orch"
curl -sf "http://127.0.0.1:$PORT/metrics" > "$TMPD/metrics.out"
check "metrics body" "$TMPD/metrics.out" 'gnuai_runs_total 3'
ctype=$(curl -sI "http://127.0.0.1:$PORT/metrics" | grep -i '^Content-Type:')
case "$ctype" in *text/plain*) ;; *) echo "FAIL: metrics content-type: $ctype"; FAIL=1;; esac

# unknown route is a clean 404 JSON
code=$(curl -s -o "$TMPD/nf.out" -w '%{http_code}' "http://127.0.0.1:$PORT/nope")
[ "$code" = "404" ] || { echo "FAIL: 404 expected, got $code"; FAIL=1; }
check "404 body" "$TMPD/nf.out" '"not found"'

# --- phase 5.3: /conversation, /agent, /upgrade go to /orchestrate -----
printf '{"command": "conversation", "rounds": 1, "run_id": 9}\n' > "$TMPD/orch"
curl -sf -X POST "http://127.0.0.1:$PORT/conversation" \
     -d '{"command": "conversation", "rounds": 1, "run": {"instances": 1, "topologies": ["2,4,1"], "input": [0.5, 0.3], "aggregate": "mean"}}' \
     > "$TMPD/conv.out"
check "conversation returns node answer" "$TMPD/conv.out" '"run_id": 9'
check "conversation command reached /orchestrate" "$TMPD/orch" '"command": "conversation"'

curl -sf -X POST "http://127.0.0.1:$PORT/agent" \
     -d '{"command": "agent", "goal": "ping"}' > "$TMPD/agent.out"
check "agent reached /orchestrate" "$TMPD/orch" '"command": "agent"'

curl -sf -X POST "http://127.0.0.1:$PORT/upgrade" \
     -d '{"command": "canary", "model": "/tmp/m.nn", "run": {"instances": 1, "topologies": ["2,4,1"], "input": [0.5, 0.3], "aggregate": "mean"}}' \
     > "$TMPD/upg.out"
check "upgrade (canary) reached /orchestrate" "$TMPD/orch" '"command": "canary"'

# --- phase 5.3: /train goes to the /db node ----------------------------
curl -sf -X POST "http://127.0.0.1:$PORT/train" \
     -d '{"table": "training_data", "row": {"source_url": "test://t", "content": "x", "checksum": "abc"}}' \
     > "$TMPD/train.out"
check "train reached /db" "$TMPD/db" '"source_url": "test://t"'

if [ "$FAIL" = 0 ]; then
    echo "test_api: OK"
    exit 0
fi
exit 1
