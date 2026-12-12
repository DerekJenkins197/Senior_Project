# wifi_motor

Lock/unlock the 15 mm geared stepper (SAA1042 driver) with an RDM6300 RFID tag or from a
web page. The Pico W broadcasts its own Wi-Fi network, hands out addresses with a built-in
DHCP server, and serves a page with an **Unlock / Lock** button and the **last tag UID read**.

- **Unlock** turns the output shaft **90° clockwise**.
- **Lock** turns it **back 90° counter-clockwise**.
- **Valid tag on the reader** unlocks. Once no valid frame has arrived for 500 ms
  (`RFID_GONE_MS`), or as soon as a different tag is read, it locks again.

Built from `motor_test` (stepper driver and console), the RDM6300 code from `pico_demo`
on the `project_demo` branch, and the access-point web server from `pico_webserver`. FreeRTOS, with lwIP running in its own thread
(`pico_cyw43_arch_lwip_sys_freertos`).

## Connect

1. Power the Pico W **with the shaft in the locked position**. That position is treated as locked (position 0).
2. Join the Wi-Fi network **`SmartTrigger`**, password **`smarttrigger`**.
3. Open **http://192.168.4.1**.

The page shows Locked / Unlocked / Unlocking… / Locking…, the shaft angle, and the last
tag read: its UID (the 10 hex data chars), whether it was authorized, and how long ago it was read. Pressing the
button while the shaft is moving reverses it from where it is. Lock and unlock go to fixed
positions (0 and 350 pulses), so repeated presses never drift.

Phones may warn that the network has no internet. Stay connected anyway.

## Motor and wiring

Same as `motor_test`: 1400 half-step pulses per output turn (20 steps × 2 × 1:35 gearbox),
so 90° is 350 pulses. That takes about 1.75 s at the default 5 ms step period.

| SAA1042 pin | Function | Connected to |
|---|---|---|
| 1, 3 | Coil A | Black / Brown |
| 2, 15 | V_M (motor supply) | 5 V |
| 4, 5, 12, 13 | GND | GND (shared with the Pico) |
| 6 | Bias | 47 k to GND |
| 7 | Clock | **GP22** (Pico pin 29) |
| 8 | Full/Half step | 5 V (half step) |
| 9 | Set | GND |
| 10 | CW/CCW | **GP21** (Pico pin 27) |
| 11 | V_D (logic supply) | 5 V |
| 14, 16 | Coil B | Orange / Yellow |

| Pico W | RDM6300 |
|---|---|
| GP17 (pin 22, UART0 RX) | TX (9600 8N1), **through a 2 k series resistor** (the module's TX is 5 V) |
| VBUS / 5 V | +5V |
| GND | GND |

The turn angle is `LOCK_TURN_DEGREES` in `include/stepper.h`.

## RFID

- The valid tag is `RFID_VALID_TAG` in `include/rfid.h`. It defaults to `BEAD101000`, the EM410x card
  BE AD 10 10 00. Change it at configure time with `-DRFID_VALID_TAG=...` (upper case, 10 chars).
- Every frame's XOR checksum is checked. A bad checksum never unlocks.
- The web button and console still work alongside the reader. The reader only acts when
  the valid tag arrives or leaves. For example, if you press Lock while the tag is on the
  reader, the shaft stays locked until the tag is taken off and presented again.
- `-DRFID_DEBUG_STREAM=1` logs every byte from the reader and the GP17 line level every 2 s.
- Self-test without a card: `-DRFID_SELFTEST=1` (internal UART loopback, no wiring) or
  `-DRFID_SELFTEST=2` (jumper GP16 → GP17). Either one sends a fake valid tag and a fake invalid tag in turn every 2 s,
  so the shaft unlocks and locks by itself. These are cached options, so set them back to 0 afterwards.

## Build

```sh
cmake -S wifi_motor -B wifi_motor/build -G Ninja \
  -DPICO_SDK_PATH=$HOME/UofU-Adv-Embedded-Fall2026/lib/pico-sdk \
  -DFREERTOS_KERNEL_PATH=$HOME/UofU-Adv-Embedded-Fall2026/lib/freertos
cmake --build wifi_motor/build
```

To change the network name or password, add `-DAP_SSID="..." -DAP_PASSWORD="..."`.
The password must be at least 8 characters. Only boards with Wi-Fi are supported (`pico_w`, the default, or `pico2_w`).

## Flash

```sh
picotool load -fx wifi_motor/build/wifi_motor.elf
```

Or hold BOOTSEL while plugging in and copy `wifi_motor/build/wifi_motor.uf2` to the RPI-RP2 drive.

## Serial console

`picocom -b 115200 /dev/ttyACM0` (quit: Ctrl+A then Ctrl+X). Every 10 s the Pico prints the
address to open, and it logs each web request, tag read and move. `?` also shows the last tag.

| Command | Action |
|---|---|
| `l` | toggle lock / unlock (same as the web button) |
| `L` / `U` | lock / unlock |
| `z` | call the current position locked (use after jogging the shaft into place) |
| `f N` / `b N` | turn N pulses CW / CCW (no N = 1 output rev) |
| `r` / `R` | run CW / CCW until `s` |
| `s` | stop |
| `p MS` | ms between pulses, 5–2000 (default 5, the fastest) |
| `?` | help + status |

If the shaft wasn't locked at power-up, jog it into place with `f` / `b` and press `z`.

## HTTP endpoints

| Path | Action |
|---|---|
| `/` | the page |
| `/api/status` | JSON: `locked`, `unlocked`, `moving`, `target_unlocked`, `position`, `degrees`, and `rfid` {`uid`, `checksum_ok`, `authorized`, `present`, `reads`, `age_ms`} |
| `/api/toggle` | lock ↔ unlock, returns status |
| `/api/lock` / `/api/unlock` | go to that position, returns status |

## Notes

- There is no login: anyone who knows the Wi-Fi password can work the motor, even without a tag. That is fine
  for a bench demo but not for the final product.
- **Status LED:** blinks once a second once the Wi-Fi chip is up, and toggles on every step.
