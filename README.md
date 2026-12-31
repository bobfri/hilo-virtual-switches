# Many Hilo switches from one ESP32-C6

This project makes one small ESP32-C6 board appear in the Hilo app as several separate switches. Each switch follows a device in Home Assistant. Turn it on in Hilo and the Home Assistant device turns on. Change the device in Home Assistant and Hilo updates.

- [Set it up](#set-it-up)
- [Add or remove a device](#add-or-remove-a-device)
- [How it works, and why Hilo shows several switches](docs/how-it-works.md)
- [If something goes wrong](#if-something-goes-wrong)
- [Limits and what has been tested](#limits-and-what-has-been-tested)

**Never commit your `secrets.yaml`.** It holds your Wi-Fi password and keys. This repository is set to ignore it.

> **This is a homemade project.** It is not a certified Zigbee product and is not made or supported by Hilo. A Hilo update could stop it working. Use it for lights and plugs, not for heating, locks, garage doors or anything where a wrong or missed command could cause harm.

## Set it up

### What you need

- An **ESP32-C6** board with at least 4 MB of flash. Other ESP32 types won't work: this code is written for the C6, which has both Wi-Fi and a Zigbee-capable radio.
- A USB cable that carries data, and a computer with Chrome or Edge.
- A **Hilo hub** that is already working.
- **Home Assistant** with the **ESPHome Device Builder** app (add-on). The project was built with ESPHome 2026.12.3, so use that version or newer.
- A **2.4 GHz** Wi-Fi network.

### 1. Copy the files into Home Assistant

Download this repository (**Code > Download ZIP** on GitHub). Copy `hilo-switches.yaml`, `partitions.csv` and the `components` folder into Home Assistant's `config/esphome` folder. The Samba share and Studio Code Server add-ons both work for this. You should end up with:

```text
config/esphome/
  hilo-switches.yaml
  partitions.csv
  secrets.yaml              (yours, see step 2)
  components/hilo_zigbee/   (6 files)
```

### 2. Fill in your secrets

In Device Builder, open **Secrets** and make sure these four lines are there with your own values. Keep any other lines already in the file.

```yaml
wifi_ssid: "your Wi-Fi name"
wifi_password: "your Wi-Fi password"
api_key: "your key"
ota_password: "any password you choose"
```

The `api_key` must be 32 random bytes written in base64. The [ESPHome API page](https://esphome.io/components/api/) can generate one for you. Check the Wi-Fi password carefully, because a mistake there leaves the board offline.

### 3. Choose your first device

Edit **hilo-switches** in Device Builder and replace `switch.CHANGE_ME` with the entity ID of a harmless device, such as a lamp plug:

```yaml
substitutions:
  device_1: switch.living_room_lamp
```

You can find entity IDs in Home Assistant under **Settings > Devices & services > Entities**.

### 4. Install by USB, this first time only

1. Click **Install**, then **Manual download**, and choose the **factory** format. The first build can take a while.
2. Plug the board into your computer and open [web.esphome.io](https://web.esphome.io) in Chrome or Edge.
3. Connect to the board and install the file you downloaded.

> **After this, always install wirelessly.** A USB or factory install can erase the pairing with Hilo, and you would have to pair every switch again.

### 5. Add the board to Home Assistant

1. Go to **Settings > Devices & services**. Home Assistant should discover **Hilo switches**. Add it, using your `api_key` if it asks.
2. Open the options for that device in the ESPHome integration and **allow it to perform Home Assistant actions**. Without this, taps in Hilo do nothing and the switch flips back after about 15 seconds.

### 6. Find your Hilo hub's network number

The board only joins the network you name, so it can't pair with a neighbour's hub by accident. Every Zigbee network has a number called a PAN ID.

1. Put the board near the Hilo hub.
2. Open the board's **Logs** in Device Builder and choose **Wirelessly**.
3. On the board's page in Home Assistant, press **List Zigbee networks**. After a few seconds the log shows lines like this:

   ```text
   beacon: channel 19, PAN 0x1a2b, from 0x0000, signal -62, OPEN
   beacon: channel 25, PAN 0x3c4d, from 0x0000, signal -84
   ```

4. Your hub is usually the strongest signal, meaning the number closest to zero. `OPEN` means the network is accepting devices. If you have several Zigbee hubs, start adding a device in the Hilo app and list again. Hilo should be marked `OPEN`. If two networks are still possible, unplug the Hilo hub briefly and see which one disappears.

### 7. Pair with Hilo

1. In `hilo-switches.yaml`, remove the `#` in front of `pan_id` and put in your hub's number. Keep it lined up with `switches:`.

   ```yaml
   hilo_zigbee:
     id: hilo
     pan_id: 0x1A2B
     switches:
       1: ha_1
   ```

2. Install, choosing **Wirelessly**.
3. In the Hilo app, start adding a smart plug or switch. The board looks for the hub for 15 minutes after it starts. To start again, press **Search for Hilo hub**.
4. When the switch appears, turn it on and off from Hilo and from Home Assistant.

The board can now move to any USB charger. Closer to the Hilo hub is better.

## Add or remove a device

To add a second device, remove the `#` marks from the ready-made lines in `hilo-switches.yaml` and fill in the entity ID. The result should look like this:

```yaml
substitutions:
  device_1: switch.living_room_lamp
  device_2: switch.kitchen_plug

switch:
  - platform: homeassistant
    id: ha_1
    entity_id: ${device_1}
    restore_mode: DISABLED
  - platform: homeassistant
    id: ha_2
    entity_id: ${device_2}
    restore_mode: DISABLED

hilo_zigbee:
  id: hilo
  pan_id: 0x1A2B
  switches:
    1: ha_1
    2: ha_2
```

Install wirelessly. Then start adding a device in the Hilo app and keep that screen open: new switches can only join while the hub accepts devices. For more, repeat the pattern with 3, 4 and so on, up to 25. Allow about 30 seconds per switch.

- **To remove a device,** delete its `switch:` entry and its number, then install wirelessly. It leaves Hilo by itself.
- **Keep each device's number** once it is paired.
- **Don't delete the first switch in Hilo.** It is also the repeater, so all the others depend on it.
- **Hilo counts from 0.** Number 1 in the file is `switch00` in Hilo, number 2 is `switch01`, and so on. Hilo's model field shows the Home Assistant entity ID, so you can tell them apart.
- **Only on and off are supported.** Lights, fans, input booleans and scripts should also work, but without dimming or speed.

## If something goes wrong

| What you see | What to do |
| --- | --- |
| The switch flips back in Hilo after about 15 seconds | Allow the board to perform Home Assistant actions (step 5), and check the entity ID. |
| The board is offline in Home Assistant after an install | Check the Wi-Fi name and password in Secrets. A wrong password means one more USB install, and possibly pairing again. |
| The log says `Not paired. Set pan_id` | Do steps 6 and 7. |
| The switch never appears in Hilo | Check `pan_id`, start adding a device in the Hilo app, then press **Search for Hilo hub**. |
| Switches are slow or go offline | Find the `Radio:` line in the log, which appears every 30 seconds. Aim for a signal of -80 or closer to zero. Move the board nearer the hub, and away from metal, USB 3 ports and the Wi-Fi router. |
| All the switches vanished from Hilo | Press **Log Zigbee status** and look for `Last lost pairing`, which gives the reason. Then pair again. |
| You joined the wrong hub or want to start over | Hold the board's BOOT button for 3 seconds. This forgets the pairing for every switch. Correct `pan_id` if needed and pair again. |

## Limits and what has been tested

- **Tested:** 24 switches at once in Hilo, two-way control with Home Assistant, wireless updates that keep the pairing, and recovery after a power cut. All of this was on one board with one Hilo hub.
- **Not tested:** a hub that already has many other Zigbee devices. Hilo may have its own limit.
- **Not tested:** **List Zigbee networks** was added when the project was prepared for sharing. It compiles, but hasn't been run on a board yet.
- **Not tested yet:** long-term use over weeks.
- **Channel changes:** if the hub moves to another Zigbee channel, the board can't follow by itself and has to be paired again.
- **Shared risk:** if the board loses power, all its switches go offline together.
- **Not a real repeater:** it only passes messages for its own virtual switches, so it won't extend your Zigbee range.
- **Don't add** `ap:` (a fallback hotspot) to the Wi-Fi settings. It can't share the radio with a Zigbee repeater.

## Licence

[MIT](LICENSE)
