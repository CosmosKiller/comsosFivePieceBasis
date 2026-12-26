# Home Assistant — SKU packages (firmware monorepo)

Device/SKU HA YAML that ships with firmware documentation. **Canonical** location is here; [cosmos-ha-field](https://github.com/CosmosKiller/cosmos-ha-field) keeps deploy copies for the Pi.

| Path | Purpose |
|------|---------|
| [packages/cosmos_door_sensor.yaml](packages/cosmos_door_sensor.yaml) | Low-battery notify + latch — `iotDoorSensor` |
| [packages/cosmos_security_camera.yaml](packages/cosmos_security_camera.yaml) | Siren notify — `iotSecurityCamera` (SKU 6) |
| [packages/cosmos_security.yaml](packages/cosmos_security.yaml) | Intrusion alarm for door/window trips (strobe + sirens) |
| [lovelace/cosmos_security_camera.yaml](lovelace/cosmos_security_camera.yaml) | Security-cam dashboard view (stock cards) |
| [secrets.yaml.example](secrets.yaml.example) | Optional stream URL note (camera is UI-configured) |

**SKU 5 (`iotDoorIntercom`):** **no HA package** — Matter Live View + native doorbell / PIR / tamper / siren entities.

## Install packages

1. Copy desired files → HA OS `/config/packages/`
2. In `configuration.yaml`:
   ```yaml
   homeassistant:
     packages: !include_dir_named packages
   ```
3. **Developer tools → Check configuration** → restart HA.
4. Replace every `# TODO` entity id after Matter commissioning.

## Add SKU 6 RTSP camera

SKU 6 has **no Matter camera entity** and **no HTTPS MJPEG server**. Live video and microphone audio stay open on `rtsp://<device-ip>:554/`. The Matter stream gate is deferred.

1. Point go2rtc at `rtsp://<device-ip>:554/`, and add an ffmpeg source that transcodes video to H.264 and audio to AAC. The camera sends MJPEG and L16, and Home Assistant live view needs H.264 plus AAC.
2. In Generic Camera, set Stream Source to `rtsp://<ha-ip>:8554/cosmos_security_camera?video=h264&audio=aac`, set RTSP transport to TCP, and set Still Image URL to `http://<ha-ip>:1984/api/frame.jpeg?src=cosmos_security_camera`.
3. The old MJPEG IP Camera URLs `https://<device-ip>/stream` and `https://<device-ip>/capture` are gone.

## Install security-cam Lovelace view

1. Open the dashboard → ⋮ → **Edit** → **Raw configuration editor** (or YAML mode).
2. Under `views:`, add the contents of [lovelace/cosmos_security_camera.yaml](lovelace/cosmos_security_camera.yaml) as **one list item**.
3. Fix TODO entity ids to match the package.
4. Save. Open path **`/lovelace/cosmos-security-cam`**.

## Security groups (`cosmos_security` package)

| Group | Entity | Purpose |
|-------|--------|---------|
| Security lights | `light.security_system_lights` | Red strobe during intrusion (create in UI or YAML — not in package) |
| Security sirens | `switch.security_system_sirens` | **Switch group** in [packages/cosmos_security.yaml](packages/cosmos_security.yaml) — Matter siren switches |

After commissioning each unit, add its `switch.*_siren` to the **Security System Sirens** group. SKU 6 siren is the Matter OnOff on GPIO1 (D0). Off silences the blink.

## Entity checklist (SKU 6 security camera)

| Role | Typical domain | Used as |
|------|----------------|---------|
| Live view | RTSP URL | `rtsp://<device-ip>:554/` stays open. Stream gate deferred |
| Presence | `binary_sensor.*` | Matter occupancy. Wire the package TODO after commissioning |
| Siren | `switch.*` | Matter OnOff. On = blink GPIO1; Off = silence |

## Entity checklist (SKU 5 door intercom)

No package. After Matter commission + Live View:

| Role | Typical domain | Notes |
|------|----------------|-------|
| Matter camera / Live View | (controller Live View) | Video now; 2-way later |
| Doorbell | `event.*` / switch | Carrier |
| PIR occupancy | `binary_sensor.*` | Carrier |
| Tamper | `binary_sensor.*` | Carrier |
| Siren clear | `switch.*` | Off = silence |

## Entity checklist (door sensor)

After commissioning, rename the Matter device to **Cosmos Door Sensor** (optional). Firmware **Fixed Labels** default endpoint names to **Door contact**, **Arm / disarm**, **Panic alarm**, and **Siren**:

| Role | Typical domain | Default Matter name | Notes |
|------|----------------|---------------------|-------|
| Contact (Boolean State) | `binary_sensor.*` | Door contact | Reed open = on |
| Arm/disarm (OnOff) | `switch.*` | Arm / disarm | ON = arm; **OFF = disarm + clear panic/siren + silence** |
| Panic indicator (Boolean State) | `binary_sensor.*` | Panic alarm | Read-only; ON = intrusion; off when reed closes |
| Siren (mounted OnOff) | `switch.*` | Siren | ON = buzzer; **Off = silence** |
| Battery (Power Source) | `sensor.*` | (varies) | Low-battery notify in package |

## Sync deploy copy → cosmos-ha-field

```bash
rsync -av --delete \
  /home/cosmos/myProjects/pioIdfTest/cosmosFivePieceBasis/home-assistant/packages/ \
  /home/cosmos/uHome/myProjects/cosmos-ha-field/packages/ && \
rsync -av --delete \
  /home/cosmos/myProjects/pioIdfTest/cosmosFivePieceBasis/home-assistant/lovelace/ \
  /home/cosmos/uHome/myProjects/cosmos-ha-field/lovelace/
```

## Field / Pi

Commissioning, Pi OTA, and fleet docs: **[cosmos-ha-field](https://github.com/CosmosKiller/cosmos-ha-field)**.
