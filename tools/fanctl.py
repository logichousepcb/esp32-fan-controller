#!/usr/bin/env python3
"""fanctl - read RPM and set fan speed on the ESP32 fan controller over USB.

  fanctl status              RPM and speed of each fan
  fanctl set 1 60            fan 1 to 60 %
  fanctl set all 100         both fans to 100 %
  fanctl info                firmware version, Wi-Fi, uptime
  fanctl watch [seconds]     print status every N seconds (default 2) until Ctrl+C

Add --json to print the controller's raw JSON reply instead of a table.
The port is found automatically; override with --port or FANCTL_PORT.
Needs pyserial (Debian: apt install python3-serial). See USB.md.
"""
import argparse
import glob
import json
import os
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("fanctl: pyserial is missing. Install it with: sudo apt install python3-serial")

BAUD = 115200
REPLY_TIMEOUT = 3.0

# Tried in order when no port is given. /dev/fancontroller comes from the udev rule in this folder.
PORT_CANDIDATES = [
    "/dev/fancontroller",
    "/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_*",  # ESP32-C3 Super Mini (native USB)
    "/dev/serial/by-id/usb-1a86_USB*",                                # ESP32 dev board with CH340
    "/dev/serial/by-id/usb-Silicon_Labs_CP210*",                      # ESP32 dev board with CP2102
]


def find_port():
    for pattern in PORT_CANDIDATES:
        hits = sorted(glob.glob(pattern))
        if hits:
            return hits[0]
    sys.exit("fanctl: no fan controller found. Is it plugged in? Use --port /dev/ttyACM0 to pick one.")


def open_port(path):
    # Leave DTR/RTS at their defaults (both on). On the ESP32-C3's native USB, setting RTS on with
    # DTR off resets the chip, and DTR on during a reset drops it into the bootloader.
    try:
        ser = serial.Serial(path, BAUD, timeout=0.2)
    except serial.SerialException as e:
        hint = " (add yourself to the dialout group, then log out and in)" if "ermission" in str(e) else ""
        sys.exit(f"fanctl: cannot open {path}: {e}{hint}")
    # End any half-received line left on the controller (stray bytes from another program), then
    # throw away whatever it answered, so the first real command starts clean.
    ser.write(b"\n")
    time.sleep(0.2)
    ser.reset_input_buffer()
    return ser


def close_port(ser):
    # Drop RTS before DTR so the lines never pass through "RTS on, DTR off", which resets the C3.
    # (Linux drops both at once on close anyway; some other drivers, e.g. Windows, do not.)
    try:
        ser.rts = False
        ser.dtr = False
    except (serial.SerialException, OSError):
        pass
    ser.close()


def command(ser, line):
    """Send one command, return the controller's JSON reply as a dict."""
    ser.reset_input_buffer()  # drop any boot / Wi-Fi log text waiting in the buffer
    ser.write((line + "\n").encode())
    deadline = time.monotonic() + REPLY_TIMEOUT
    buf = b""
    while time.monotonic() < deadline:
        buf += ser.read(256)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            text = raw.decode(errors="replace").strip()
            if not text.startswith("{"):
                continue  # log output, not a reply
            try:
                reply = json.loads(text)
            except ValueError:
                continue
            if isinstance(reply, dict) and "ok" in reply:
                return reply
    sys.exit(f"fanctl: no reply to '{line}' within {REPLY_TIMEOUT:.0f} s")


def print_fans(reply):
    for f in reply["fans"]:
        print(f"fan {f['fan']}: {f['duty']:3d} %  {f['rpm']:5d} rpm")


def main():
    # --port / --json work before or after the command name
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--port", default=argparse.SUPPRESS, help="serial device (default: auto-detect)")
    common.add_argument("--json", action="store_true", default=argparse.SUPPRESS, help="print the raw JSON reply")
    p = argparse.ArgumentParser(prog="fanctl", description="ESP32 fan controller over USB", parents=[common])
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status", help="RPM and speed of each fan", parents=[common])
    s = sub.add_parser("set", help="set fan speed", parents=[common])
    s.add_argument("fan", choices=["1", "2", "all"])
    s.add_argument("duty", type=int, help="0-100 %%")
    sub.add_parser("info", help="firmware version, Wi-Fi, uptime", parents=[common])
    w = sub.add_parser("watch", help="print status repeatedly", parents=[common])
    w.add_argument("interval", nargs="?", type=float, default=2.0)
    args = p.parse_args()
    args.port = getattr(args, "port", None) or os.environ.get("FANCTL_PORT")
    args.json = getattr(args, "json", False)

    if args.cmd == "set" and not 0 <= args.duty <= 100:
        p.error("duty must be 0-100")

    ser = open_port(args.port or find_port())
    try:
        if args.cmd == "watch":
            while True:
                r = command(ser, "status")
                if args.json:
                    print(json.dumps(r), flush=True)
                else:
                    print(time.strftime("%H:%M:%S"), "  ".join(
                        f"fan {f['fan']}: {f['duty']:3d} % {f['rpm']:5d} rpm" for f in r["fans"]), flush=True)
                time.sleep(args.interval)

        line = {"status": "status", "info": "info"}.get(args.cmd) or f"set {args.fan} {args.duty}"
        r = command(ser, line)
        if not r["ok"]:
            sys.exit(f"fanctl: {r.get('err', 'error')}")
        if args.json:
            print(json.dumps(r))
        elif args.cmd == "info":
            for k, v in r.items():
                if k != "ok":
                    print(f"{k}: {v}")
        else:
            print_fans(r)
    except KeyboardInterrupt:
        pass
    finally:
        close_port(ser)


if __name__ == "__main__":
    main()
