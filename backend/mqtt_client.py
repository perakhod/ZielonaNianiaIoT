from __future__ import annotations

import json
import uuid
import threading
from typing import Any, Callable, Dict

import paho.mqtt.client as mqtt

from config import Settings


MessageHandler = Callable[[str, str], None]


def _topics_for_device(device_id: str) -> list[tuple[str, int]]:
    base = f"devices/{device_id}"
    return [
        (f"{base}/telemetry/#", 1),
        (f"{base}/telemetry/camera/chunk", 1),
        (f"{base}/command", 1),
        (f"{base}/config", 1),
        (f"{base}/ack", 1),
    ]


def build_topics(device_token: str | None = None) -> list[tuple[str, int]]:
    # Subscribe to all device topics so telemetry works for any paired MAC/token.
    base = "devices/+" if not device_token or device_token == "*" else f"devices/{device_token}"
    return [
        (f"{base}/telemetry/#", 1),
        (f"{base}/telemetry/camera/chunk", 1),
        (f"{base}/command", 1),
        (f"{base}/config", 1),
        (f"{base}/ack", 1),
    ]


def start_mqtt(settings: Settings, on_message: MessageHandler,
               device_ids: list[str] | None = None) -> mqtt.Client:
    topics = build_topics(settings.device_token)

    def handle_connect(client: mqtt.Client, userdata: Any, flags: dict[str, Any], rc: int) -> None:
        print(f"[MQTT] Connected, rc={rc}")
        for topic, qos in topics:
            client.subscribe(topic, qos)
        if settings.device_token == "*" and device_ids:
            for device_id in device_ids:
                for topic, qos in _topics_for_device(device_id):
                    client.subscribe(topic, qos)

    def handle_message(client: mqtt.Client, userdata: Any, msg: mqtt.MQTTMessage) -> None:
        payload = msg.payload.decode("utf-8", errors="replace")
        on_message(msg.topic, payload)

    def handle_disconnect(client: mqtt.Client, userdata: Any, rc: int) -> None:
        print(f"[MQTT] Disconnected, rc={rc}")

    client = mqtt.Client()
    if settings.mqtt_user:
        client.username_pw_set(settings.mqtt_user, settings.mqtt_pass)
    client.on_connect = handle_connect
    client.on_message = handle_message
    client.on_disconnect = handle_disconnect
    client.connect(settings.mqtt_host, settings.mqtt_port, 60)

    thread = threading.Thread(target=client.loop_forever, daemon=True)
    thread.start()
    return client


def subscribe_device_topics(client: mqtt.Client, device_id: str) -> None:
    if not device_id:
        return
    for topic, qos in _topics_for_device(device_id):
        client.subscribe(topic, qos)


def publish_command(client: mqtt.Client, device_id: str, payload: Dict[str, Any]) -> None:
    topic = f"devices/{device_id}/command"
    data = json.dumps(payload)
    client.publish(topic, data, qos=1)


def publish_config(client: mqtt.Client, device_id: str, payload: Dict[str, Any]) -> None:
    topic = f"devices/{device_id}/config"
    data = dict(payload)
    if "request_id" not in data:
        data["request_id"] = uuid.uuid4().hex
    client.publish(topic, json.dumps(data), qos=1)
