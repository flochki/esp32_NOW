# ESP32-S3 ESP-NOW Light Controllers

ESP-IDF project for a multi-node relay controller network:
- **1 master node**: Wi-Fi STA + REST API + ESP-NOW bridge
- **Up to 2 peer nodes**: ESP-NOW only + local touch-to-relay control (peers never join Wi-Fi — see [Wi-Fi Channel Requirement](#wi-fi-channel-requirement-important))
- **16 relays** and **16 touch pads** per node (up to 48 relays total across 3 nodes)
- Target hardware: **XH-S3E HW678** (ESP32-S3, QFN56, 8MB PSRAM)

## Wiring schematic table
See [docs/schematic-table.md](docs/schematic-table.md)

---

## Features
- **Wireless Provisioning AP** — on first boot (or unconfigured device), the ESP32 starts a Wi-Fi Access Point named `ESP32-Provision`. Connect to it and open `http://192.168.4.1` to configure the device via a web form. No serial tools required.
- **Relay driver** (`main/relay_driver.c`) — 16-channel GPIO relay control per node
- **Touch input** (`main/touch_driver.c`) — HW-136/8229BSF 2-wire serial touch board
- **ESP-NOW mesh** (`main/espnow_link.c`) — peer-to-peer command delivery with retry
- **State manager** (`main/state_manager.c`) — tracks relay state across all nodes
- **Master REST API** (`main/http_server.c`) — HTTP API + web dashboard on master node
- **Remote peer config push** — the master's dashboard can push new settings to a peer over ESP-NOW (`/settings?node=<id>`), so a misconfigured peer doesn't need physical/USB access to fix — see [Remote Peer Configuration](#remote-peer-configuration)
- **NVS config store** (`main/config_store.c`) — persistent configuration in flash

---

## First Boot: Wireless Provisioning

On a fresh device (or after erasing NVS), the firmware will detect that it is unconfigured and start a provisioning Access Point.

1. Flash the firmware (see [Build and Flash](#build-and-flash) below).
2. On your phone or laptop, connect to Wi-Fi network: **`ESP32-Provision`** (password: `password`)
3. Open a browser and navigate to **`http://192.168.4.1`**
4. Fill out the configuration form. Fields shown depend on the selected **Role**:
   - **Node ID**: `1`, `2`, or `3`
   - **Role**: `Master` (node 1 recommended) or `Peer`
   - **Wi-Fi Channel (1-13)**: shown for both roles — see [Wi-Fi Channel Requirement](#wi-fi-channel-requirement-important)
   - **Master only** — WiFi SSID / Password (your home/office network credentials), and Peer 1/2 Node ID + MAC (the other nodes this master talks to)
   - **Peer only** — Master Node ID + Master MAC Address (no Wi-Fi credentials needed; peers never join your Wi-Fi network)
   - **API Token**: a strong secret token (both roles — a peer's token gates who can remotely push config to it, see below)
5. Click **Save & Reboot**. The device will save the configuration to NVS and restart.

> The device returns to provisioning mode until it has been successfully saved at least once (tracked via an internal `provisioned` flag, not by inspecting `wifi_ssid`/`node_id` — this matters because peers no longer submit a Wi-Fi SSID at all).

### Factory Reset

To reset a device back to provisioning mode without serial connection:

1. Power on the device normally
2. Connect factory reset pin GPIO14 to GND
3. Keep GPIO14 low for 3 seconds
4. Device will erase its configuration and reboot into provisioning mode

Factory reset settings are in `main/include/app_config.h`:
- `APP_FACTORY_RESET_GPIO` (currently `14`)
- `APP_FACTORY_RESET_ENABLED` (currently `1`)
- `APP_FACTORY_RESET_HOLD_MS` (currently `3000`)

Double-reset is currently disabled (`APP_DOUBLE_RESET_ENABLED=0`).

Alternatively, erase via serial: `idf.py -p COMx erase-flash` then reflash.

### Provisioning Order (Multi-Node Setup)

**Important:** Provision peer nodes first, then the master.

1. **Flash peer nodes** (node 2, 3) and enter provisioning mode
2. **Note each peer's MAC address** (displayed on provisioning web page and serial output)
3. **Configure peers** with: Node ID, Role=Peer, Wi-Fi Channel, API Token, Master Node ID + MAC
4. **Flash master node** (node 1) and enter provisioning mode  
5. **Configure master** with: Node ID=1, Role=Master, Wi-Fi Channel, WiFi SSID/Password, API token, **and peer MAC addresses**

Without peer MAC addresses configured on the master, ESP-NOW commands cannot be sent.

---

## Wi-Fi Channel Requirement (important)

The master joins your real Wi-Fi router (for the dashboard/REST API), so its radio ends up on whatever channel that router uses. Peers **never** join a router at all — they only use their radio for ESP-NOW — so nothing else would put them on that same channel. ESP-NOW frames only cross between devices on the *same* Wi-Fi channel, so without this, a peer's commands/heartbeats silently never reach the master (and vice versa), even though everything looks fine in the logs.

To fix this, every device stores a **Wi-Fi Channel (1-13)** setting:
- **Peers** call `esp_wifi_set_channel()` to this value at boot, since they never associate to an AP to pick it up automatically.
- **The master** doesn't need to set it manually (`esp_wifi_connect()` follows the AP's real channel automatically), but it logs a warning at boot if the router's actual channel doesn't match this setting — a sign your router and this value have drifted apart.

**You must:**
1. Open your router's admin settings and **disable auto-channel / auto-select** for the 2.4GHz band, locking it to a fixed channel number.
2. Enter that same channel number in the **Wi-Fi Channel** field on every node (master and peers) via provisioning or `/settings`.

If your router ever changes its channel (including via auto-channel), ESP-NOW communication will break until every peer's Wi-Fi Channel setting is updated to match.

---

## Touch Board Wiring (HW-136 / 8229BSF)

| Signal | Default GPIO |
|--------|-------------|
| SCL    | GPIO 2      |
| SDO    | GPIO 1      |

Adjust pins in `main/include/app_config.h` if needed.

## Relay GPIO Map (current firmware)

| Relay | GPIO |
|------:|:----:|
| R1 | GPIO4 |
| R2 | GPIO5 |
| R3 | GPIO6 |
| R4 | GPIO7 |
| R5 | GPIO15 |
| R6 | GPIO16 |
| R7 | GPIO17 |
| R8 | GPIO20 |
| R9 | GPIO8 |
| R10 | GPIO9 |
| R11 | GPIO10 |
| R12 | GPIO19 |
| R13 | GPIO12 |
| R14 | GPIO13 |
| R15 | GPIO3 |
| R16 | GPIO21 |

---

## REST API (master node only)

| Method | Endpoint | Auth |
|--------|----------|------|
| `GET`  | `/api/v1/health` | None |
| `GET`  | `/api/v1/nodes` | `X-API-Token` when token is configured |
| `POST` | `/api/v1/relays` | `X-API-Token` when token is configured |
| `GET`  | `/settings` | None (add `?node=<id>` to open the remote push form for a peer) |
| `POST` | `/api/v1/settings` | None (local device settings) |
| `POST` | `/api/v1/peer_config` | `X-API-Token` when token is configured, **plus** the peer's own API Token in the request body (see [Remote Peer Configuration](#remote-peer-configuration)) |

If API token is left blank during provisioning, token authentication is disabled (open access).

`POST /api/v1/relays` JSON body:
```json
{
  "node_id": 2,
  "relay_index": 3,
  "value": 1
}
```

## Web Dashboard (master node)
- Open `http://<master-ip>/` in a browser
- Enter your API token in the page
- Click relay buttons to toggle relays on any node
- Each non-local node shows a **Configure** link (`/settings?node=<id>`) to remotely push settings to that peer — see below

---

## Remote Peer Configuration

Peers have no web server and never join Wi-Fi, so there's no way to browse directly to one. Instead, the master can **push** new settings to a peer over ESP-NOW from its own dashboard:

1. On the master's dashboard, click **Configure** next to the peer's node entry (`/settings?node=<id>`).
2. The form is blank by default (the master can't see a peer's current values) except the Master Node ID/MAC fields, which default to the master's own info.
3. Fill in what you want to change — **API Token is required on every push**: it doubles as a lightweight authentication check. The peer only applies the push if the token matches its own currently-stored token (or its token is still the unset default, for first-time setup). A mismatched token is silently rejected (logged as a warning on the peer, no ack sent) — this stops a random nearby ESP-NOW device from rewriting a peer's config.
4. Submitting sends the config over ESP-NOW immediately; there's no synchronous confirmation in the browser — check the peer's serial log for the applied/rejected message.
5. The peer only reboots if Wi-Fi Channel, role, or node_id actually changed; a peer-list-only or token-only push applies live.

**Limitations:**
- This only works if the peer is already ESP-NOW-reachable from the master (see [Wi-Fi Channel Requirement](#wi-fi-channel-requirement-important) — if channels have drifted apart, this can't reach the peer either, since it relies on the same ESP-NOW link). Physical GPIO14 factory-reset or a USB reflash is still the fallback if a peer becomes unreachable.
- The pushed payload (including Wi-Fi Channel changes) travels over ESP-NOW in plaintext — same as today's relay/heartbeat commands. Anyone sniffing 2.4GHz frames in range could see it.

---

## NVS Configuration Keys

Configuration is stored in NVS namespace `app_cfg`. These are written automatically by the provisioning web form, but can also be set manually via `idf.py nvs-flash` or `nvs_partition_gen`.

| Key | Type | Description |
|-----|------|-------------|
| `node_id` | `u8` | Node number `1..3` |
| `role` | `u8` | `0` = Peer, `1` = Master |
| `wifi_ssid` | `str` | Wi-Fi network name (master only; unused/ignored on peers) |
| `wifi_pass` | `str` | Wi-Fi password (master only; unused/ignored on peers) |
| `wifi_channel` | `u8` | Fixed 2.4GHz channel `1..13` — peers pin their radio to this; must match your router |
| `api_token` | `str` | API secret; also authenticates remote config pushes to this device |
| `provisioned` | `u8` | Internal flag marking the device as configured (not user-editable) |
| `peerN_node` | `u8` | Node ID of peer N (N = 1..8) — for a peer, slot 1 holds the master's node ID |
| `peerN_mac` | `str` | MAC of peer N (`AA:BB:CC:DD:EE:FF`) — for a peer, slot 1 holds the master's MAC |

---

## Build and Flash

Prerequisites: [ESP-IDF v5.3.x](https://docs.espressif.com/projects/esp-idf/en/v5.3/esp32s3/get-started/index.html) installed.

```shell
# Set target (only needed once)
idf.py set-target esp32s3

# Build
idf.py build

# Flash and open monitor
idf.py -p COMx flash monitor
```

### Erase and re-provision
**Via factory reset (no serial needed):**
- Pull GPIO14 to GND for at least 3 seconds during boot

**Via serial:**
```shell
idf.py -p COMx erase-flash
idf.py -p COMx flash
```

---

## Security Notes

- Use a **strong, random API token** on the master node.
- The provisioning AP password is `password` by default — the AP is only active until provisioning is complete, then the device reboots into STA mode.
- If exposing the master API to the internet, **use a VPN or a reverse proxy with TLS** rather than direct port forwarding.
- Restrict allowed source IPs at your router/firewall when possible.
- ESP-NOW traffic (relay commands, heartbeats, and remote config pushes) is **unencrypted**. Remote config pushes are gated by a matching API Token, but the token and any pushed Wi-Fi password still travel in plaintext over the air — treat your 2.4GHz environment as semi-trusted, not secure.
