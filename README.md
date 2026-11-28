# ESP32 Dual PWM Fan Controller

| Fan | PWM (blue) | Tach (white) |
|-----|-----------|--------------|
| 1   | GPIO 33   | GPIO 5       |
| 2   | GPIO 32   | GPIO 17      |

ESP32-C3 Super Mini (`pio run -e c3 -t upload`):

| Fan | PWM (blue) | Tach (white) |
|-----|-----------|--------------|
| 1   | GPIO 0    | GPIO 1       |
| 2   | GPIO 3    | GPIO 4       |

On the C3 the Wi-Fi reset button is BOOT (GPIO 9). A switch from **GPIO 10 to GND** turns Wi-Fi off
(USB-only mode, see [USB.md](USB.md#6-wi-fi-switch-usb-only-mode)).

PWM is 25 kHz (Intel 4-pin spec), 0–100 %. Tach uses 2 pulses/rev. The tach pins have the internal pull-up enabled. For clean readings, add a **10 kΩ pull-up from each tach line to 3.3 V** (not 5 V/12 V). Fan GND must be common with ESP32 GND.

## First-time setup
1. Power the board. It starts a hotspot **`FanController-XXXX`** (open, no password).
2. Join it. A captive portal should pop up. If it doesn't, browse to `http://192.168.4.1`.
3. Pick your network, enter the password and optionally a hostname, then press **Save & connect**.
4. The device reboots onto your network. Open **`http://fancontroller.local`**, or the IP shown on serial or in your router.

If the saved network can't be reached at boot, the hotspot comes back. With saved credentials and nobody connected to the hotspot, it reboots and retries every 3 minutes, which covers the router booting after a power cut.

To forget Wi-Fi, use **Wi-Fi → Forget Wi-Fi** in the UI, or hold the **BOOT** button for 5 s.

## Web UI
- `/` shows live RPM per fan, a speed slider and presets, plus device info. Speeds are saved and restored after reboot.
- `/wifi` is Wi-Fi setup.
- `/update` is the OTA firmware upload.
- API: `GET /api/status`, `POST /api/fan` (`id=0|1&duty=0..100`).

## USB control
Read RPM and set fan speeds over USB from Linux, with the `tools/fanctl.py` command-line tool or
your own code (one text command per line, one JSON line back):
```
fanctl status
fanctl set all 60
```
Setup, the full command list and the details are in [USB.md](USB.md).

## Building / flashing
```
pio run -e usb -t upload      # ESP32 dev board over USB (COM12)
pio run -e c3 -t upload       # ESP32-C3 Super Mini over USB
pio run -e ota -t upload      # over Wi-Fi via ArduinoOTA (fancontroller.local)
pio device monitor -e usb
```
Browser OTA: upload `.pio/build/usb/firmware.bin` on the `/update` page.

Bump `FW_VERSION` in `src/main.cpp` so you can see the new version in the UI.

## Notes
- **Brownout on cold boot:** the board resets once when the radio first starts, then runs fine. The USB supply is sagging. Use a better cable or port, or power the fans from their own 12 V supply instead of the board's 5 V.
- OTA and the UI have no password, so anyone on your LAN can reach them. Add `ArduinoOTA.setPassword()` / HTTP auth if that matters to you.

## License

MIT. See [LICENSE](LICENSE).
