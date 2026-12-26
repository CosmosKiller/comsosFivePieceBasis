# Build and Matter setup

## Pinned toolchains (tested)

Record the combo you build with locally. CI uses the `espressif/esp-matter:latest` container (ESP-IDF + esp-matter preinstalled).

| Component | Version |
|-----------|---------|
| ESP-IDF | [v5.5.5](https://github.com/espressif/esp-idf/releases/tag/v5.5.5) |
| esp-matter | commit [`ff9f07ec`](https://github.com/espressif/esp-matter/commit/ff9f07ec) (main @ full upgrade 2026-09-20) |

Clone and align locally:

```bash
git clone -b v5.5.5 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
# or: cd ~/esp/esp-idf && git fetch --tags && git checkout v5.5.5 && git submodule update --init --recursive && ./install.sh
git clone --recursive https://github.com/espressif/esp-matter.git ~/esp/esp-matter
cd ~/esp/esp-matter && git checkout main && git pull --ff-only && git submodule update --init --recursive
. ~/esp/esp-idf/export.sh
cd ~/esp/esp-matter && ./install.sh
export ESP_MATTER_PATH=~/esp/esp-matter
```

Update this table when you bump toolchains. **SKU 5 Matter 1.5 camera (ESP32-P4)** requires this IDF 5.5.x line.

## Environment

| Variable | Purpose |
|----------|---------|
| `IDF_PATH` | ESP-IDF installation |
| `ESP_MATTER_PATH` | esp-matter repository root (required by each app `CMakeLists.txt`) |
| `ESP_MATTER_DEVICE_PATH` | Device HAL under esp-matter (optional; set per target in project CMake) |
| `SDKCONFIG_DEFAULTS` | Semicolon-separated defaults files before `idf.py reconfigure` |

Each app ships **`sdkconfig.defaults`** in its project folder (loaded automatically on build). Shared baseline options live in [sdkconfig.defaults.matter-base](sdkconfig.defaults.matter-base) and are merged into those files.

## Per-app targets

| App | Board | `idf.py set-target` |
|-----|-------|------------------------|
| `iotDoorSensor` | XIAO ESP32-C6 | `esp32c6` |
| `iotDualModeBtn` | XIAO ESP32-C6 | `esp32c6` |
| `iotEnvironmentalSensor` | Waveshare ESP32-C5-Touch-LCD-2.8 (target) | `esp32c5` |
| `iotBedsideLamp` | XIAO / DevKit ESP32-C6 | `esp32c6` |
| `iotDoorIntercom` | Waveshare ESP32-P4-WIFI6 (P4 + C6) | `esp32p4` + `esp32c6` (Matter camera split) |
| `iotSecurityCamera` | XIAO ESP32-S3 Sense (RTSP A/V) | `esp32s3` |

Standard workflow inside a project directory:

```bash
cd iotDoorSensor   # or another app
export ESP_MATTER_PATH=/path/to/esp-matter
. $IDF_PATH/export.sh
idf.py set-target esp32c6    # esp32c5 for iotEnvironmentalSensor
idf.py build
idf.py flash monitor
```

Artifacts land in `build/` (gitignored). Dependencies resolve to `managed_components/` (gitignored).

**Generated config:** `sdkconfig` / `sdkconfig.old` are **not** tracked — only `sdkconfig.defaults` (and `sdkconfig.defaults.*` variants). After clone: `idf.py set-target …` then `idf.py build`.

**Battery monitor defaults:** each app’s `sdkconfig.defaults` sets `CONFIG_COSMOS_BATTERY_*` (GPIO and sample interval) for that board. Override there for CI/reproducible builds, or use **Component config → Cosmos battery monitor** in `idf.py menuconfig` for local tuning.

**Component locks:** each app commits `dependencies.lock` (ESP-IDF Component Manager) for reproducible `managed_components/` resolution.

## Build all apps

From repo root (after sourcing ESP-IDF and setting `ESP_MATTER_PATH`):

```bash
./tools/scripts/build_all.sh
```

Fresh config from defaults only (matches CI):

```bash
FRESH_CONFIG=1 ./tools/scripts/build_all.sh
```

## ESP32-C6: Thread vs Thread + Wi-Fi

Applies to **`iotDualModeBtn`** (extra defaults files in that project).

**Thread only**

```bash
cd iotDualModeBtn
export SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.c6_thread"
idf.py reconfigure
idf.py build
```

**Thread + Wi-Fi**

```bash
export SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.c6_wifi_thread"
idf.py reconfigure
idf.py build
```

## ESP32-C5 (environmental sensor)

Retarget from the legacy `esp32` config when setting up a fresh tree:

```bash
cd iotEnvironmentalSensor
rm -f sdkconfig sdkconfig.old
idf.py set-target esp32c5
idf.py build
```

`sdkconfig.defaults` already sets `CONFIG_IDF_TARGET_ESP32C5=y` and Wi-Fi Matter options. CMake resolves `ESP_MATTER_DEVICE_PATH` to `esp32c5_devkit_c` under esp-matter. Explicitly:

```bash
export ESP_MATTER_DEVICE_PATH=$ESP_MATTER_PATH/device_hal/device/esp32c5_devkit_c
```

## SKU 5 — Waveshare ESP32-P4-WIFI6 (P4 monolith + C6 adapter)

**Product path (ADR-017):** **P4** runs Matter security + CosmOS RTSP A/V + GPIO. **C6** is Espressif **Hosted `network_adapter` only** (Wi‑Fi/BLE). No Amazon KVS, no Matter camera cluster, no CosmOS app bridge.

| Image | SoC | Role | Source |
|-------|-----|------|--------|
| `cosmos_sku5_p4` | ESP32-P4 | Matter (doorbell / PIR / tamper / siren) + OV5647/ES8311 **RTSP :8554** + GPIO | [`iotDoorIntercom/p4_app/`](../iotDoorIntercom/p4_app/) |
| `network_adapter` | ESP32-C6 | Hosted Wi‑Fi/BLE co-processor only | `$KVS_SDK_PATH/examples/network_adapter` |

**Deprecated:** `iotDoorIntercom/c6_app/` (Matter-on-C6), `cosmos_hosted_bridge` product path, [`patches/kvs/`](../iotDoorIntercom/patches/kvs/), `streaming_only` / `camera/split_mode`.

```bash
export COSMOS_FIVE_PIECE_PATH=/path/to/cosmosFivePieceBasis
export ESP_MATTER_PATH=~/esp/esp-matter
export KVS_SDK_PATH=~/esp/esp-port-for-amazon-kvs-sdk
. ~/esp/esp-idf/export.sh
./iotDoorIntercom/scripts/build_c6.sh   # network_adapter
./iotDoorIntercom/scripts/build_p4.sh   # Matter + RTSP
```

**Ownership:** Matter commissioning, OTA, factory-reset (**GPIO28**), and RTSP all on **P4**. C6 has no CosmOS logic.

**C6 update path (preferred when Hosted already on C6):** `build_c6.sh` copies `network_adapter.bin` → `p4_app/slave_fw_bin/`. Flashing `p4_app` also writes the host **`slave_fw`** partition (`0x830000`). On boot, P4 compares Hosted versions and, if needed, pushes the image over **ESP-Hosted SDIO OTA** (`cosmos_hosted_slave_ota`) — **no Prog-C6 cable**. UART `slave_flasher` is not used on Waveshare WIFI6 / Function EV (no in-board P4↔C6 flash UART for that path).

**Hosted version pin:** `p4_app` uses **`$KVS_SDK_PATH/components/esp_hosted`** (2.12.x) — the same tree as `network_adapter` — so the P4 host matches the C6 co-proc (avoids `Host [2.7] < Co-proc [2.12]`). `KVS_SDK_PATH` is required to configure/build P4.

**Bring-up order (kit on hand):**

1. **First-time / recovery only** — flash **C6** (`network_adapter`) via Waveshare **Prog-C6 / J2** + ESP-Prog; short **IO9→GND** only while downloading, then **remove the strap**.
   ```bash
   idf.py -C "$KVS_SDK_PATH/examples/network_adapter" -p /dev/ttyUSB0 flash
   ```
   Skip this when C6 already runs a working Hosted slave (factory / prior flash).
2. Build C6 then P4 (stages slave image), flash **P4** — board **USB-C** (QinHeng CH343, UART0):
   ```bash
   ./iotDoorIntercom/scripts/build_c6.sh
   ./iotDoorIntercom/scripts/build_p4.sh
   idf.py -C iotDoorIntercom/p4_app -p /dev/ttyACM0 flash
   ```
   Watch for `hosted_slave_ota` logs; a version bump restarts P4 once after C6 activate.
   Waveshare P4 samples are often **rev v1.x** (`CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`). Keep **OV5647 RAW8 800×800**.
3. Power-cycle with **IO9 free**; commission Matter on the P4; confirm `got ip:` then:
   ```bash
   ffplay -rtsp_transport tcp -fflags nobuffer rtsp://<p4-ip>:8554/
   ```
   go2rtc (native RTSP, preferred): `cosmos_door: rtsp://<p4-ip>:8554/` (TCP is the default; no `#tcp` needed). SDP tracks are `recvonly` video/mic plus an ONVIF `sendonly` Opus backchannel (`trackID=3`, only when the client sends `Require: www.onvif.org/ver20/backchannel`). Never mark video/mic `sendonly`: go2rtc treats that as a backchannel and drops the track. Units migrating from ADR-016 need **re-commission**.

**SKU 5 product firmware:** Waveshare **ESP32-P4-WIFI6** only — dual image (P4 app + C6 adapter). Use `iotDoorIntercom/scripts/build_*.sh` locally. **SKU 6** field firmware: `iotSecurityCamera` as `esp32s3` (plain RTSP A/V `rtsp://<ip>:554/` with VGA 640×480 MJPEG at JPEG quality 10 and PDM mic on GPIO41/42, PIR occupancy on GPIO2, relay OnOff on GPIO4 and GPIO6). The stream-gate OnOff is deferred, and RTSP stays open after the listener starts. RTSP is TCP interleaved MJPEG+L16 with **no TLS**. Video packets follow RFC 2435: each frame carries its quantization tables and entropy-coded scan, which is the JPEG payload ffmpeg and go2rtc decode. Video and microphone audio are served only on that RTSP URL. On an uncommissioned boot, the microphone, RTSP listener, and person model start only after Matter commissioning finishes. The image is size-optimized and keeps the clusters those endpoints need (root commissioning, OnOff + Identify + Groups + Scenes, occupancy, power source, OTA requestor) plus the OV3660 driver. Wi-Fi Enterprise is off. This esp-matter pin still links the Binding and OTA Provider cluster implementations; no endpoint is created for them. Both OTA slots are 3.75 MB (`0x3E0000`); factory NVS is at `0x7E0000`. A board that still has factory data at `0x3E0000` needs that 24 KB copied to `0x7E0000` before a larger image is flashed over the old address.

**SKU 6 PIR:** XIAO **D1 / GPIO2**, active-high, internal pull-down, same idea as the SKU 5 AM312. A 10 kΩ pull-down to GND belongs on the pin. Occupancy uses `kPassiveInfrared`. It does not start the siren. ESPectre is not linked in this image.

**SKU 6 relays:** XIAO **D3 / GPIO4** and **D5 / GPIO6**, active-high, internal pull-down, pins held low at boot. Each is a Matter OnOff plug-in unit. Drive the coil through an NPN or a 3.3 V relay module; do not source coil current from the pin. Adding these endpoints raises `CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT` to 8. A board already commissioned may need a Home Assistant reconfigure so the two new switches appear.

**SKU 6 person:** `espressif/pedestrian_detect` 0.3.2 (`pico_s8_v1`, Apache-2.0 via esp-dl) runs on a JPEG copied out of the camera ring and publishes a second occupancy endpoint (`kVision`). It does not write the CSI endpoint and does not start the siren. A detection holds occupied for 2 seconds. Home Assistant shows it as a second occupancy binary sensor. esp-dl is C++20 and is compiled `-Os` (its own build file forces `-O3`, which does not fit the 3.75 MB slot). The task stacks for CSI and person detection live in PSRAM.

Reference: [esp-matter camera](https://github.com/espressif/esp-matter/tree/main/examples/camera), [Waveshare ESP32-P4-WIFI6](https://docs.waveshare.com/ESP32-P4-WIFI6).

## Matter certificates

- [How to Secure Matter Certs](https://mattercoder.com/codelabs/how-to-secure-matter-certs/?index=..%2F..index#5) (Matter Coder codelab)
- Factory partition, QR codes, beta bundle flashing: [MANUFACTURING.md](MANUFACTURING.md) and [`tools/mfg/`](../tools/mfg/)

## OTA images (mandatory for all SKUs)

Every firmware app in this monorepo must be Matter OTA-ready:

| Requirement | Where |
|-------------|--------|
| Dual OTA slots (`ota_0` / `ota_1`) | App `partitions.csv` |
| `CONFIG_ENABLE_OTA_REQUESTOR=y` | App `sdkconfig.defaults` (also in [matter-base](sdkconfig.defaults.matter-base)) |
| `CONFIG_CHIP_OTA_IMAGE_BUILD=y` | App `sdkconfig.defaults` |
| `CONFIG_DEVICE_SOFTWARE_VERSION_NUMBER` | App `sdkconfig.defaults` — must match `PROJECT_VER_NUMBER` |
| `CONFIG_DEVICE_VENDOR_ID` / `CONFIG_DEVICE_PRODUCT_ID` | App `sdkconfig.defaults` — test VID `0xFFF2` and the SKU PID in [MANUFACTURING.md](MANUFACTURING.md). OTA providers offer an image only when both IDs match |
| `PROJECT_VER` / `PROJECT_VER_NUMBER` | App `CMakeLists.txt` — `PROJECT_VER` is **`MAJOR.MINOR.PATCH`** |
| `cosmos_matter_ota_configure()` | After `esp_matter::start()` in `main.cpp` |

With those set, `idf.py build` emits `<app-name>-ota.bin` under `build/`.

**Version strategy:** flash at software version number *N*, OTA at *N+1* (monotonic `PROJECT_VER_NUMBER`). Human string bumps (`0.1.0` → `0.1.1` / `0.2.0` / `1.0.0`): [RELEASING.md](RELEASING.md). Field: [cosmos-ha-field](https://github.com/CosmosKiller/cosmos-ha-field).

## Clean rebuild

```bash
idf.py fullclean
idf.py build
```

If Kconfig defaults changed:

```bash
rm -f sdkconfig sdkconfig.old
export SDKCONFIG_DEFAULTS="sdkconfig.defaults;..."   # if using dual-mode Thread variants
idf.py set-target esp32c6   # or esp32c5
idf.py build
```
