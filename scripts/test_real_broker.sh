#!/usr/bin/env bash
# End-to-end test against a REAL Mosquitto broker (the C++ tests use an in-process fake).
# Needs mosquitto, mosquitto_pub and mosquitto_sub on PATH; TLS parts also need openssl
# and a collector built with -DGMSL_ENABLE_TLS=ON (skipped otherwise).
#
#   scripts/test_real_broker.sh [path/to/gmsl_collector]
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$(realpath "${1:-$ROOT/build/src/gmsl_collector}")"
WORK="$(mktemp -d)"
PORT=18830
TLS_PORT=18831
DEVICE=broker-test
FAILED=0
PIDS=()

cleanup() { kill "${PIDS[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$WORK"; }
trap cleanup EXIT
cd "$WORK" || exit 2

check() {  # check <name> <actual> <expected substring>
    if [[ "$2" == *"$3"* ]]; then
        echo "  [PASS] $1"
    else
        echo "  [FAIL] $1: expected '$3', got '${2:0:160}'"
        FAILED=1
    fi
}

start_broker() { mosquitto -c "$1" > "broker-$$.log" 2>&1 & BROKER=$!; PIDS+=("$BROKER"); sleep 0.5; }
start_collector() {  # start_collector <output dir> [args...]
    local out=$1; shift
    "$BIN" --device-id "$DEVICE" --output "$out" --resolution 320x240 --channels 2 --no-status --log-level warn "$@" > "$out.log" 2>&1 &
    COLLECTOR=$!; PIDS+=("$COLLECTOR"); sleep 1.5
}
# Publishes a command and returns the ack: request <pub/sub args...> -- <payload>
request() {
    local args=()
    while [[ "$1" != "--" ]]; do args+=("$1"); shift; done
    shift
    mosquitto_sub "${args[@]}" -t "gmsl/$DEVICE/cmd/ack" -C 1 -W 3 > ack.txt 2>&1 &
    local sub=$!
    sleep 0.3
    mosquitto_pub "${args[@]}" -q 1 -t "gmsl/$DEVICE/cmd" -m "$1"
    wait $sub
    cat ack.txt
}

printf 'listener %s 127.0.0.1\nallow_anonymous true\n' "$PORT" > plain.conf

echo "== plain MQTT"
start_broker plain.conf
start_collector out --mqtt-host 127.0.0.1 --mqtt-port "$PORT"
A=(-h 127.0.0.1 -p "$PORT")
check "online is retained true" "$(mosquitto_sub "${A[@]}" -t "gmsl/$DEVICE/online" -C 1 -W 2)" "true"
check "ping is acknowledged" "$(request "${A[@]}" -- '{"id":"p1","command":"ping"}')" '"id":"p1"'
check "set_fps applies" "$(request "${A[@]}" -- '{"command":"set_fps","params":{"fps":25}}')" '"ok":true'
check "out-of-range fps rejected" "$(request "${A[@]}" -- '{"command":"set_fps","params":{"fps":120}}')" '"ok":false'
check "number overflow still answered" "$(request "${A[@]}" -- '{"command":"set_fps","params":{"fps":1e400}}')" '"ok":false'

mosquitto_sub "${A[@]}" -t "gmsl/$DEVICE/event" -C 2 -W 6 > events.txt 2>&1 &
EVENTS=$!
sleep 0.3
check "link failure injected" "$(request "${A[@]}" -- '{"command":"inject_link_failure","params":{"channel":1,"seconds":0.5}}')" '"ok":true'
wait $EVENTS
check "channel down event" "$(sed -n 1p events.txt)" '"state":"down"'
check "channel recovery event" "$(sed -n 2p events.txt)" '"state":"healthy"'

echo "== assignment topics: video/status and video/control"
# Shared-topic command: shared <payload>; prints the ack from video/control/ack
shared() {
    mosquitto_sub "${A[@]}" -t video/control/ack -C 1 -W 3 > shared_ack.txt 2>&1 &
    local sub=$!
    sleep 0.3
    mosquitto_pub "${A[@]}" -q 1 -t video/control -m "$1"
    wait $sub
    cat shared_ack.txt
}
VSTATUS=$(mosquitto_sub "${A[@]}" -t video/status -C 1 -W 8)
check "video/status carries the status" "$VSTATUS" "\"deviceId\":\"$DEVICE\""
check "video/status has the spec sections" "$VSTATUS" '"sync_status":{'
check "bare stop on video/control" "$(shared stop)" '"ok":true'
check "recording really stopped" "$(request "${A[@]}" -- '{"command":"ping"}')" '"recording":false'
check "JSON start on video/control" "$(shared '{"command":"start"}')" '"ok":true'
check "unknown word is rejected" "$(shared launch)" '"ok":false'

echo "== a stored (retained) command"
mosquitto_pub "${A[@]}" -q 1 -r -t video/control -m stop; sleep 0.3
check "sent live, it works" "$(request "${A[@]}" -- '{"command":"ping"}')" '"recording":false'
MAIN=$COLLECTOR
start_collector stored --mqtt-host 127.0.0.1 --mqtt-port "$PORT" --device-id stored-01
DEVICE_WAS=$DEVICE; DEVICE=stored-01
check "a later start is not stopped by it" "$(request "${A[@]}" -- '{"command":"ping"}')" '"recording":true'
DEVICE=$DEVICE_WAS; kill -INT "$COLLECTOR"; wait "$COLLECTOR"; COLLECTOR=$MAIN
mosquitto_pub "${A[@]}" -r -n -t video/control

echo "== broker restart"
kill "$BROKER"; wait "$BROKER" 2>/dev/null; sleep 1
start_broker plain.conf
sleep 4
check "reconnected and resubscribed" "$(request "${A[@]}" -- '{"id":"r1","command":"ping"}')" '"id":"r1"'

echo "== shutdown"
kill -INT "$COLLECTOR"; wait "$COLLECTOR"; check "graceful exit" "$?" "0"
sleep 0.3
check "graceful stop announces offline" "$(mosquitto_sub "${A[@]}" -t "gmsl/$DEVICE/online" -C 1 -W 2)" "false"
start_collector out2 --mqtt-host 127.0.0.1 --mqtt-port "$PORT"
check "online again after restart" "$(mosquitto_sub "${A[@]}" -t "gmsl/$DEVICE/online" -C 1 -W 2)" "true"
kill -9 "$COLLECTOR"; wait "$COLLECTOR" 2>/dev/null; sleep 1
check "crash publishes the Will" "$(mosquitto_sub "${A[@]}" -t "gmsl/$DEVICE/online" -C 1 -W 2)" "false"

echo "== status server: GET /status and POST /control through the broker"
API=http://127.0.0.1:18080
python3 "$ROOT/server/status_server.py" --host 127.0.0.1 --port 18080 --data-dir apidata --quiet \
    --mqtt-host 127.0.0.1 --mqtt-port "$PORT" --control-timeout 3 > api-server.log 2>&1 &
SERVER=$!; PIDS+=("$SERVER")
sleep 0.7
api() {  # api <method> <path> [json body]; prints "<http code> <body>"
    curl -s -o api.out -w '%{http_code}' -X "$1" "$API$2" -H 'Content-Type: application/json' ${3:+-d "$3"}
    echo " $(cat api.out)"
}
printf '{"status":{"baseUrl":"%s","intervalSec":0.5,"allowShortInterval":true}}' "$API" > api.json
"$BIN" --config api.json --device-id "$DEVICE" --output api --resolution 320x240 --channels 2 --segment 1 \
    --mqtt-host 127.0.0.1 --mqtt-port "$PORT" --log-level warn > api.log 2>&1 &
COLLECTOR=$!; PIDS+=("$COLLECTOR")
sleep 2.5
STATUS="$(api GET /status)"
check "GET /status returns the device" "$STATUS" "\"deviceId\": \"$DEVICE\""
check "status lists saved files" "$STATUS" "\"file\": \"ch0/ch0_seg"
mosquitto_sub "${A[@]}" -t video/control -C 1 -W 4 > control_topic.txt 2>&1 &
WATCH=$!
sleep 0.3
check "POST /control stop is carried out" "$(api POST /control '{"command":"stop"}')" '"ok": true'
wait "$WATCH"
check "POST /control goes out on video/control" "$(cat control_topic.txt)" "\"deviceId\": \"$DEVICE\""
sleep 1
check "the next report shows idle" "$(api GET /status)" '"state": "idle"'
check "POST /control start is carried out" "$(api POST /control '{"command":"start"}')" "200 "
check "parameters pass through" "$(api POST /control '{"command":"set_fps","params":{"fps":25}}')" '"ok": true'
check "a rejected command is 422" "$(api POST /control '{"command":"set_fps","params":{"fps":120}}')" "422 "
kill -INT "$COLLECTOR"; wait "$COLLECTOR"
check "no device on the broker is 504" "$(api POST /control "{\"command\":\"stop\",\"deviceId\":\"$DEVICE\"}")" "504 "
kill "$BROKER"; wait "$BROKER" 2>/dev/null
check "no broker is 502" "$(api POST /control "{\"command\":\"stop\",\"deviceId\":\"$DEVICE\"}")" "502 "
kill "$SERVER"; wait "$SERVER" 2>/dev/null

echo '{"mqtt":{"tls":{"enabled":true}},"status":{"enabled":false}}' > probe.json
if ! "$BIN" --config probe.json --print-config > /dev/null 2>&1; then
    echo "== TLS: skipped (collector built without -DGMSL_ENABLE_TLS=ON)"
elif ! command -v openssl > /dev/null; then
    echo "== TLS: skipped (openssl not found)"
else
    echo "== MQTT over TLS"
    openssl req -x509 -newkey rsa:2048 -nodes -days 2 -keyout ca.key -out ca.crt -subj "/CN=gmsl-test-ca" 2> /dev/null
    openssl req -newkey rsa:2048 -nodes -keyout server.key -out server.csr -subj "/CN=localhost" 2> /dev/null
    printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\n' > san.ext
    openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 2 -extfile san.ext -out server.crt 2> /dev/null
    openssl req -x509 -newkey rsa:2048 -nodes -days 2 -keyout other.key -out other.crt -subj "/CN=untrusted-ca" 2> /dev/null
    printf 'listener %s 127.0.0.1\nallow_anonymous true\ncafile ca.crt\ncertfile server.crt\nkeyfile server.key\n' "$TLS_PORT" > tls.conf
    start_broker tls.conf
    T=(-h localhost -p "$TLS_PORT" --cafile ca.crt)

    tls_config() {  # tls_config <ca file> <host>
        printf '{"mqtt":{"host":"%s","port":%s,"tls":{"enabled":true,"caFile":"%s"}}}' "$2" "$TLS_PORT" "$1"
    }
    tls_config "$WORK/ca.crt" localhost > good.json
    start_collector tout --config good.json
    check "command over TLS" "$(request "${T[@]}" -- '{"id":"t1","command":"ping"}')" '"id":"t1"'
    python3 "$ROOT/server/status_server.py" --port 18081 --data-dir tlsdata --quiet --mqtt-host localhost \
        --mqtt-port "$TLS_PORT" --mqtt-tls-ca ca.crt > tls-api.log 2>&1 &
    PIDS+=("$!")
    sleep 0.7
    check "POST /control over TLS" "$(curl -s -d "{\"command\":\"ping\",\"deviceId\":\"$DEVICE\"}" http://127.0.0.1:18081/control)" '"ok": true'
    kill -INT "$COLLECTOR"; wait "$COLLECTOR"
    check "offline over TLS" "$(mosquitto_sub "${T[@]}" -t "gmsl/$DEVICE/online" -C 1 -W 2)" "false"

    tls_config "$WORK/other.crt" localhost > badca.json
    start_collector tbad --config badca.json --log-level debug
    check "untrusted CA is refused" "$(cat tbad.log)" "certificate verify failed"
    kill -INT "$COLLECTOR"; wait "$COLLECTOR"

    openssl req -newkey rsa:2048 -nodes -keyout wrong.key -out wrong.csr -subj "/CN=wrong" 2> /dev/null
    printf 'subjectAltName=DNS:wrong.example\n' > wrong.ext
    openssl x509 -req -in wrong.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 2 -extfile wrong.ext -out wrong.crt 2> /dev/null
    kill "$BROKER"; wait "$BROKER" 2>/dev/null
    printf 'listener %s 127.0.0.1\nallow_anonymous true\ncafile ca.crt\ncertfile wrong.crt\nkeyfile wrong.key\n' "$TLS_PORT" > wrong.conf
    start_broker wrong.conf
    start_collector twrong --config good.json --log-level debug
    check "host name mismatch is refused" "$(cat twrong.log)" "certificate verify failed"
    kill -INT "$COLLECTOR"; wait "$COLLECTOR"
    kill "$BROKER"; wait "$BROKER" 2>/dev/null

    echo "== HTTPS status reports with a bearer token"
    python3 "$ROOT/server/status_server.py" --host 127.0.0.1 --port 18443 --data-dir statusdata --quiet \
        --auth-token s3cret --tls-cert server.crt --tls-key server.key > status.log 2>&1 &
    PIDS+=("$!")
    sleep 0.7
    https_run() {  # https_run <name> <token> <ca file>; prints the exit code and reporting stats
        printf '{"status":{"baseUrl":"https://localhost:18443","caFile":"%s","authToken":"%s","intervalSec":0.3,"allowShortInterval":true},"mqtt":{"enabled":false}}' "$3" "$2" > "$1.json"
        "$BIN" --config "$1.json" --device-id "$DEVICE" --output "$1" --resolution 320x240 --channels 1 --duration 1.5 --log-level error > "$1.log" 2>&1
        echo "exit=$? $(python3 -c "import json;print(json.load(open(__import__('glob').glob('$1/run_*/run_summary.json')[0]))['statusReporting'])" 2>&1)"
    }
    GOOD="$(https_run hgood s3cret "$WORK/ca.crt")"
    check "reports accepted" "$GOOD" "'failed': 0"
    check "valid token exits cleanly" "$GOOD" "exit=0"
    # Regression: the server closing the connection used to kill the process with SIGPIPE.
    BAD="$(https_run hbad wrong "$WORK/ca.crt")"
    check "wrong token survives rejection" "$BAD" "exit=0"
    check "wrong token is reported" "$BAD" "HTTP 401"
    # cpp-httplib says "...verification failed", libcurl "SSL certificate problem: ...".
    UNTRUSTED="$(https_run huntrusted s3cret "$WORK/other.crt")"
    if [[ $UNTRUSTED == *"verification failed"* || $UNTRUSTED == *"certificate problem"* ]]; then
        check "untrusted certificate is refused" "$UNTRUSTED" ""
    else
        check "untrusted certificate is refused" "$UNTRUSTED" "verification failed"
    fi
fi

[[ $FAILED == 0 ]] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $FAILED
