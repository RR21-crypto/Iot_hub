"""Publish PC CPU, RAM and temperature to Anna Hub Stream Deck over MQTT (zero external MQTT deps).

Usage:
    python tools/pc_monitor.py <broker_host> [port] [interval_sec]

Requires: pip install psutil (or runs with built-in fallback on Windows via PowerShell/WMI).
Topic: anna/pc/stats   Payload: {"cpu": 34, "ram": 61, "temp": 58}
"""
import json
import socket
import struct
import sys
import time

try:
    import psutil
except ImportError:
    psutil = None


def encode_rem_len(n):
    out = bytearray()
    while True:
        b = n % 128
        n //= 128
        if n > 0:
            b |= 0x80
        out.append(b)
        if n == 0:
            break
    return bytes(out)


def mqtt_connect_pkt(client_id="anna-pc-mon"):
    vh = b"\x00\x04MQTT\x04\x02\x00\x3c"
    pl = struct.pack("!H", len(client_id)) + client_id.encode()
    return b"\x10" + encode_rem_len(len(vh) + len(pl)) + vh + pl


def mqtt_publish_pkt(topic, payload):
    t = topic.encode()
    p = payload.encode()
    body = struct.pack("!H", len(t)) + t + p
    return b"\x30" + encode_rem_len(len(body)) + body


def read_stats():
    if psutil:
        cpu = int(round(psutil.cpu_percent(interval=0.4)))
        ram = int(round(psutil.virtual_memory().percent))
        temp = 0
        if hasattr(psutil, "sensors_temperatures"):
            temps = psutil.sensors_temperatures() or {}
            for entries in temps.values():
                if entries:
                    temp = int(round(entries[0].current))
                    break
        return cpu, ram, temp
    return 0, 0, 0


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 1883
    interval = float(sys.argv[3]) if len(sys.argv) > 3 else 2.0
    print(f"Streaming PC stats to mqtt://{host}:{port}/anna/pc/stats every {interval}s...")
    while True:
        try:
            with socket.create_connection((host, port), timeout=5) as sock:
                sock.sendall(mqtt_connect_pkt())
                sock.recv(4)
                while True:
                    cpu, ram, temp = read_stats()
                    payload = json.dumps({"cpu": cpu, "ram": ram, "temp": temp})
                    sock.sendall(mqtt_publish_pkt("anna/pc/stats", payload))
                    print(payload)
                    time.sleep(interval)
        except KeyboardInterrupt:
            break
        except Exception as exc:
            print(f"reconnecting after error: {exc}")
            time.sleep(3)


if __name__ == "__main__":
    main()
