# ESP32-S3 Light Controller Wiring (Schematic Table)

This table reflects the current firmware pin map.

## 1) Relay Module Connections (16 channels)

| ESP32-S3 Signal | Relay Module Signal | Notes |
|---|---|---|
| GPIO4 | IN1 | Relay channel 1 control |
| GPIO5 | IN2 | Relay channel 2 control |
| GPIO6 | IN3 | Relay channel 3 control |
| GPIO7 | IN4 | Relay channel 4 control |
| GPIO15 | IN5 | Relay channel 5 control |
| GPIO16 | IN6 | Relay channel 6 control |
| GPIO17 | IN7 | Relay channel 7 control |
| GPIO20 | IN8 | Relay channel 8 control |
| GPIO8 | IN9 | Relay channel 9 control |
| GPIO9 | IN10 | Relay channel 10 control |
| GPIO10 | IN11 | Relay channel 11 control |
| GPIO19 | IN12 | Relay channel 12 control |
| GPIO12 | IN13 | Relay channel 13 control |
| GPIO13 | IN14 | Relay channel 14 control |
| GPIO3 | IN15 | Relay channel 15 control |
| GPIO21 | IN16 | Relay channel 16 control |
| GND | GND | Common ground required |
| +5V supply | VCC / JD-VCC (board-dependent) | Most 16-relay boards are 5V coils |

### Relay power and safety notes
- Use a separate, stable 5V power supply for relay coils sized for all relays ON simultaneously.
- Keep ESP32-S3 and relay supply grounds common (unless your relay board supports true optical isolation with separate grounds and you configure it correctly).
- Many relay boards are active-low; if channel behavior is inverted, invert logic in firmware.
- Do not switch mains loads on prototype breadboards.

## 2) Touch Board (8229BSF HW-136) Connections

Current firmware expects 2-wire serial style readout:

| ESP32-S3 Signal | HW-136 Signal | Notes |
|---|---|---|
| GPIO2 | SCL | Clock driven by ESP32-S3 |
| GPIO1 | SDO | Serial data output from touch IC |
| 3V3 | VCC | Check your board label; some variants allow 5V but 3.3V logic is preferred |
| GND | GND | Common ground |

### Touch notes
- Touch read implementation is in firmware and scans 16 bits each cycle.
- If touch press polarity is reversed on your exact board, invert bit interpretation in software.

## 3) Recommended Per-Controller Power Topology

| Rail | Typical use |
|---|---|
| 5V | Relay board coil supply |
| 3.3V | ESP32-S3 + touch logic |
| GND | Shared reference across ESP32-S3, touch board, relay board |

## 4) Master and Peer Hardware

Master and peer hardware wiring are the same. Role is firmware config only:
- Master: role=1
- Peer: role=0

## 5) Firmware Pin Source of Truth

If you change wiring, update these files:
- Relay mapping: main/relay_driver.c
- Touch pins: main/include/app_config.h
