#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Device simulator for Claude Traffic Light.

Listens on the same UDP port as the real ESP8266 and renders the received
state as an ASCII traffic light in the terminal. Lets you verify the whole
chain (Claude hook -> send_signal.py -> UDP) without any hardware.

It also mirrors the firmware's local behavior:
  - blinking states blink in the terminal
  - TASK_COMPLETE auto-releases to IDLE after the hold window

Usage:
  python device_sim.py                 # bind 0.0.0.0 : port-from-config
  python device_sim.py 8266            # override port
  python device_sim.py 8266 0.0.0.0    # override port + bind address

Point config.json's device_ip at this machine (127.0.0.1 for local-only),
then run Claude Code or test_signal.py and watch the light here.
"""

import json
import os
import socket
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(HERE, "config.json")

# Must match the firmware.
TASK_COMPLETE_HOLD_S = 60.0
BLINK_INTERVAL_S = 0.45

VALID = {"IDLE", "THINKING", "WAITING_USER", "TOOL_ERROR", "TASK_COMPLETE"}

# ANSI colors for the terminal lamps.
RESET = "\033[0m"
DIM = "\033[2;90m"          # dim gray = lamp off
RED = "\033[1;91m"
YELLOW = "\033[1;93m"
GREEN = "\033[1;92m"
CYAN = "\033[1;96m"

# (lamp, blinking, label) per state. lamp in {"RED","YELLOW","GREEN"}.
STATE_INFO = {
    "THINKING":      ("YELLOW", True,  "THINKING"),
    "WAITING_USER":  ("RED",    False, "WAITING USER"),
    "TOOL_ERROR":    ("RED",    True,  "TOOL ERROR"),
    "TASK_COMPLETE": ("GREEN",  False, "TASK COMPLETE"),
    "IDLE":          ("GREEN",  True,  "IDLE"),
}


class Light:
    def __init__(self):
        self.state = "IDLE"
        self.entered_at = time.time()
        self.lock = threading.Lock()

    def set(self, state):
        with self.lock:
            self.state = state
            self.entered_at = time.time()

    def snapshot(self):
        with self.lock:
            return self.state, self.entered_at


def parse_state(raw):
    s = raw.strip().upper()
    # Tolerate JSON wrapper like {"state":"THINKING"}.
    for name in ("TASK_COMPLETE", "WAITING_USER", "TOOL_ERROR", "THINKING", "IDLE"):
        if name in s:
            return name
    return None


def lamp_glyph(color, lit):
    paint = {"RED": RED, "YELLOW": YELLOW, "GREEN": GREEN}[color]
    return (paint if lit else DIM) + "(" + ("O" if lit else " ") + ")" + RESET


def render(state, blink_on):
    color, blinking, label = STATE_INFO[state]
    lit = blink_on if blinking else True

    red_lit = (color == "RED") and lit
    yel_lit = (color == "YELLOW") and lit
    grn_lit = (color == "GREEN") and lit

    lines = [
        "\033[2J\033[H",  # clear screen + home
        CYAN + "  Claude Traffic Light - device simulator" + RESET,
        "",
        "        +-------+",
        "        |  " + lamp_glyph("RED", red_lit) + "  |",
        "        |  " + lamp_glyph("YELLOW", yel_lit) + "  |",
        "        |  " + lamp_glyph("GREEN", grn_lit) + "  |",
        "        +-------+",
        "",
        "   state : " + CYAN + state + RESET,
        "   mode  : " + ("blink" if blinking else "solid"),
        "   label : " + label,
        "",
        DIM + "   (Ctrl+C to quit)" + RESET,
    ]
    sys.stdout.write("\n".join(lines) + "\n")
    sys.stdout.flush()


def receiver(sock, light):
    while True:
        try:
            data, addr = sock.recvfrom(256)
        except OSError:
            break
        state = parse_state(data.decode("utf-8", errors="replace"))
        if state in VALID:
            light.set(state)


def main():
    config = {}
    try:
        with open(CONFIG_PATH, "r", encoding="utf-8") as fh:
            config = json.load(fh)
    except Exception:
        pass

    port = int(config.get("device_port", 8266))
    bind_addr = "0.0.0.0"
    if len(sys.argv) >= 2:
        port = int(sys.argv[1])
    if len(sys.argv) >= 3:
        bind_addr = sys.argv[2]

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_addr, port))
    print("listening on {0}:{1} ...".format(bind_addr, port))

    light = Light()
    t = threading.Thread(target=receiver, args=(sock, light), daemon=True)
    t.start()

    blink_on = True
    last_toggle = time.time()
    last_rendered = None

    try:
        while True:
            now = time.time()
            state, entered_at = light.snapshot()

            # Auto-release TASK_COMPLETE -> IDLE, like the firmware.
            if state == "TASK_COMPLETE" and now - entered_at >= TASK_COMPLETE_HOLD_S:
                light.set("IDLE")
                state = "IDLE"

            if now - last_toggle >= BLINK_INTERVAL_S:
                blink_on = not blink_on
                last_toggle = now

            frame = (state, blink_on)
            if frame != last_rendered:
                render(state, blink_on)
                last_rendered = frame

            time.sleep(0.05)
    except KeyboardInterrupt:
        print("\nbye")
    finally:
        sock.close()


if __name__ == "__main__":
    main()
