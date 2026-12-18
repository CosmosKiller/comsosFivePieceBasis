#!/usr/bin/env bash
# Build CosmOS SKU5 C6 Hosted network adapter (Wi‑Fi/BLE only; ADR-017).
#
# Application logic lives on the P4. This image is Espressif's stock
# network_adapter from esp-port-for-amazon-kvs-sdk.
#
# Stages network_adapter.bin into p4_app/slave_fw_bin/ so a subsequent
# P4 flash + boot can push it to C6 over Hosted SDIO (no Prog-C6) when
# the on-board slave already runs Hosted.
set -euo pipefail

: "${KVS_SDK_PATH:?set KVS_SDK_PATH (esp-port-for-amazon-kvs-sdk)}"
: "${IDF_PATH:?source ESP-IDF export.sh first}"

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
APP="$KVS_SDK_PATH/examples/network_adapter"
STAGE="$REPO_ROOT/iotDoorIntercom/p4_app/slave_fw_bin"

cd "$APP"
idf.py set-target esp32c6
idf.py build

mkdir -p "$STAGE"
cp -f "$APP/build/network_adapter.bin" "$STAGE/network_adapter.bin"
echo "C6 network_adapter artifact: $APP/build/network_adapter.bin"
echo "Staged for P4→C6 Hosted OTA: $STAGE/network_adapter.bin"
echo "First-time / recovery flash still uses Prog-C6; updates use SDIO OTA after P4 flash."
