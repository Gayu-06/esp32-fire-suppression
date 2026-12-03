# ESP32 Wireless Fire Detection and Suppression

A small-scale model of a wide-area fire response system. Two ESP32 flame-sensor nodes watch the left and right sides of an area and report to a central ESP32 gateway over ESP-NOW. When a node sees a flame, the gateway turns a servo-mounted nozzle toward that side, starts a water pump, and sends an alert to my phone over MQTT. When the flame is gone, it stops the pump, re-centres the nozzle, and sends an "all clear".

<p align="center">
  <img src="docs/media/demo.gif" width="480" alt="Demo: lighter held near each sensor, nozzle turns and sprays">
</p>



https://github.com/user-attachments/assets/fc6f543e-3e6b-4fdb-8f54-7fa7e5a4cc54


---

## What it does

- **Detects fire on two sides** with IR flame sensors, debounced in firmware so a flicker doesn't trigger the pump
- **Talks wirelessly between boards** using ESP-NOW (no router needed for the sensor link)
- **Aims before it sprays.** The pump only switches on once the nozzle has reached the target, so water never goes in the wrong direction
- **Handles fires on both sides** by alternating between them every 3 seconds while keeping the pump on
- **Fails safe.** If a node goes quiet for more than 1 second, its last "fire" report is ignored, so a dead battery can't leave the pump running forever
- **Sends phone alerts** over MQTT for fire detected, spraying started, and fire extinguished

## How it works

```mermaid
flowchart LR
    L[Left node<br/>ESP32 + flame sensor] -- ESP-NOW --> G
    R[Right node<br/>ESP32 + flame sensor] -- ESP-NOW --> G
    G[Gateway ESP32] --> S[Servo + nozzle]
    G --> D[L298N] --> P[Water pump]
    G -- Wi-Fi / MQTT --> B[MQTT broker] --> Ph[Phone app]
```

**Nodes.** Each node reads its sensor every 50 ms. Five low readings in a row (250 ms) confirm a fire; ten high readings (500 ms) clear it. The node sends `{nodeId, fire}` to the gateway every 200 ms and lights its onboard LED while a fire is confirmed.

**Gateway.** The gateway runs a three-state machine:

| State | What happens | Moves to |
|---|---|---|
| `IDLE` | Pump off, nozzle at 90° | `AIMING` when any node reports fire |
| `AIMING` | Pump off, servo steps 1° every 15 ms toward the fire | `SPRAYING` when the target angle is reached |
| `SPRAYING` | Pump on, follows the fire; alternates sides if both are burning | `IDLE` as soon as no fire is reported |

Nozzle angles: **180°** for the left node, **0°** for the right node, **90°** at rest.

The gateway checks every packet for the right size, a valid node ID (1 or 2), and a valid fire value (0 or 1) before using it.

## Results

Phone alerts during a test run (left fire, spraying, cleared, then right fire):

<p>
  <img src="docs/images/alert-left.jpg" width="160" alt="Fire detected by Node 1 - LEFT">
  <img src="docs/images/alert-spraying.jpg" width="160" alt="Water spraying - fire response active">
  <img src="docs/images/alert-extinguished.jpg" width="160" alt="Fire extinguished, area is clear">
  <img src="docs/images/alert-right.jpg" width="160" alt="Fire detected by Node 2 - RIGHT">
</p>

Gateway serial output for the same run:

<img src="docs/images/serial-boot.jpg" width="720" alt="Gateway boot and first events">
<img src="docs/images/serial-events.jpg" width="720" alt="Gateway handling right then left fire">

## Hardware

| Part | Qty | Used for |
|---|---|---|
| ESP32 WROOM dev board | 3 | Two sensor nodes and one gateway |
| IR flame sensor module (digital output) | 2 | One per node; DO goes LOW on flame |
| L298N motor driver | 1 | Switching the pump |
| Mini submersible water pump | 1 | Water supply |
| Servo motor | 1 | Turning the nozzle |
| Pipe + nozzle, water container | 1 | Water path |
| Power banks / battery | — | Powering the nodes and pump |
| Breadboard and jumper wires | — | Gateway wiring |

<img src="docs/images/setup.jpg" width="480" alt="Test setup: two sensor nodes in front, gateway with pump and servo behind">

## Wiring

**Node (both the same)**

| Flame sensor | ESP32 |
|---|---|
| VCC | 3.3V |
| GND | GND |
| DO | GPIO 4 |

**Gateway**

| Component | Pin | ESP32 |
|---|---|---|
| Servo | Signal | GPIO 18 |
| L298N | IN1 | GPIO 26 |
| L298N | IN2 | GPIO 27 |
| Pump | — | L298N OUT1 / OUT2 |

Power the servo and the L298N from an external 5 V supply rather than the ESP32's pins, and connect all grounds together.

## Getting it running

1. **Install the ESP32 board package** (Arduino-ESP32 core 3.x) and these libraries from the Library Manager: `ESP32Servo`, `PubSubClient`.

2. **Get the gateway's MAC address.** Flash any sketch that prints `WiFi.macAddress()` to the gateway board and note it down.

3. **Flash the nodes.** Open `firmware/node/node.ino`, put the gateway's MAC into `gatewayMAC[]`, set `NODE_ID 1` and upload to the left board. Change it to `NODE_ID 2` and upload to the right board.

4. **Set up the gateway.** In `firmware/gateway/`, copy `secrets.example.h` to `secrets.h` and fill in your Wi-Fi and MQTT details, then upload `gateway.ino`.

5. **Start an MQTT broker** (Mosquitto works) on a laptop connected to the same hotspot, and subscribe to `fire/alert` from any MQTT client app on your phone.

6. **Match the Wi-Fi channel.** ESP-NOW only works if every board is on the same channel. The gateway's channel is set by the hotspot it joins, so either set the hotspot to channel 11, or change `WIFI_CHANNEL` in the node sketch to the channel the gateway prints at boot.

## MQTT messages

Topic: `fire/alert`

| Event | Message |
|---|---|
| Left fire | `Fire detected by Node 1 - LEFT` |
| Right fire | `Fire detected by Node 2 - RIGHT` |
| Both | `Fire detected by Node 1 - LEFT and Node 2 - RIGHT` |
| Pump started | `WATER SPRAYING - FIRE RESPONSE ACTIVE` |
| Cleared | `FIRE EXTINGUISHED! AREA IS CLEAR.` |

If the gateway loses its MQTT connection during a fire, it re-sends the current fire alert when it reconnects.

## Project structure

```
.
├── firmware/
│   ├── node/
│   │   └── node.ino              # flame sensor node (flash twice, ID 1 and 2)
│   └── gateway/
│       ├── gateway.ino           # servo, pump, ESP-NOW receiver, MQTT
│       └── secrets.example.h     # copy to secrets.h
└── docs/
    ├── images/                   # screenshots and setup photo
    └── media/                    # demo video and GIF
```

## Things I learned / problems I hit

- **Channel mismatch was the main headache.** ESP-NOW and the Wi-Fi connection share one radio, so once the gateway joins a hotspot it is locked to that hotspot's channel. If the nodes are on a different channel, packets silently never arrive. That's why the gateway prints its channel at boot and warns if it doesn't match.
- **Raw flame sensor output is noisy.** Without debouncing, the pump would twitch on and off. Requiring several consecutive readings, with a longer window to clear than to trigger, fixed it.
- **Stale data is dangerous for an actuator.** Adding the 1-second timeout means a node that disconnects mid-fire can't keep the pump running.
- **Non-blocking code matters.** Servo stepping, MQTT reconnects, and sensor sampling all use `millis()` timing instead of `delay()`, so the gateway keeps reacting to new packets while the servo is moving.

## Limitations and next steps

- IR flame sensors also react to strong sunlight and some lamps, so this works best indoors.
- ESP-NOW packets aren't encrypted. Enabling ESP-NOW encryption with a shared key would stop spoofed packets.
- The nozzle only knows "left" or "right". More nodes, or a pan-tilt mount, would cover a real area better.
- Possible additions: a water-level sensor to stop the pump running dry, a smoke/temperature sensor for confirmation, and a small dashboard that logs events.
