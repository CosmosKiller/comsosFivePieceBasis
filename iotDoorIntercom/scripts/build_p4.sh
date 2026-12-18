#!/usr/bin/env bash
# Build CosmOS SKU5 P4 monolith (Matter + RTSP + GPIO; ADR-017).
# Run scripts/build_c6.sh first so slave_fw_bin/network_adapter.bin is staged
# for Hosted SDIO OTA into the C6 (no Prog-C6 when slave already has Hosted).
set -euo pipefail

: "${ESP_MATTER_PATH:?set ESP_MATTER_PATH}"
: "${IDF_PATH:?source ESP-IDF export.sh first}"
: "${KVS_SDK_PATH:?set KVS_SDK_PATH (esp-port-for-amazon-kvs-sdk; Hosted 2.12 host)}"

# CHIP/GN toolchain (same as other CosmOS Matter apps).
# shellcheck source=/dev/null
. "$ESP_MATTER_PATH/export.sh"

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
export COSMOS_FIVE_PIECE_PATH="${COSMOS_FIVE_PIECE_PATH:-$REPO_ROOT}"
export ESP_MATTER_DEVICE_PATH="${ESP_MATTER_DEVICE_PATH:-$ESP_MATTER_PATH/device_hal/device/hollow}"

APP="$REPO_ROOT/iotDoorIntercom/p4_app"
SLAVE_BIN="$APP/slave_fw_bin/network_adapter.bin"
if [[ ! -f "$SLAVE_BIN" ]]; then
  echo "warning: $SLAVE_BIN missing — run ./scripts/build_c6.sh so P4 can stage C6 OTA" >&2
fi

cd "$APP"
idf.py set-target esp32p4
idf.py build
echo "P4 artifact: $APP/build/cosmos_sku5_p4.bin"
if [[ -f "$SLAVE_BIN" ]]; then
  echo "C6 OTA payload will flash into slave_fw @ 0x830000 with idf.py flash"
fi
