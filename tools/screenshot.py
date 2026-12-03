"""Take screenshots from an Open Deck display over USB.

usage:
  python tools/screenshot.py COM8 out.png                  picture on screen now
  python tools/screenshot.py COM8 out.png "tab 1" "detail 2"   run commands first

Commands: see src/serial_cmd.cpp (tab N, detail N, filament N, close, saver, demo 1|0).
Needs pyserial (pip install pyserial). Only Python's standard library otherwise.

The 7" panel's pixels are about 7 % wider than high, so its picture is stretched to
862 x 480 to look like the real screen. Pass --raw for the plain 800 x 480 pixels.
The Tab5 picture (1280 x 720, square pixels) is saved as it is.
"""
import base64
import struct
import sys
import time
import zlib

import serial

PIX_ASPECT = 0.9286   # pixel height / width of the panel (same as in the firmware)


def unpack(data, count):
    px, i = [], 0
    while len(px) < count:
        h = data[i]
        i += 1
        if h < 128:
            n = h + 1
            px.extend(struct.unpack_from("<%dH" % n, data, i))
            i += 2 * n
        else:
            v = struct.unpack_from("<H", data, i)[0]
            i += 2
            px.extend([v] * (h - 126))
    return px


def to_rgb(px, w, h, out_w):
    if out_w == w:   # no stretching: plain conversion (fast)
        lut = [bytes(((((v >> 11) & 31) * 255 // 31), (((v >> 5) & 63) * 255 // 63), ((v & 31) * 255 // 31)))
               for v in range(65536)]
        return [b"".join(lut[v] for v in px[y * w:(y + 1) * w]) for y in range(h)]
    rows = []
    for y in range(h):
        row = px[y * w:(y + 1) * w]
        rgb = []
        for x in range(out_w):
            # linear interpolation between the two nearest source pixels
            sx = (x + 0.5) * w / out_w - 0.5
            x0 = max(0, min(w - 1, int(sx)))
            x1 = min(w - 1, x0 + 1)
            f = min(max(sx - x0, 0.0), 1.0)
            c = []
            for v in (row[x0], row[x1]):
                c.append((((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31))
            rgb += [round(c[0][k] * (1 - f) + c[1][k] * f) for k in range(3)]
        rows.append(bytes(rgb))
    return rows


def write_png(path, rows, w, h):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + r for r in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def command(port, cmd, wait=1.5):
    port.write((cmd + "\n").encode())
    end = time.time() + 5
    while time.time() < end:
        line = port.readline().decode(errors="replace").strip()
        if line.startswith("#OK") or line.startswith("#ERR"):
            if line.startswith("#ERR"):
                sys.exit("display: " + line)
            break
    time.sleep(wait)   # let animations settle


def parse_part(line):
    """'#S<part>,<crc>,<base64>' -> (part, bytes), or None when the line is damaged."""
    try:
        idx, crc, b64 = line[2:].split(",", 2)
        data = base64.b64decode(b64, validate=True)
        if zlib.crc32(data) != int(crc, 16):
            return None
        return int(idx, 16), data
    except (ValueError, base64.binascii.Error):
        return None


def read_parts(port, parts, until, timeout):
    """Collect parts until a line starting with `until` (or the timeout)."""
    end = time.time() + timeout
    while time.time() < end:
        line = port.readline().decode(errors="replace").strip()
        if line.startswith("#SHOT-ERROR"):
            sys.exit(line)
        if line.startswith("#S") and not line.startswith("#SHOT"):
            p = parse_part(line)
            if p:
                parts[p[0]] = p[1]
                if until == "part":
                    return True
        elif until != "part" and line.startswith(until):
            return line
    return None


FAST_BAUD = 921600


def shot(port):
    port.write(b"done\n")   # ends a transfer that may still be waiting from an earlier run
    time.sleep(0.3)
    port.reset_input_buffer()
    port.write(f"shot {FAST_BAUD}\n".encode())
    parts = {}
    if read_parts(port, parts, "#SHOT-BAUD", 15):
        port.baudrate = FAST_BAUD
    begin = read_parts(port, parts, "#SHOT-BEGIN", 15)
    if not begin:
        port.baudrate = 115200
        sys.exit("no answer from the display")
    _, w, h, size, count = begin.split()
    w, h, size, count = int(w), int(h), int(size), int(count)
    read_parts(port, parts, "#SHOT-END", 180)
    # fetch damaged / missing parts again
    for attempt in range(5):
        missing = [i for i in range(count) if i not in parts]
        if not missing:
            break
        print(f"fetching {len(missing)} damaged part(s) again")
        for i in missing:
            port.write(f"part {i}\n".encode())
            read_parts(port, parts, "part", 3)
    port.write(b"done\n")   # the display goes on and switches back to 115200
    port.flush()
    time.sleep(0.3)
    port.baudrate = 115200
    if len(parts) != count:
        sys.exit("transfer error, please try again")
    data = b"".join(parts[i] for i in range(count))
    if len(data) != size:
        sys.exit("transfer error (size), please try again")
    return unpack(data, w * h), w, h


def main():
    args = [a for a in sys.argv[1:] if a != "--raw"]
    if len(args) < 2:
        sys.exit(__doc__)
    port_name, out, cmds = args[0], args[1], args[2:]
    # no DTR/RTS toggling: opening the port must not reset the board
    port = serial.Serial()
    port.port, port.baudrate, port.timeout = port_name, 115200, 2
    port.dtr = port.rts = False
    # Tab5 (the ESP32-P4's own USB Serial/JTAG, vendor 0x303A): DTR low while RTS falls
    # resets the chip, so keep DTR high there
    try:
        from serial.tools import list_ports
        if any(p.device == port_name and p.vid == 0x303A for p in list_ports.comports()):
            port.dtr = True
    except Exception:
        pass
    port.open()
    for c in cmds:
        command(port, c)
    px, w, h = shot(port)
    port.close()
    # only the 7" panel (800 x 480) has non-square pixels; the Tab5 (1280 x 720) has square ones
    out_w = w if ("--raw" in sys.argv or w != 800) else round(w / PIX_ASPECT)
    write_png(out, to_rgb(px, w, h, out_w), out_w, h)
    print(f"saved {out} ({out_w} x {h})")


if __name__ == "__main__":
    main()
