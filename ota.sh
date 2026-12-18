#!/usr/bin/env bash
# Upload the built firmware over WiFi.
#   ./ota.sh [host]            host defaults to esp32-airplay.local
#   OTA_TOKEN=... ./ota.sh     if CONFIG_OTA_TOKEN is set in menuconfig
set -euo pipefail
HOST="${1:-esp32-airplay.local}"
BIN="$(dirname "$0")/build/esp32_airplay_colormusic.bin"
[ -f "$BIN" ] || { echo "no $BIN, run idf.py build first" >&2; exit 1; }

echo "before: $(curl -fsS --max-time 5 "http://$HOST/")"
curl -fS --max-time 120 -H "X-OTA-Token: ${OTA_TOKEN:-}" \
     -H "Content-Type: application/octet-stream" \
     --data-binary @"$BIN" "http://$HOST/ota"
echo "waiting for reboot..."
for _ in $(seq 1 30); do
  sleep 2
  if out=$(curl -fsS --max-time 3 "http://$HOST/" 2>/dev/null); then echo "after:  $out"; exit 0; fi
done
echo "device did not come back within 60 s" >&2; exit 1
