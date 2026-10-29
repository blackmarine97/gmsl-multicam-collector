#!/usr/bin/env bash
# Send an MQTT control command and print the ack.
#   scripts/send_command.sh set_fps '{"fps":25}'
#   scripts/send_command.sh stop_recording
# Uses the mosquitto container from docker-compose (no local MQTT tools needed).
# Set LOCAL=1 to use locally installed mosquitto_pub/sub instead.
set -euo pipefail
DEVICE="${DEVICE:-gmsl-sim-01}"
CMD="${1:?usage: send_command.sh <command> [params-json]}"
PARAMS="${2:-{\}}"
ID="cli-$(date +%s%N)"
PAYLOAD="{\"id\":\"$ID\",\"command\":\"$CMD\",\"params\":$PARAMS}"

if [[ "${LOCAL:-0}" == "1" ]]; then
    PUB=(mosquitto_pub -h "${MQTT_HOST:-localhost}"); SUB=(mosquitto_sub -h "${MQTT_HOST:-localhost}")
else
    PUB=(docker compose exec -T mosquitto mosquitto_pub); SUB=(docker compose exec -T mosquitto mosquitto_sub)
fi

# Subscribe first so the ack cannot be missed; wait for exactly one message (5 s timeout).
"${SUB[@]}" -t "gmsl/$DEVICE/cmd/ack" -C 1 -W 5 &
SUB_PID=$!
sleep 0.3
"${PUB[@]}" -t "gmsl/$DEVICE/cmd" -q 1 -m "$PAYLOAD"
echo ">> $PAYLOAD"
wait $SUB_PID || echo "(no ack within 5 s — is the collector connected?)"
