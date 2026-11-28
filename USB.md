# USB control (Linux)

The controller can be driven entirely over USB: read each fan's RPM and set its speed from a script,
a service or the command line. This works alongside the web UI. Both see the same fan settings.

Tested with firmware 1.2.0 on the ESP32-C3 Super Mini. The ESP32 dev board build has the same
commands on its USB-serial chip.

## 1. Plug it in

| Board | Shows up as | Stable name (no setup needed) |
|---|---|---|
| ESP32-C3 Super Mini | `/dev/ttyACM0` | `/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_<MAC>-if00` |
| ESP32 dev board (CH340) | `/dev/ttyUSB0` | `/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` |

Check with `ls -l /dev/serial/by-id/`. The `ttyACM0` / `ttyUSB0` number can change between boots
or when other USB-serial devices are plugged in; the `by-id` name does not.

The fans' 12 V comes from their own supply. Join the 12 V supply's GND to the board's GND. USB only
powers the controller.

## 2. One-time setup on Debian

```bash
# serial port access for your user (log out and back in afterwards)
sudo usermod -aG dialout $USER

# pyserial for fanctl
sudo apt install python3-serial

# install fanctl
sudo install -m 755 tools/fanctl.py /usr/local/bin/fanctl

# optional but recommended: /dev/fancontroller, and keep ModemManager off the port
sudo cp tools/99-fancontroller.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger
```

ModemManager (installed on many Debian desktops) probes new serial ports with modem commands.
The udev rule tells it to leave the controller alone. On a server without ModemManager it's
harmless either way.

## 3. fanctl

```bash
fanctl status              # fan 1:  35 %   1180 rpm
                           # fan 2:  35 %   1215 rpm
fanctl set 1 60            # fan 1 to 60 %
fanctl set all 100         # both fans to 100 %
fanctl info                # firmware version, Wi-Fi, IP, uptime
fanctl watch 2             # status every 2 s until Ctrl+C
fanctl status --json       # raw reply, for scripts
```

`fanctl` finds the controller by itself (`/dev/fancontroller`, then the `by-id` names above). To
pick a port yourself use `--port /dev/ttyACM0` or set `FANCTL_PORT`. It exits non-zero on any
error, so scripts can check `$?`.

Speeds are saved on the controller about 3 s after the last change and restored at power-up, so a
reboot of the server or the controller keeps the last setting.

## 4. The serial protocol

For your own code (Python, Bash, a service in any language). 115200 baud, 8N1 (the baud rate is
ignored on the C3's native USB but set it anyway).

- Send one command per line, ending in `\n` (or `\r`). Commands are case-insensitive.
- Every command gets exactly **one line of JSON** back, always with an `"ok"` field.
- The controller also prints log text (boot messages, Wi-Fi status). Those lines are never JSON
  with `"ok"`, so **skip any line that isn't**.

| Command | Reply |
|---|---|
| `status` (or `s`) | `{"ok":true,"fans":[{"fan":1,"duty":35,"rpm":1180},{"fan":2,"duty":35,"rpm":1215}]}` |
| `set <1\|2\|all> <0-100>` | Same as `status`, with the new duty. RPM takes 1-3 s to settle. |
| `info` | `{"ok":true,"fans":[...],"version":"1.1.0","host":"fancontroller","ap":false,"ssid":"...","ip":"...","rssi":-62,"wifi":true,"wifiSwitch":"wifi-on","uptime":149,"heap":183184}` |
| `help` | `{"ok":true,"commands":[...]}` |
| anything wrong | `{"ok":false,"err":"duty must be 0-100"}` |

- `duty` is the PWM duty in percent. `rpm` is measured once a second from the tach line, 2 pulses
  per revolution.
- Lines longer than 64 characters are rejected with `"line too long"`.

Minimal Python example:

```python
import serial, json
s = serial.Serial("/dev/fancontroller", 115200, timeout=1)  # leave DTR/RTS at their defaults
def cmd(line):
    s.reset_input_buffer()
    s.write((line + "\n").encode())
    while True:
        text = s.readline().decode(errors="replace").strip()
        if not text:
            raise TimeoutError(line)
        if text.startswith("{"):
            r = json.loads(text)
            if "ok" in r:
                return r
print(cmd("set all 70"))
print(cmd("status")["fans"])
```

### Important: don't toggle DTR/RTS on the C3

The C3's native USB uses the DTR and RTS lines the way flashing tools do: **RTS on with DTR off
resets the chip**, and a reset with DTR on drops it into the bootloader (the fans then run at full
speed and stop reporting until it's unplugged or reset). In practice:

- Open the port normally and leave DTR/RTS alone. Linux turns both on together when the port
  opens and off together when it closes, which is safe.
- Don't set `dtr=False` / `rts=False` in pyserial before opening, and don't use terminal programs'
  "toggle DTR/RTS" options.
- `fanctl` already does the right thing, including on other operating systems.
- Keep the port open in a long-running program rather than opening it for every command. That's
  cheaper, and the safest option.

## 5. Behaviour to know about for GPU cooling

- **Power-up and reset:** until the firmware starts (about 1 s), the PWM pins aren't driven and
  4-pin fans run at **full speed**. Then the saved speed is applied.
- **If the host program stops:** the fans stay at the last speed that was set. Nothing lowers
  or raises it on its own.
- **Fans without 12 V** can show small phantom RPM readings (the tach line floats and picks up
  noise). With 12 V connected the readings are clean.
- **Wi-Fi:** the controller still joins its saved Wi-Fi (or, if it can't, opens its setup
  hotspot). While a USB host is connected it no longer reboots every 3 minutes to retry Wi-Fi,
  so the USB port stays put. To run USB-only, use the Wi-Fi switch (next section).

## 6. Wi-Fi switch (USB-only mode)

On the ESP32-C3 Super Mini, a switch from **GPIO 10 to GND** turns Wi-Fi off. No resistor is
needed (the internal pull-up is used).

| Switch | GPIO 10 | Wi-Fi, hotspot, web UI, Wi-Fi updates | Fans and USB control |
|---|---|---|---|
| Off (open) | high | on | on |
| On (closed) | grounded | **off** (radio fully off) | on |

- It's checked at power-up, so with the switch on the radio never starts.
- Flipping it while running takes effect within a fraction of a second, **without a reboot**:
  turning Wi-Fi off is instant, turning it back on reconnects to the saved network (or opens
  the setup hotspot). USB commands keep working throughout.
- `fanctl info` shows it: `wifiSwitch: wifi-off` / `wifi-on`, and `wifi: True/False` for whether
  the network is actually running.
- If the switch wire breaks, the pin reads high and Wi-Fi comes back on.
- With Wi-Fi off, firmware updates are over USB only (see above).
- The ESP32 dev board build has no switch (`wifiSwitch: none`).
- **Firmware updates over USB** from the Debian box: `pio run -e c3 -t upload --upload-port
  /dev/ttyACM0`. Close any program holding the port first. The fans run at full speed for the
  few seconds of the update.
