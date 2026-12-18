# Cosmos SKU5 — P4 monolith + C6 Wi‑Fi adapter (ADR-017)

| Role | SoC | Path | Artifact |
|------|-----|------|----------|
| Matter security + RTSP A/V + GPIO | ESP32-P4 | [`p4_app/`](p4_app/) | `cosmos_sku5_p4.bin` |
| Wi‑Fi / BLE Hosted adapter only | ESP32-C6 | `$KVS_SDK_PATH/examples/network_adapter` | `network_adapter.bin` |

```bash
export COSMOS_FIVE_PIECE_PATH=/path/to/cosmosFivePieceBasis
export ESP_MATTER_PATH=~/esp/esp-matter
export KVS_SDK_PATH=~/esp/esp-port-for-amazon-kvs-sdk
. ~/esp/esp-idf/export.sh
./scripts/build_c6.sh   # network_adapter on C6
./scripts/build_p4.sh   # Matter + RTSP on P4
```

- Matter on **P4**: doorbell, PIR occupancy, tamper, siren — **no camera endpoint**, **no semantic tags**, **no battery**.
- Matter OTA requestor on P4 (`*-ota.bin`); C6 still updates via Hosted SDIO OTA.
- Identify: status LED **GPIO22** blinks (not the siren).
- Video/audio on **P4**: `rtsp://<p4-ip>:8554/` (H.264 800×800 + Opus).
- **C6** has no CosmOS app logic — Espressif `network_adapter` only.
- **C6 update (typical):** `build_c6.sh` stages `network_adapter.bin` into `p4_app/slave_fw_bin/`; flashing P4 writes the `slave_fw` partition; on boot P4 pushes it over **Hosted SDIO OTA** when versions differ — **no Prog-C6**.
- **C6 first-time / recovery:** Prog-C6 + `idf.py -C network_adapter flash` still required.
- Existing units need **re-commission** after migrating from ADR-016 split.

See [docs/BUILD.md](../docs/BUILD.md#sku-5--waveshare-esp32-p4-wifi6-matter-15-camera) and ADR-017 in [docs/ARCHITECTURE.md](../docs/ARCHITECTURE.md).

**Deprecated:** `c6_app/` (Matter-on-C6 + Hosted bridge), `patches/kvs/`, Amazon KVS `streaming_only` / esp-matter `camera/split_mode` product builds.
