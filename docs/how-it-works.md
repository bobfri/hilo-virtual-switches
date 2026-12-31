# How it works, and why Hilo shows several switches

## The problem

A Zigbee device can have several *endpoints*, a bit like a power bar with several outlets. We first gave one board three endpoints. Hilo showed only one switch, whether they were outlets, lights or a mix. In our tests, **Hilo showed one switch for each Zigbee device**, however many endpoints it had.

So to get ten switches, Hilo has to see ten separate Zigbee devices.

## The solution: a repeater with virtual devices behind it

Zigbee is a mesh. A device doesn't have to talk to the hub directly. It can sit behind a repeater, such as a smart plug, which passes messages both ways. The hub never hears the device itself, only the repeater speaking for it.

This board plays both parts. It joins Hilo as a real repeater, then tells the hub that more devices have joined behind it. Those devices exist only in software.

```mermaid
flowchart LR
  hub["Hilo hub<br/>sees 4 devices"] ---|Zigbee| s1
  subgraph esp["One ESP32-C6, one radio"]
    s1["Switch 1<br/>and repeater"] --- s2["Switch 2"]
    s1 --- s3["Switch 3"]
    s1 --- s4["Switch 4…"]
  end
  esp ---|Wi-Fi| ha["Home Assistant"]
```

The hub treats every switch as a separate device, but its radio only ever talks to the repeater. Switches 2 and up are software only.

## Why the hub accepts the virtual devices

Each virtual switch has everything the hub checks for in a real one:

- **Its own permanent address.** The board creates these from its chip's factory address, so two boards don't clash.
- **Its own network address,** which the hub uses to send it messages.
- **Its own security key,** agreed with the hub when it joins.
- **Its own answers** when the hub asks what it is and whether it is on.

## How a virtual switch joins

1. The repeater tells the hub, "a new device has joined behind me."
2. The hub sends the network key for that device through the repeater.
3. The board picks up that message itself, since the device lives in its own memory.
4. The virtual switch announces itself and gets its own key.
5. The hub asks what it is. It answers that it is an on/off plug, and Hilo adds it.
6. The switch reports its state. In our tests, Hilo showed a new switch as offline until it did this.

One detail mattered a lot. Hilo often tells a new device to **leave and come straight back**. Our early version left and later returned as a brand-new device, so Hilo kept removing it. Coming back at once, with the same address and key, let Hilo finish adding it.

## What we tried first

| Approach | Result |
| --- | --- |
| One device with several endpoints | Hilo showed one switch. |
| Several devices, each talking directly to the hub | Three worked. The C6 radio has four address slots, so four would be the most. |
| Extra devices sharing a slot, like battery devices that check in now and then | They joined, but Hilo never set them up. The hub also ran out of room for direct connections. |
| **A repeater with virtual devices behind it** | **Twenty-four worked at once.** The radio needs only one address, and the hub never reported being full. |

## Why it needs its own Zigbee code

Espressif's ready-made Zigbee library runs one device per chip. This project uses only the chip's low-level radio driver and adds its own small Zigbee layer: joining, encryption, message routing and the on/off switch itself.

## The Home Assistant side

ESPHome handles Wi-Fi, the Home Assistant connection and wireless updates. The Zigbee code runs as an ESPHome component next to it.

- **Hilo to Home Assistant:** a tap reaches the virtual switch, and the board asks Home Assistant to switch the real device. In our tests this took about 0.1 to 0.2 seconds. If Home Assistant doesn't confirm within 15 seconds, the board puts Hilo back to the real state.
- **Home Assistant to Hilo:** when the real device changes, the board reports the new state to Hilo.

Wi-Fi and Zigbee share one radio on the C6 and take turns. If Wi-Fi is using it, the Zigbee code waits a moment and tries again.

## What each file does

| File | What it does |
| --- | --- |
| `hilo-switches.yaml` | Your settings: which devices to link, and the hub's number. |
| `partitions.csv` | How the board's memory is divided. The Hilo pairing lives in `nvs`, so don't move it. |
| `__init__.py` | Reads the settings when ESPHome builds the firmware. |
| `hilo_zigbee.h`, `.cpp` | Connects the Zigbee side to Home Assistant and keeps both in sync. |
| `zb3_core.h` | Encryption, radio, saved pairing and sending. |
| `zb3_rx.h` | Receiving, answering the hub, joining and the virtual devices. |
| `compat.h` | Small helpers that let the original Arduino code run under ESPHome. |

[Back to the setup guide](../README.md)
