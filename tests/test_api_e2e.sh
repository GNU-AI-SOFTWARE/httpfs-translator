#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>
#
# Phase 5.3 acceptance (E2E): gnuai-api on the Hurd VM, against the
# real /orchestrate and /db nodes — POST /run /conversation /train
# /upgrade /agent, GET /metrics /health, clean 404, and metrics
# coherent with /db.  Skips (77) outside the VM (needs GNUAI_VM_TEST=1
# and mounted /orchestrate + /db).  No curl on the VM: python3 speaks
# HTTP here.

set -u
cd "$(dirname "$0")/.."

HERE=$(cd "$(dirname "$0")" && pwd)
# shared VM/host environment: on the VM ORC=/orchestrate DB=/db; on a
# Linux host both are emulated (file pairs + persistent engines + a
# disposable PostgreSQL) by the orchestrator harness
# HERE is this repo's root (the cd above moved there), so the
# checkout root is its parent
GNUAI_ROOT=${GNUAI_ROOT:-$(cd "$HERE/.." && pwd)}
# fall back to the checkout root when GNUAI_ROOT points elsewhere
[ -f "$GNUAI_ROOT/orchestrator-translator/tests/e2e-env.sh" ] \
    || GNUAI_ROOT=$(cd "$HERE/.." && pwd)
. "$GNUAI_ROOT/orchestrator-translator/tests/e2e-env.sh"
trap host_cleanup EXIT INT TERM

BIN=src/gnuai-api
[ -x "$BIN" ] || { echo "test_api_e2e: SKIP: $BIN not built"; exit 77; }
command -v python3 >/dev/null 2>&1 || { echo "test_api_e2e: SKIP: no python3"; exit 77; }

PORT=${GNUAI_API_E2E_PORT:-$(python3 -c 'import socket
s = socket.socket()
s.bind(("127.0.0.1", 0))
print(s.getsockname()[1])
s.close()' 2>/dev/null || echo 18097)}
"$BIN" --port $PORT --orchestrate "$ORC" --db "$DB" 2>/tmp/api-e2e.log &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
sleep 1
kill -0 $SRV 2>/dev/null || { echo "test_api_e2e: FAIL: server died"; cat /tmp/api-e2e.log; exit 1; }
# Wait until the server process is really up: under QEMU the listen()
# can lag behind the process start and the first request would race it
# (flake seen in the chaos report).  Poll the log line instead of
# opening a probe connection (an empty connection can wedge the
# sequential accept loop on Hurd).
i=0; while [ $i -lt 20 ]; do
    grep -q "listening on" /tmp/api-e2e.log 2>/dev/null && break
    kill -0 $SRV 2>/dev/null || break
    sleep 0.5; i=$((i+1))
done

python3 - "$PORT" "$DBW" "$DBR" <<'PYEOF' || exit 1
import http.client, json, sys, time

port = int(sys.argv[1])
fail = []

def req(method, path, body=None):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=240)
    c.request(method, path, body=body,
              headers={"Content-Type": "application/json"} if body else {})
    r = c.getresponse()
    data = r.read().decode()
    c.close()
    return r.status, data

def check(desc, cond, extra=""):
    if not cond:
        fail.append(f"{desc} {extra}")

# GET /health
code, body = req("GET", "/health")
check("health 200", code == 200, f"got {code}")
check("health body", '"status": "ok"' in body, body)

# POST /run -> submitted with a run_id, then status goes done
code, body = req("POST", "/run",
                 '{"instances": 2, "topologies": ["4,4,2"], "input": [0.5,0.6,0.7,0.8], "aggregate": "mean"}')
check("run 200", code == 200, f"got {code}: {body}")
run_id = None
try:
    run_id = json.loads(body).get("run_id")
except Exception:
    pass
check("run has run_id", run_id is not None, body)

for _ in range(30):
    code, body = req("GET", "/status")
    try:
        st = json.loads(body).get("state")
    except Exception:
        st = None
    if st in ("done", "failed", "idle"):
        break
    time.sleep(1)
check("status settles", st in ("done", "failed", "idle"), f"state={st}")

# POST /conversation (1 round) -> run_id
code, body = req("POST", "/conversation",
                 '{"command": "conversation", "rounds": 1, "run": {"instances": 2, "topologies": ["4,4,2"], "input": [0.5,0.6,0.7,0.8], "aggregate": "mean"}}')
check("conversation 200", code == 200, f"got {code}: {body}")
check("conversation has run_id", '"run_id"' in body, body)

# POST /agent -> run_id
code, body = req("POST", "/agent", '{"command": "agent", "goal": "ping", "max_turns": 2}')
check("agent 200", code == 200, f"got {code}: {body}")
check("agent has run_id", '"run_id"' in body, body)

# POST /train -> /db row (ok or duplicate: idempotent)
code, body = req("POST", "/train",
                 '{"table": "training_data", "row": {"source_url": "api-e2e://t1", "content": "api e2e", "checksum": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}}')
check("train 200", code == 200, f"got {code}: {body}")
check("train ok or duplicate", '"ok"' in body or '"duplicate"' in body, body)

# POST /upgrade (canary) -> the orchestrator answers JSON
code, body = req("POST", "/upgrade",
                 '{"command": "canary", "model": "/tmp/nope.nn", "run": {"instances": 1, "topologies": ["4,4,2"], "input": [0.5,0.6,0.7,0.8], "aggregate": "mean"}}')
check("upgrade 200", code == 200, f"got {code}: {body}")
try:
    json.loads(body)
    check("upgrade body is JSON", True)
except Exception:
    check("upgrade body is JSON", False, body)

# 404 is clean JSON
code, body = req("GET", "/nope")
check("404", code == 404, f"got {code}")
check("404 body", '"not found"' in body, body)

# GET /metrics coherent with /db: gnuai_runs_total == count of runs rows
code, body = req("GET", "/metrics")
check("metrics 200", code == 200, f"got {code}")
m = None
for line in body.splitlines():
    if line.startswith("gnuai_runs_total "):
        m = int(line.split()[1])
check("metrics has runs_total", m is not None, body[:200])

c = http.client.HTTPConnection("127.0.0.1", port, timeout=240)
# /db is a translator node, not HTTP: query it through the API is not
# possible; read the count via the orchestrator history instead — the
# metrics counter itself is built from the /db count, so compare with
# the runs count exposed by /db through a direct node write below.
db = open(sys.argv[2], "a")
db.write('{"select": "runs", "limit": 1000}\n')
db.close()
time.sleep(1)
with open(sys.argv[3]) as f:
    dbody = f.read()
try:
    dcount = json.loads(dbody.strip().splitlines()[-1])["count"]
except Exception:
    dcount = None
check("db count readable", dcount is not None, dbody[:200])
if m is not None and dcount is not None:
    check("metrics == /db runs count", m == dcount, f"metrics={m} db={dcount}")

if fail:
    for f in fail:
        print("test_api_e2e: FAIL:", f)
    sys.exit(1)
print("test_api_e2e: OK")
PYEOF
rc=$?
[ $rc = 0 ] && echo "test_api_e2e: OK"
exit $rc
