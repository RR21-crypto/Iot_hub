"""Drive the board from the computer over the USB cable (talks to main/services/dev_console.c).

Close the VS Code serial monitor first (only one program can open the port).

    python tools/board.py shot screen.png        save a screenshot (PNG)
    python tools/board.py tap 240 300            touch the screen
    python tools/board.py swipe 240 100 240 400 [MS] [HOLD]  drag (HOLD keeps the finger down at the end)
    python tools/board.py open "Games"           open an app from the home screen
    python tools/board.py back                   close the open app
    python tools/board.py cmd farm state         any console command, prints the answer
    python tools/board.py log 10                 print the log for 10 seconds

Options: --port COM3 (or the BOARD_PORT environment variable).
The board is NOT reset when the port is opened.
Needs pyserial (the ESP-IDF Python has it).
"""
import base64
import os
import struct
import sys
import time
import zlib

import serial


def open_port(port):
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.1
    s.dtr = False       # keep EN / IO0 released: opening the port must not reset the board
    s.rts = False
    s.open()
    return s


def send(s, line, timeout=10.0):
    """Send one command and return (ok, list of output lines) once @@ok / @@err arrives."""
    s.reset_input_buffer()
    s.write((line + "\n").encode())
    s.flush()
    out, buf = [], b""
    end = time.time() + timeout
    hard_end = time.time() + timeout * 3        # log lines must not keep us waiting forever
    while time.time() < min(end, hard_end):
        chunk = s.read(65536)
        if not chunk:
            continue
        buf += chunk
        parts = buf.split(b"\n")
        buf = parts.pop()               # unfinished line (linear time: big screenshots stay fast)
        for raw in parts:
            text = raw.decode("utf-8", "replace").rstrip("\r")
            if text.startswith("@@ok"):
                return True, out
            if text.startswith("@@err"):
                out.append(text[2:])
                return False, out
            out.append(text)
            end = max(end, time.time() + 2.0)      # still talking: wait a bit longer
    out.append("timeout: no answer from the board (is the new firmware flashed? is the monitor closed?)")
    return False, out


def write_png(path, w, h, rgb):
    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def shot(s, path):
    for attempt in range(3):
        ok, lines = send(s, "shot", timeout=30)
        if not ok:
            print("\n".join(lines))
            continue
        w = h = 0
        rows, crc_expected = {}, None
        for line in lines:
            if line.startswith("SHOT "):
                parts = line.split()
                w, h = int(parts[1]), int(parts[2])
            elif line.startswith("R") and ":" in line[:6]:
                idx, data = line[1:].split(":", 1)
                try:
                    rows[int(idx)] = base64.b64decode(data)
                except Exception:
                    pass
            elif line.startswith("SHOT_END"):
                crc_expected = int(line.split()[1], 16)
        if not w:
            print("no screenshot header, retrying")
            continue
        for y in range(h):                  # rows lost on the way: ask for them again (same frame)
            for _ in range(3):
                if y in rows and len(rows[y]) == w * 2:
                    break
                ok_row, row_lines = send(s, f"shotrow {y}", timeout=5)
                for line in row_lines:
                    if line.startswith(f"R{y:03d}:"):
                        try:
                            rows[y] = base64.b64decode(line.split(":", 1)[1])
                        except Exception:
                            pass
        if len(rows) != h or any(len(r) != w * 2 for r in rows.values()):
            print(f"incomplete screenshot ({len(rows)}/{h} rows), retrying")
            continue
        data = b"".join(rows[y] for y in range(h))
        if crc_expected is not None and (zlib.crc32(data) & 0xFFFFFFFF) != crc_expected:
            print("checksum mismatch, retrying")
            continue
        rgb = bytearray(w * h * 3)
        for i in range(w * h):
            v = data[2 * i] | (data[2 * i + 1] << 8)
            r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
            rgb[3 * i] = (r << 3) | (r >> 2)
            rgb[3 * i + 1] = (g << 2) | (g >> 4)
            rgb[3 * i + 2] = (b << 3) | (b >> 2)
        write_png(path, w, h, bytes(rgb))
        print(f"saved {path} ({w}x{h})")
        return True
    return False


def main(argv):
    port = os.environ.get("BOARD_PORT", "COM3")
    if len(argv) >= 2 and argv[0] == "--port":
        port, argv = argv[1], argv[2:]
    if not argv:
        print(__doc__)
        return 1
    s = open_port(port)
    try:
        cmd, rest = argv[0], argv[1:]
        if cmd == "shot":
            return 0 if shot(s, rest[0] if rest else "screen.png") else 1
        if cmd == "log":
            end = time.time() + (float(rest[0]) if rest else 5)
            while time.time() < end:
                data = s.read(4096)
                if data:
                    sys.stdout.write(data.decode("utf-8", "replace"))
                    sys.stdout.flush()
            return 0
        if cmd == "cmd":
            line = " ".join(rest)
        elif cmd == "open":
            line = "open " + " ".join(rest)
        else:
            line = " ".join([cmd] + rest)
        ok, lines = send(s, line)
        for l in lines:
            print(l)
        print("ok" if ok else "FAILED")
        return 0 if ok else 1
    finally:
        s.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
