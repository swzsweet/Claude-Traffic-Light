#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Manual test tool for Claude Traffic Light.

Sends a chosen state (or cycles through all of them) to the device so you can
verify wiring, Wi-Fi and firmware without running Claude Code.

Usage:
  python test_signal.py THINKING            # send one state
  python test_signal.py cycle               # cycle all states, 3s each
  python test_signal.py THINKING 192.168.1.77 8266   # override ip/port
"""

import json
import os
import socket
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(HERE, "config.json")

STATES = ["IDLE", "THINKING", "WAITING_USER", "TOOL_ERROR", "TASK_COMPLETE"]


def load_config():
    try:
        with open(CONFIG_PATH, "r", encoding="utf-8") as fh:
            return json.load(fh)
    except Exception:
        return {"device_ip": "192.168.1.50", "device_port": 8266}


def send(ip, port, state, model="Opus 4.8", version="Claude Code v2.1.168"):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.settimeout(1.0)
        message = "{0}|{1}|{2}".format(state, model, version)
        sock.sendto(message.encode("utf-8"), (ip, int(port)))
        print("sent '{0}' -> {1}:{2}".format(message, ip, port))
    finally:
        sock.close()


def main():
    config = load_config()
    ip = config.get("device_ip", "192.168.1.50")
    port = config.get("device_port", 8266)

    if len(sys.argv) < 2:
        print(__doc__)
        print("Known states:", ", ".join(STATES))
        return

    arg = sys.argv[1].strip()
    if len(sys.argv) >= 3:
        ip = sys.argv[2].strip()
    if len(sys.argv) >= 4:
        port = sys.argv[3].strip()

    if arg.lower() == "cycle":
        for state in STATES:
            send(ip, port, state)
            time.sleep(3)
        return

    state = arg.upper()
    if state not in STATES:
        print("Unknown state '{0}'. Known: {1}".format(arg, ", ".join(STATES)))
        return
    send(ip, port, state)


if __name__ == "__main__":
    main()
