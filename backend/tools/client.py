import base64
import binascii
import json
import os
import signal
import struct
import sys
import threading
import time
import uuid
from typing import Any, Dict

import paho.mqtt.client as mqtt

# parametry połączenia z brokerem do ustawienia
BROKER_HOST = os.getenv("MQTT_HOST", "10.49.161.171")
BROKER_PORT = int(os.getenv("MQTT_PORT", "1883") or 1883)
MQTT_USER = os.getenv("MQTT_USER", "b4ad95e3decba61fb2f13bdd7f360fff7ce009e833eece72ba4587c59812cee6")
MQTT_PASS = os.getenv("MQTT_PASS", "iot2026")
DEVICE_TOKEN = os.getenv("DEVICE_TOKEN", "80B54EC6A5FC")

DEFAULT_WATER_MAX_DELTA = 10

MQTT_TOPIC_BASE = f"devices/{DEVICE_TOKEN}"

TOPICS = [
    (f"{MQTT_TOPIC_BASE}/telemetry/#", 1),
    (f"{MQTT_TOPIC_BASE}/telemetry/camera/chunk", 1),
    (f"{MQTT_TOPIC_BASE}/command", 1),
    (f"{MQTT_TOPIC_BASE}/config", 1),
    (f"{MQTT_TOPIC_BASE}/ack", 1),
]

PENDING = {}
PENDING_LOCK = threading.Lock()

CAPTURES_DIR = "captures"
CAM_SESSIONS: Dict[str, Dict[str, Any]] = {}
CAM_SESSIONS_LOCK = threading.Lock()
RAW_FORMATS = {"gray", "grayscale", "rgb565"}
RAW_FORMAT_ALIASES = {
    "grayscale": "gray",
}

FILTERS = {
    "telemetry": True,
    "ack": True,
    "config": False,
    "command": False,
    "status": False,
}

PREFIXES = {
    "telemetry": "[TEL]",
    "ack": "[ACK]",
    "config": "[CFG]",
    "command": "[CMD]",
    "status": "[STS]",
}

def classify_topic(topic: str) -> str:
    if "/telemetry/" in topic:
        return "telemetry"
    if topic.endswith("/ack"):
        return "ack"
    if "/status/" in topic:
        return "status"
    if "/command" in topic:
        return "command"
    if "/config" in topic:
        return "config"
    return "telemetry"

def format_filters() -> str:
    parts = [f"{name}={'on' if enabled else 'off'}" for name, enabled in FILTERS.items()]
    return "Filters: " + ", ".join(parts)

def show_filters():
    print(format_filters())

def ensure_captures_dir():
    os.makedirs(CAPTURES_DIR, exist_ok=True)

def normalize_format(fmt: str | None) -> str:
    if not fmt:
        return "jpeg"
    return RAW_FORMAT_ALIASES.get(fmt, fmt)

def bmp_from_gray(data: bytes, width: int, height: int) -> bytes:
    row_size = ((width + 3) // 4) * 4
    image_size = row_size * height
    palette_size = 256 * 4
    header_size = 14 + 40 + palette_size
    file_size = header_size + image_size

    header = bytearray()
    header += b"BM"
    header += struct.pack("<IHHI", file_size, 0, 0, header_size)
    header += struct.pack("<IIIHHIIIIII",
                          40, width, height, 1, 8, 0, image_size,
                          0, 0, 256, 0)
    for i in range(256):
        header += struct.pack("<BBBB", i, i, i, 0)

    body = bytearray()
    pad = b"\x00" * (row_size - width)
    for y in range(height - 1, -1, -1):
        offset = y * width
        body += data[offset:offset + width]
        body += pad

    return bytes(header + body)

def bmp_from_rgb565(data: bytes, width: int, height: int) -> bytes:
    row_size = ((width * 3 + 3) // 4) * 4
    image_size = row_size * height
    header_size = 14 + 40
    file_size = header_size + image_size

    header = bytearray()
    header += b"BM"
    header += struct.pack("<IHHI", file_size, 0, 0, header_size)
    header += struct.pack("<IIIHHIIIIII",
                          40, width, height, 1, 24, 0, image_size,
                          0, 0, 0, 0)

    body = bytearray()
    pad = b"\x00" * (row_size - width * 3)
    for y in range(height - 1, -1, -1):
        row_start = y * width * 2
        for x in range(width):
            idx = row_start + x * 2
            value = (data[idx] << 8) | data[idx + 1]
            r = ((value >> 11) & 0x1F) << 3
            g = ((value >> 5) & 0x3F) << 2
            b = (value & 0x1F) << 3
            body += bytes((b, g, r))
        body += pad

    return bytes(header + body)

def try_finalize_capture(request_id: str):
    with CAM_SESSIONS_LOCK:
        entry = CAM_SESSIONS.get(request_id)
        if not entry:
            return
        expected = entry.get("chunks")
        if not isinstance(expected, int) or expected <= 0:
            return
        received = entry.get("received", {})
        if len(received) < expected:
            return

        parts = []
        for idx in range(expected):
            chunk = received.get(idx)
            if chunk is None:
                return
            try:
                parts.append(base64.b64decode(chunk))
            except (ValueError, binascii.Error):
                print(f"[CAM] Invalid base64 chunk {idx} for {request_id}")
                CAM_SESSIONS.pop(request_id, None)
                return

        data = b"".join(parts)
        fmt = normalize_format(entry.get("format", "jpeg"))
        timestamp = entry.get("timestamp", int(time.time()))
        width = entry.get("width")
        height = entry.get("height")
        bmp_data = None
        if fmt in RAW_FORMATS and isinstance(width, int) and isinstance(height, int):
            if fmt == "gray":
                if len(data) == width * height:
                    bmp_data = bmp_from_gray(data, width, height)
                else:
                    print(f"[CAM] size mismatch for gray: {len(data)} vs {width}x{height}")
            elif fmt == "rgb565":
                if len(data) == width * height * 2:
                    bmp_data = bmp_from_rgb565(data, width, height)
                else:
                    print(f"[CAM] size mismatch for rgb565: {len(data)} vs {width}x{height}")

        if bmp_data is not None:
            data = bmp_data
            ext = "bmp"
        else:
            ext = "jpg" if fmt == "jpeg" else (fmt or "bin")

        ensure_captures_dir()
        path = os.path.join(CAPTURES_DIR, f"{timestamp}_{request_id}.{ext}")
        try:
            with open(path, "wb") as handle:
                handle.write(data)
            print(f"[CAM] saved {path} ({len(data)} bytes)")
            if fmt in RAW_FORMATS:
                print(f"[CAM] raw format '{fmt}' -> saved as {ext}")
        except OSError as exc:
            print(f"[CAM] failed to save capture: {exc}")

        CAM_SESSIONS.pop(request_id, None)

def apply_mode_filters(mode: str):
    if mode == "monitor":
        FILTERS.update({
            "telemetry": True,
            "status": True,
            "ack": False,
            "config": False,
            "command": False,
        })
    elif mode == "control":
        FILTERS.update({
            "telemetry": False,
            "status": False,
            "ack": True,
            "config": True,
            "command": True,
        })

def parse_int_arg(value: str, name: str, min_value: int | None = None,
                  max_value: int | None = None) -> int | None:
    try:
        parsed = int(value)
    except ValueError:
        print(f"Invalid {name}: must be an integer")
        return None
    if min_value is not None and parsed < min_value:
        print(f"Invalid {name}: must be >= {min_value}")
        return None
    if max_value is not None and parsed > max_value:
        print(f"Invalid {name}: must be <= {max_value}")
        return None
    return parsed

def on_connect(client: mqtt.Client, userdata, flags, rc, properties=None):
    ok = rc == 0 or (hasattr(rc, "is_failure") and not rc.is_failure())
    if ok:
        print("Connected OK")
        for topic, qos in TOPICS:
            client.subscribe(topic, qos=qos)
            print(f"Subscribed to {topic} (QoS {qos})")
    else:
        print(f"Bad connection, rc={rc}")

def on_disconnect(client: mqtt.Client, userdata, flags, rc=0, properties=None):
    print(f"Disconnected (rc={rc})")


def on_message(client: mqtt.Client, userdata: Dict[str, Any], msg: mqtt.MQTTMessage):
    topic = msg.topic
    payload = msg.payload.decode("utf-8", errors="replace")

    parsed = None
    try:
        parsed = json.loads(payload)
    except json.JSONDecodeError:
        parsed = None

    if topic.endswith("/ack") and parsed is not None:
        request_id = parsed.get("request_id")
        if not request_id:
            return
        with PENDING_LOCK:
            entry = PENDING.get(request_id)
            if entry:
                entry["response"] = parsed
                entry["event"].set()

    if parsed is not None:
        if topic.endswith("/telemetry/camera"):
            request_id = parsed.get("id")
            state = parsed.get("state")
            if request_id:
                with CAM_SESSIONS_LOCK:
                    entry = CAM_SESSIONS.setdefault(request_id, {
                        "chunks": None,
                        "received": {},
                        "format": "jpeg",
                        "timestamp": int(time.time()),
                        "done": False,
                        "width": None,
                        "height": None,
                    })
                    if state == "sending":
                        entry["chunks"] = parsed.get("chunks")
                        entry["format"] = parsed.get("format", "jpeg")
                        entry["width"] = parsed.get("width")
                        entry["height"] = parsed.get("height")
                    elif state == "done":
                        entry["done"] = True
                    elif state == "error":
                        CAM_SESSIONS.pop(request_id, None)
            if request_id:
                try_finalize_capture(request_id)
        elif topic.endswith("/telemetry/camera/chunk"):
            request_id = parsed.get("id")
            index = parsed.get("index")
            data = parsed.get("data")
            if request_id and data is not None and isinstance(index, (int, float)) and int(index) == index:
                with CAM_SESSIONS_LOCK:
                    entry = CAM_SESSIONS.setdefault(request_id, {
                        "chunks": None,
                        "received": {},
                        "format": "jpeg",
                        "timestamp": int(time.time()),
                        "done": False,
                        "width": None,
                        "height": None,
                    })
                    entry["received"][int(index)] = data
                try_finalize_capture(request_id)

    category = classify_topic(topic)
    if FILTERS.get(category, False):
        prefix = PREFIXES.get(category, "[MSG]")
        if parsed is not None:
            compact = json.dumps(parsed, separators=(",", ":"))
        else:
            compact = payload
        print(f"{prefix} {topic} {compact}")

def install_signal_handlers(client: mqtt.Client):
    def handler(sig, frame):
        print("Stopping...")
        client.disconnect()
        client.loop_stop()
        sys.exit(0)
    signal.signal(signal.SIGINT, handler)
    signal.signal(signal.SIGTERM, handler)

def send_command(client: mqtt.Client, payload: Dict[str, Any],
                 timeout: float = 5.0, retries: int = 1):
    request_id = str(uuid.uuid4())
    payload = dict(payload)
    payload["request_id"] = request_id
    topic = f"{MQTT_TOPIC_BASE}/command"
    data = json.dumps(payload)

    event = threading.Event()
    with PENDING_LOCK:
        PENDING[request_id] = {"event": event, "response": None}

    response = None
    for attempt in range(retries + 1):
        client.publish(topic, data, qos=1)
        if event.wait(timeout):
            with PENDING_LOCK:
                response = PENDING.get(request_id, {}).get("response")
            break
        if attempt < retries:
            print(f"Ack timeout for {request_id}, retrying...")
        else:
            print(f"Ack timeout for {request_id}")

    with PENDING_LOCK:
        PENDING.pop(request_id, None)

    if response:
        status = response.get("status")
        detail = response.get("detail", "")
        print(f"Ack received: status={status}, detail={detail}")
    return response

def send_config(client: mqtt.Client, payload: Dict[str, Any],
                timeout: float = 5.0, retries: int = 1):
    request_id = str(uuid.uuid4())
    payload = dict(payload)
    payload["request_id"] = request_id
    topic = f"{MQTT_TOPIC_BASE}/config"
    data = json.dumps(payload)

    event = threading.Event()
    with PENDING_LOCK:
        PENDING[request_id] = {"event": event, "response": None}

    response = None
    for attempt in range(retries + 1):
        client.publish(topic, data, qos=1)
        if event.wait(timeout):
            with PENDING_LOCK:
                response = PENDING.get(request_id, {}).get("response")
            break
        if attempt < retries:
            print(f"Ack timeout for {request_id}, retrying...")
        else:
            print(f"Ack timeout for {request_id}")

    with PENDING_LOCK:
        PENDING.pop(request_id, None)

    if response:
        status = response.get("status")
        detail = response.get("detail", "")
        print(f"Ack received: status={status}, detail={detail}")
    return response

def run_cli(client: mqtt.Client):
    print("Commands: pump on | pump off | refresh | buzzer beep <ms> | "
          "camera snapshot | config interval <s> | "
          "config thresholds <soil_min> <soil_max> <water_min> [water_max] | "
          "mode monitor | show | quit")
    while True:
        raw_cmd = input("> ").strip()
        if not raw_cmd:
            continue
        cmd = raw_cmd.lower()
        if cmd in ("quit", "exit", "q"):
            return None
        if cmd in ("mode monitor", "monitor"):
            return "monitor"
        if cmd == "show":
            show_filters()
            continue
        tokens = raw_cmd.split()
        tokens_lower = [token.lower() for token in tokens]
        if cmd in ("pump on", "pump off"):
            state = "on" if cmd.endswith("on") else "off"
            send_command(client, {"command": "pump", "state": state})
        elif tokens_lower[:2] == ["buzzer", "off"] and len(tokens_lower) == 2:
            send_command(client, {"command": "buzzer", "mode": "off"})
        elif tokens_lower[:2] == ["buzzer", "beep"]:
            if len(tokens_lower) != 3:
                print("Usage: buzzer beep <ms>")
                continue
            duration_ms = parse_int_arg(tokens[2], "duration_ms", min_value=1)
            if duration_ms is None:
                continue
            send_command(client,
                         {"command": "buzzer", "mode": "beep", "duration_ms": duration_ms})
        elif tokens_lower[:2] == ["camera", "snapshot"] and len(tokens_lower) == 2:
            send_command(client, {"command": "camera_snapshot"})
        elif cmd in ("refresh", "telemetry_refresh"):
            send_command(client, {"command": "telemetry_refresh"})
        elif tokens_lower and tokens_lower[0] == "config":
            subcmd = tokens_lower[1] if len(tokens_lower) > 1 else ""
            if subcmd == "interval" and len(tokens_lower) == 3:
                seconds = parse_int_arg(tokens[2], "telemetry_interval_s", min_value=1)
                if seconds is None:
                    continue
                send_config(client, {"telemetry_interval_s": seconds})
                continue
            if subcmd == "thresholds" and len(tokens_lower) in (5, 6):
                soil_min = parse_int_arg(tokens[2], "soil_min_threshold", min_value=0, max_value=100)
                soil_max = parse_int_arg(tokens[3], "soil_max_threshold", min_value=0, max_value=100)
                water_min = parse_int_arg(tokens[4], "water_min_threshold", min_value=0, max_value=100)
                water_max = None
                if len(tokens_lower) == 6:
                    water_max = parse_int_arg(tokens[5], "water_max_threshold", min_value=0, max_value=100)
                if None in (soil_min, soil_max, water_min) or (len(tokens_lower) == 6 and water_max is None):
                    continue
                if soil_max <= soil_min:
                    print("Invalid thresholds: soil_max_threshold must be > soil_min_threshold")
                    continue
                if water_max is None:
                    if water_min >= 100:
                        print("Invalid thresholds: water_min_threshold must be < 100 when water_max is omitted")
                        continue
                    water_max = min(water_min + DEFAULT_WATER_MAX_DELTA, 100)
                    print(f"Using water_max_threshold={water_max}")
                if water_max <= water_min:
                    print("Invalid thresholds: water_max_threshold must be > water_min_threshold")
                    continue
                send_config(client, {
                    "soil_min_threshold": soil_min,
                    "soil_max_threshold": soil_max,
                    "water_min_threshold": water_min,
                    "water_max_threshold": water_max,
                })
                continue
            if subcmd == "offsets" and len(tokens_lower) == 4:
                temp = parse_int_arg(tokens[2], "temp_offset", min_value=-50, max_value=50)
                humidity = parse_int_arg(tokens[3], "humidity_offset", min_value=-50, max_value=50)
                if temp is None or humidity is None:
                    continue
                send_config(client, {"temp_offset": temp, "humidity_offset": humidity})
                continue
            if subcmd == "light" and len(tokens_lower) == 3:
                light = parse_int_arg(tokens[2], "light_threshold", min_value=0, max_value=200000)
                if light is None:
                    continue
                send_config(client, {"light_threshold": light})
                continue
            if subcmd == "pump_max" and len(tokens_lower) == 3:
                pump_max = parse_int_arg(tokens[2], "pump_max_seconds", min_value=1, max_value=86400)
                if pump_max is None:
                    continue
                send_config(client, {"pump_max_seconds": pump_max})
                continue
            if subcmd == "button_mode" and len(tokens_lower) == 3:
                mode_value = tokens_lower[2]
                if mode_value not in ("manual", "toggle_pump"):
                    print("Invalid button_mode: use manual or toggle_pump")
                    continue
                send_config(client, {"button_mode": mode_value})
                continue
            if " " not in raw_cmd:
                print("Usage: config {\"key\": \"value\"}")
                continue
            payload_str = raw_cmd.split(" ", 1)[1].strip()
            if not payload_str:
                print("Usage: config {\"key\": \"value\"}")
                continue
            try:
                payload = json.loads(payload_str)
            except json.JSONDecodeError as exc:
                print(f"Invalid JSON: {exc}")
                continue
            if not isinstance(payload, dict):
                print("Config payload must be a JSON object")
                continue
            send_config(client, payload)
        else:
            print("Unknown command")

def run_monitor():
    print("Monitor-only mode: listening for MQTT messages (Ctrl+C to exit)")
    while True:
        cmd = input("monitor> ").strip().lower()
        if cmd in ("quit", "exit", "q"):
            return None
        if cmd in ("mode control", "control"):
            return "control"
        if cmd == "show":
            show_filters()
            continue
        print("Commands: mode control | show | quit")

def main():
    mode = ""
    while mode not in ("monitor", "control", "m", "c"):
        mode = input("Select mode (monitor/control): ").strip().lower()
        if mode not in ("monitor", "control", "m", "c"):
            print("Please type 'monitor' or 'control'.")
    mode = "monitor" if mode in ("monitor", "m") else "control"
    apply_mode_filters(mode)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    if MQTT_USER and MQTT_PASS:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.on_connect = on_connect
    client.on_message = on_message
    client.on_disconnect = on_disconnect

    install_signal_handlers(client)
    client.connect(BROKER_HOST, BROKER_PORT, keepalive=60)
    client.loop_start()

    try:
        while mode:
            apply_mode_filters(mode)
            if mode == "monitor":
                mode = run_monitor()
            else:
                mode = run_cli(client)
    finally:
        client.disconnect()
        client.loop_stop()

if __name__ == "__main__":
    main()
