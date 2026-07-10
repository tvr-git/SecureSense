# SecureSense — Live Dashboard Edition

Your original keypad/LCD/PIR/buzzer alarm, unchanged in behavior, plus a
live web dashboard on your PC that shows armed status, motion, the clock,
SD card state, and a running event log.

## How it works

The Arduino already does everything it did before (keypad, LCD, buzzer,
optional SD logging). It now **also** prints two kinds of lines over USB
Serial, at 9600 baud:

```
STATUS,1,0,14:23:05,09/07/2026,0        # armed=1, motion=0, time, date, sd=0
EVENT,SYSTEM ARMED,14:23:05,09/07/2026  # a one-off event just happened
```

A small Python server on your computer reads that Serial stream, keeps
the latest state in memory, and serves a dashboard web page that polls it
once a second. No cloud, no WiFi module needed — just the USB cable
you're already using to power/program the Uno.

```
Arduino Uno  --USB Serial-->  Python (Flask + pyserial)  -->  Browser dashboard
```

## 1. Upload the Arduino sketch

Use `arduino/SecureSense.ino` — it's a drop-in replacement for your
current sketch (same libraries, same wiring, same password logic). Upload
it as usual with the Arduino IDE.

**Important:** once this is uploaded, close the Arduino IDE's Serial
Monitor before starting the dashboard server — only one program can hold
the Serial port at a time.

## 2. Install the dashboard server

Requires Python 3.8+.

```bash
cd server
pip install -r requirements.txt
```

## 3. Run it

```bash
python server.py
```

The script tries to auto-detect the Arduino's port. If it picks the
wrong one, or you want to be explicit:

```bash
python server.py --list          # see all available ports
python server.py --port COM5     # Windows example
python server.py --port /dev/ttyACM0   # Linux/Mac example
```

Then open **http://localhost:5000** in a browser. Leave the terminal
window running — that's what's reading the Arduino and serving the page.

## What you'll see

- A status badge that's grey when disconnected, amber and slowly
  breathing when armed, calm green when disarmed, and pulses red on an
  active intrusion.
- Live clock and date, pulled straight from your RTC module.
- Motion sensor, SD card, and serial port readouts.
- A running event log (armed/disarmed, wrong password attempts,
  intrusions), newest at the top, color-coded by type.

## What changed in this version

The sketch was rewritten around a small state machine instead of blocking
`delay()` calls, so the keypad and PIR sensor are checked on every single
pass through `loop()` — nothing freezes the Arduino anymore.

- **Non-blocking everything.** The buzzer, LCD messages, and alarm all use
  `millis()`-based timers instead of `delay()`. Concretely: **you can now
  type your password and disarm the system while the siren is actively
  sounding** — pressing keys during an alarm silences it immediately
  instead of waiting out a frozen 5-second `delay()`.
- **PIR warm-up.** On boot, the system spends 30 seconds in a "Warming Up"
  state before it will accept an arm command or trust motion readings —
  most PIR modules give false triggers for the first 30–60s after power-up,
  so this avoids arming into a guaranteed false alarm.
- **Lockout after repeated wrong passwords.** 3 wrong attempts in a row
  locks the keypad for 30 seconds (countdown shown on the LCD and
  dashboard). If the system was already armed, it **stays armed** through
  the lockout — a wrong password doesn't disarm anything, and PIR
  monitoring keeps running the whole time.
- **Graceful RTC failure.** A missing/failed RTC now shows an error for a
  couple of seconds and continues running without timestamps, instead of
  an infinite `while(1);` that bricked the whole device until power-cycled.

You'll notice the dashboard badge now also has WARMING UP and LOCKED OUT
(with a live countdown) states, in addition to ARMED / DISARMED / INTRUDER.

Not changed in this pass (still on the list if you want them later):
switching `String` to fixed-size `char` arrays for long-uptime RAM
stability, and moving the password into EEPROM so it can be changed
without re-flashing.

## Notes and limitations

- The dashboard only updates while `server.py` is running and the
  Arduino is plugged into that same computer via USB.
- The two short setup delays (`delay(2000)` on RTC failure, `delay(1000)`
  splash screens on boot) are intentional and only run once at startup —
  everything in the main operating loop is now non-blocking.
- If you add the SD card later, no changes are needed — the sketch already
  reports `sd_available` from `SD.begin()` and logs events to `events.txt`
  when a card is present.
- Multiple browser tabs/devices on the same network can all open
  `http://<your-pc-ip>:5000` at once to view the same live dashboard.
