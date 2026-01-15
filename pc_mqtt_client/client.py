import json
import signal
import sys
import threading
import time
import uuid
from typing import Any, Dict

import paho.mqtt.client as mqtt

# parametry połączenia z brokerem do ustawienia
BROKER_HOST = "10.49.161.171"
BROKER_PORT = 1883
MQTT_USER = None 
MQTT_PASS = None

TOPICS = [
    ("users/+/devices/+/telemetry/#", 1),
    ("users/+/devices/+/command", 1),
    ("users/+/devices/+/status/#", 1),
    ("users/+/devices/+/config", 1),
    ("users/+/devices/+/ack", 1),
]

PENDING = {}
PENDING_LOCK = threading.Lock()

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

def send_command(client: mqtt.Client, device_user: str, device_id: str,
                 payload: Dict[str, Any], timeout: float = 5.0, retries: int = 1):
    request_id = str(uuid.uuid4())
    payload = dict(payload)
    payload["request_id"] = request_id
    topic = f"users/{device_user}/devices/{device_id}/command"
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

def send_config(client: mqtt.Client, device_user: str, device_id: str,
                payload: Dict[str, Any], timeout: float = 5.0, retries: int = 1):
    request_id = str(uuid.uuid4())
    payload = dict(payload)
    payload["request_id"] = request_id
    topic = f"users/{device_user}/devices/{device_id}/config"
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
    device_user = input("Device user: ").strip()
    while not device_user:
        device_user = input("Device user: ").strip()
    device_id = input("Device id: ").strip()
    while not device_id:
        device_id = input("Device id: ").strip()

    print("Commands: pump on | pump off | refresh | buzzer beep <ms> | buzzer off | "
          "camera snapshot | config interval <s> | config thresholds <soil> <water> | "
          "config offsets <temp> <humidity> | config light <value> | "
          "config pump_max <seconds> | config button_mode <manual|toggle_pump> | "
          "config <json> | mode monitor | show | quit")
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
            send_command(client, device_user, device_id,
                         {"command": "pump", "state": state})
        elif tokens_lower[:2] == ["buzzer", "off"] and len(tokens_lower) == 2:
            send_command(client, device_user, device_id,
                         {"command": "buzzer", "mode": "off"})
        elif tokens_lower[:2] == ["buzzer", "beep"]:
            if len(tokens_lower) != 3:
                print("Usage: buzzer beep <ms>")
                continue
            duration_ms = parse_int_arg(tokens[2], "duration_ms", min_value=1)
            if duration_ms is None:
                continue
            send_command(client, device_user, device_id,
                         {"command": "buzzer", "mode": "beep", "duration_ms": duration_ms})
        elif tokens_lower[:2] == ["camera", "snapshot"] and len(tokens_lower) == 2:
            send_command(client, device_user, device_id,
                         {"command": "camera_snapshot"})
        elif cmd in ("refresh", "telemetry_refresh"):
            send_command(client, device_user, device_id,
                         {"command": "telemetry_refresh"})
        elif tokens_lower and tokens_lower[0] == "config":
            subcmd = tokens_lower[1] if len(tokens_lower) > 1 else ""
            if subcmd == "interval" and len(tokens_lower) == 3:
                seconds = parse_int_arg(tokens[2], "telemetry_interval_s", min_value=1)
                if seconds is None:
                    continue
                send_config(client, device_user, device_id,
                            {"telemetry_interval_s": seconds})
                continue
            if subcmd == "thresholds" and len(tokens_lower) == 4:
                soil = parse_int_arg(tokens[2], "soil_threshold", min_value=0, max_value=100)
                water = parse_int_arg(tokens[3], "water_min", min_value=0, max_value=100)
                if soil is None or water is None:
                    continue
                send_config(client, device_user, device_id,
                            {"soil_threshold": soil, "water_min": water})
                continue
            if subcmd == "offsets" and len(tokens_lower) == 4:
                temp = parse_int_arg(tokens[2], "temp_offset", min_value=-50, max_value=50)
                humidity = parse_int_arg(tokens[3], "humidity_offset", min_value=-50, max_value=50)
                if temp is None or humidity is None:
                    continue
                send_config(client, device_user, device_id,
                            {"temp_offset": temp, "humidity_offset": humidity})
                continue
            if subcmd == "light" and len(tokens_lower) == 3:
                light = parse_int_arg(tokens[2], "light_threshold", min_value=0, max_value=200000)
                if light is None:
                    continue
                send_config(client, device_user, device_id,
                            {"light_threshold": light})
                continue
            if subcmd == "pump_max" and len(tokens_lower) == 3:
                pump_max = parse_int_arg(tokens[2], "pump_max_seconds", min_value=1, max_value=86400)
                if pump_max is None:
                    continue
                send_config(client, device_user, device_id,
                            {"pump_max_seconds": pump_max})
                continue
            if subcmd == "button_mode" and len(tokens_lower) == 3:
                mode_value = tokens_lower[2]
                if mode_value not in ("manual", "toggle_pump"):
                    print("Invalid button_mode: use manual or toggle_pump")
                    continue
                send_config(client, device_user, device_id,
                            {"button_mode": mode_value})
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
            send_config(client, device_user, device_id, payload)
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
        mode = ""
        while mode not in ("monitor", "control", "m", "c"):
            mode = input("Select mode (monitor/control): ").strip().lower()
            if mode not in ("monitor", "control", "m", "c"):
                print("Please type 'monitor' or 'control'.")
        mode = "monitor" if mode in ("monitor", "m") else "control"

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
