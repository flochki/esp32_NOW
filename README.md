# ESP32-S3 ESP-NOW Light Controllers

ESP-IDF project for a multi-node relay controller network:
- **1 master node**: Wi-Fi STA + REST API + ESP-NOW bridge
- **Up to 2 peer nodes**: ESP-NOW only + local touch-to-relay control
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
- **NVS config store** (`main/config_store.c`) — persistent configuration in flash

---

## First Boot: Wireless Provisioning

On a fresh device (or after erasing NVS), the firmware will detect that it is unconfigured and start a provisioning Access Point.

1. Flash the firmware (see [Build and Flash](#build-and-flash) below).
2. On your phone or laptop, connect to Wi-Fi network: **`ESP32-Provision`** (password: `password`)
3. Open a browser and navigate to **`http://192.168.4.1`**
4. Fill out the configuration form:
   - **Node ID**: `1`, `2`, or `3`
   - **Role**: `Master` (node 1 recommended) or `Peer`
   - **WiFi SSID / Password**: your home/office network credentials
   - **API Token**: a strong secret token (required for master node)
   - **Peer entries**: Node ID + MAC address of each other node in the network
5. Click **Save & Reboot**. The device will save the configuration to NVS and restart.

> The device returns to provisioning mode if `node_id` is `0` or `wifi_ssid` is `CHANGE_ME`.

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
3. **Configure peers** with: Node ID, Role=Peer, WiFi credentials only
4. **Flash master node** (node 1) and enter provisioning mode  
5. **Configure master** with: Node ID=1, Role=Master, WiFi, API token, **and peer MAC addresses**

Without peer MAC addresses configured on the master, ESP-NOW commands cannot be sent.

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

---

## NVS Configuration Keys

Configuration is stored in NVS namespace `app_cfg`. These are written automatically by the provisioning web form, but can also be set manually via `idf.py nvs-flash` or `nvs_partition_gen`.

| Key | Type | Description |
|-----|------|-------------|
| `node_id` | `u8` | Node number `1..3` |
| `role` | `u8` | `0` = Peer, `1` = Master |
| `wifi_ssid` | `str` | Wi-Fi network name |
| `wifi_pass` | `str` | Wi-Fi password |
| `api_token` | `str` | API secret (master only) |
| `peerN_node` | `u8` | Node ID of peer N (N = 1..8) |
| `peerN_mac` | `str` | MAC of peer N (`AA:BB:CC:DD:EE:FF`) |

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
