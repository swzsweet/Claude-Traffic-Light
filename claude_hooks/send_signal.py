#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Claude Traffic Light - hook bridge.

Claude Code invokes this script for each configured lifecycle hook. The script:
  1. Reads the hook payload from stdin (JSON sent by Claude Code).
  2. Resolves the hook event name (from CLI arg, env, or the payload).
  3. Maps the event to one of the 5 traffic-light states via hook_mapping.json.
  4. Detects tool failures inside PostToolUse payloads and promotes them to TOOL_ERROR.
  5. Fires a fire-and-forget UDP packet to the ESP8266 device.

Design rule: this runs *inside* Claude Code's synchronous hook pipeline, so it
must be fast and must never fail the hook. Every error is swallowed and the
process always exits 0.
"""

import json
import os
import socket
import sys
import time

# Valid states understood by the device firmware.
VALID_STATES = {"THINKING", "WAITING_USER", "TOOL_ERROR", "TASK_COMPLETE", "IDLE"}

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(HERE, "config.json")
MAPPING_PATH = os.path.join(HERE, "hook_mapping.json")

DEFAULT_CONFIG = {
    "device_ip": "192.168.1.50",
    "device_port": 8266,
    "transport": "udp",
    "timeout_seconds": 1.0,
    "log_enabled": True,
    "log_file": "send_signal.log",
    "fallback_event_field": "hook_event_name",
    "model_name": "",
    "version_label": "",
    "version_prefix": "Claude Code",
}


def load_json(path, default):
    try:
        with open(path, "r", encoding="utf-8") as fh:
            return json.load(fh)
    except Exception:
        return default


def log(config, message):
    if not config.get("log_enabled"):
        return
    try:
        log_file = config.get("log_file", "send_signal.log")
        if not os.path.isabs(log_file):
            log_file = os.path.join(HERE, log_file)
        stamp = time.strftime("%Y-%m-%d %H:%M:%S")
        with open(log_file, "a", encoding="utf-8") as fh:
            fh.write("[{0}] {1}\n".format(stamp, message))
    except Exception:
        pass


def read_stdin_payload():
    """Read and parse the JSON payload Claude Code sends on stdin."""
    try:
        if sys.stdin is None or sys.stdin.isatty():
            return {}
        raw = sys.stdin.read()
        if not raw or not raw.strip():
            return {}
        return json.loads(raw)
    except Exception:
        return {}


def resolve_event_name(payload, config):
    """
    Resolve the hook event name. Priority:
      1. First CLI argument (lets settings.json pass an explicit name).
      2. CLAUDE_HOOK_EVENT environment variable.
      3. The payload field named by fallback_event_field (default hook_event_name).
    """
    if len(sys.argv) > 1 and sys.argv[1].strip():
        return sys.argv[1].strip()

    env_event = os.environ.get("CLAUDE_HOOK_EVENT")
    if env_event:
        return env_event.strip()

    field = config.get("fallback_event_field", "hook_event_name")
    value = payload.get(field)
    if isinstance(value, str) and value.strip():
        return value.strip()
    return ""


def is_tool_error(payload):
    """
    Inspect a PostToolUse payload for signs of a failed tool call so we can
    promote it to TOOL_ERROR even when the event name is the generic PostToolUse.
    """
    response = payload.get("tool_response")
    if isinstance(response, dict):
        if response.get("is_error") is True or response.get("isError") is True:
            return True
        if response.get("error"):
            return True
        status = str(response.get("status", "")).lower()
        if status in ("error", "failed", "failure"):
            return True
    if isinstance(response, str) and "error" in response.lower():
        return True
    # Some payloads expose a top-level exit/return code.
    for key in ("exit_code", "exitCode", "return_code", "returnCode"):
        code = payload.get(key)
        if isinstance(code, int) and code != 0:
            return True
    return False


def map_state(event_name, payload, mapping):
    """Map a hook event name to a traffic-light state."""
    event_name = (event_name or "").strip()

    # A generic PostToolUse that actually failed becomes TOOL_ERROR.
    if event_name == "PostToolUse" and is_tool_error(payload):
        return "TOOL_ERROR"

    state = mapping.get(event_name)
    if state in VALID_STATES:
        return state
    return None


def resolve_model(payload, config):
    """
    Resolve the model display name for the bottom info row. Priority:
      1. config.model_name (explicit override)
      2. CLAUDE_MODEL / CLAUDE_MODEL_DISPLAY environment variables
      3. payload model fields (Claude Code includes model info in some hooks)
    """
    override = (config.get("model_name") or "").strip()
    if override:
        return override

    for env_key in ("CLAUDE_MODEL_DISPLAY", "CLAUDE_MODEL"):
        val = os.environ.get(env_key)
        if val and val.strip():
            return val.strip()

    model = payload.get("model")
    if isinstance(model, dict):
        for key in ("display_name", "displayName", "name", "id"):
            val = model.get(key)
            if isinstance(val, str) and val.strip():
                return val.strip()
    if isinstance(model, str) and model.strip():
        return model.strip()

    for key in ("model_display_name", "model_name", "modelId", "model_id"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return val.strip()
    return ""


def resolve_version(payload, config):
    """
    Resolve the Claude Code version label. Priority:
      1. config.version_label (full explicit override, used verbatim)
      2. payload/env version + config.version_prefix
    """
    label = (config.get("version_label") or "").strip()
    if label:
        return label

    prefix = (config.get("version_prefix") or "Claude Code").strip()
    version = ""
    for key in ("version", "cli_version", "claude_code_version"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            version = val.strip()
            break
    if not version:
        env_ver = os.environ.get("CLAUDE_CODE_VERSION") or os.environ.get("CLAUDE_VERSION")
        if env_ver and env_ver.strip():
            version = env_ver.strip()

    if not version:
        return prefix  # at least show the product name
    if version[0].isdigit():
        version = "v" + version
    return "{0} {1}".format(prefix, version).strip()


def send_state(config, state, model, version):
    """Send 'STATE|MODEL|VERSION' to the device as a fire-and-forget UDP packet."""
    ip = config.get("device_ip", DEFAULT_CONFIG["device_ip"])
    port = int(config.get("device_port", DEFAULT_CONFIG["device_port"]))
    timeout = float(config.get("timeout_seconds", 1.0))

    # Strip the delimiter from dynamic fields so it can't corrupt the framing.
    model = (model or "").replace("|", "/")
    version = (version or "").replace("|", "/")
    message = "{0}|{1}|{2}".format(state, model, version)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.settimeout(timeout)
        sock.sendto(message.encode("utf-8"), (ip, port))
    finally:
        sock.close()


def main():
    config = load_json(CONFIG_PATH, dict(DEFAULT_CONFIG))
    mapping = load_json(MAPPING_PATH, {})
    payload = read_stdin_payload()

    event_name = resolve_event_name(payload, config)
    state = map_state(event_name, payload, mapping)

    if state is None:
        log(config, "ignored event='{0}' (no mapping)".format(event_name))
        return

    try:
        model = resolve_model(payload, config)
        version = resolve_version(payload, config)
        send_state(config, state, model, version)
        log(config, "event='{0}' -> state='{1}' model='{2}' version='{3}' sent to {4}:{5}".format(
            event_name, state, model, version,
            config.get("device_ip"), config.get("device_port")))
    except Exception as exc:
        log(config, "event='{0}' -> state='{1}' SEND FAILED: {2}".format(
            event_name, state, exc))


if __name__ == "__main__":
    try:
        main()
    except Exception:
        # Never let a hook failure interfere with Claude Code.
        pass
    sys.exit(0)
