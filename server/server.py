"""
SecureSense Dashboard Server
----------------------------
Reads the STATUS / EVENT lines streamed by the Arduino over USB Serial
and serves a live web dashboard on http://localhost:5000

Run:
    python server.py                  # auto-detect the Arduino's port
    python server.py --port COM5      # Windows: force a specific port
    python server.py --port /dev/ttyACM0   # Linux/Mac: force a specific port
    python server.py --list           # list available serial ports and exit
"""

import argparse
import threading
import time
from collections import deque
from datetime import datetime

import serial
import serial.tools.list_ports
from flask import Flask, jsonify, render_template

app = Flask(__name__)

BAUD_RATE = 9600
MAX_EVENTS = 200

state_lock = threading.Lock()
state = {
    "armed": False,
    "pir": False,
    "device_time": "--:--:--",
    "device_date": "--/--/----",
    "sd_available": False,
    "mode": "UNKNOWN",
    "lockout_remaining": 0,
    "connected": False,
    "last_update": None,
    "port": None,
}
events = deque(maxlen=MAX_EVENTS)


def find_arduino_port():
    """Best-effort auto-detect: look for a port whose description mentions
    Arduino / CH340 / USB Serial, common on Uno clones. Falls back to the
    first available port if nothing matches."""
    ports = list(serial.tools.list_ports.comports())
    if not ports:
        return None

    for p in ports:
        desc = (p.description or "").lower()
        if any(k in desc for k in ("arduino", "ch340", "usb serial", "usb-serial", "wch")):
            return p.device

    return ports[0].device


def parse_line(line):
    parts = line.strip().split(",")
    if not parts:
        return

    tag = parts[0]

    if tag == "STATUS" and len(parts) >= 6:
        with state_lock:
            state["armed"] = parts[1] == "1"
            state["pir"] = parts[2] == "1"
            state["device_time"] = parts[3]
            state["device_date"] = parts[4]
            state["sd_available"] = parts[5] == "1"
            # mode and lockout_remaining were added later - stay compatible
            # with the older 6-field STATUS line from the first sketch.
            state["mode"] = parts[6] if len(parts) >= 7 else "UNKNOWN"
            try:
                state["lockout_remaining"] = int(parts[7]) if len(parts) >= 8 else 0
            except ValueError:
                state["lockout_remaining"] = 0
            state["connected"] = True
            state["last_update"] = datetime.now().isoformat()

    elif tag == "EVENT" and len(parts) >= 4:
        entry = {
            "event": parts[1],
            "time": parts[2],
            "date": parts[3],
            "received_at": datetime.now().isoformat(),
        }
        with state_lock:
            events.appendleft(entry)


def serial_reader(port_name):
    while True:
        try:
            with state_lock:
                state["connected"] = False

            print(f"Connecting to {port_name} @ {BAUD_RATE}...")
            ser = serial.Serial(port_name, BAUD_RATE, timeout=2)
            # Arduino resets on serial connect; give it a moment to boot.
            time.sleep(2)

            with state_lock:
                state["port"] = port_name

            print("Connected. Listening for STATUS/EVENT lines...")

            while True:
                raw = ser.readline()
                if not raw:
                    continue
                try:
                    line = raw.decode("utf-8", errors="ignore")
                except Exception:
                    continue

                if line.startswith("STATUS,") or line.startswith("EVENT,"):
                    parse_line(line)

        except serial.SerialException as e:
            print(f"Serial error ({e}). Retrying in 3s...")
            with state_lock:
                state["connected"] = False
            time.sleep(3)
        except Exception as e:
            print(f"Unexpected error: {e}. Retrying in 3s...")
            time.sleep(3)


@app.route("/")
def index():
    return render_template("index.html")


@app.route("/api/status")
def api_status():
    with state_lock:
        return jsonify(dict(state))


@app.route("/api/events")
def api_events():
    with state_lock:
        return jsonify(list(events))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", help="Serial port, e.g. COM5 or /dev/ttyACM0")
    parser.add_argument("--list", action="store_true", help="List serial ports and exit")
    args = parser.parse_args()

    if args.list:
        ports = list(serial.tools.list_ports.comports())
        if not ports:
            print("No serial ports found.")
        for p in ports:
            print(f"  {p.device}  -  {p.description}")
        raise SystemExit(0)

    chosen_port = args.port or find_arduino_port()

    if not chosen_port:
        print("No serial port found. Plug in the Arduino, or run with --list to see options.")
        raise SystemExit(1)

    reader_thread = threading.Thread(target=serial_reader, args=(chosen_port,), daemon=True)
    reader_thread.start()

    print("Dashboard running at http://localhost:5000")
    app.run(host="0.0.0.0", port=5000, debug=False)
