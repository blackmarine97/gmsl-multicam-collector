#!/usr/bin/env bash
# End-to-end demo without Docker:
#   1. start the status server (Python, stdlib only) on :8080
#   2. run the collector at full spec (4ch, 1920x1080, 30 fps) for DURATION s
#   3. verify sync + H.264 structure from the files it wrote
#   4. show what the server received
# MQTT is disabled unless MQTT_HOST is set (e.g. MQTT_HOST=localhost with a local mosquitto).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${BIN:-$ROOT/build/src/gmsl_collector}"
OUT="${OUT:-$ROOT/output-demo}"
DURATION="${DURATION:-30}"
SYNC_MODE="${SYNC_MODE:-fsync}"
PORT="${PORT:-8080}"

[[ -x "$BIN" ]] || { echo "collector not built: run scripts/run_tests.sh or cmake --build build"; exit 2; }
mkdir -p "$OUT"  # every run gets its own run_* folder in it; nothing already there is deleted

python3 "$ROOT/server/status_server.py" --port "$PORT" --data-dir "$OUT/status-server" --quiet &
SERVER_PID=$!
trap 'kill $SERVER_PID 2>/dev/null || true' EXIT
sleep 0.5

MQTT_ARGS=(--no-mqtt)
[[ -n "${MQTT_HOST:-}" ]] && MQTT_ARGS=(--mqtt-host "$MQTT_HOST")

"$BIN" --config "$ROOT/config/default.json" --output "$OUT" --duration "$DURATION" \
       --sync-mode "$SYNC_MODE" --segment 10 --status-url "http://127.0.0.1:$PORT" "${MQTT_ARGS[@]}"

echo; python3 "$ROOT/scripts/verify_sync.py" "$OUT" --json "$OUT/verify_report.json" || VERIFY_FAILED=1
echo; python3 "$ROOT/scripts/inspect_h264.py" "$OUT" | tail -5

echo; echo "== status server: devices"
curl -s "http://127.0.0.1:$PORT/api/v1/devices"; echo
echo "== latest status (sync section)"
curl -s "http://127.0.0.1:$PORT/status" |
    python3 -c 'import json,sys; d=json.load(sys.stdin); print(json.dumps({"state":d["state"],"sync":d["sync"],"files":d["storage"].get("filesClosed")}, indent=2))'
exit "${VERIFY_FAILED:-0}"
