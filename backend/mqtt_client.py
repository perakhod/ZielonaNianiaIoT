from __future__ import annotations

import json
import threading
from typing import Any, Callable, Dict

import paho.mqtt.client as mqtt

from config import Settings


MessageHandler = Callable[[str, str], None]


def build_topics(device_token: str) -> list[tuple[str, int]]:
    base = f"devices/{device_token}"
    return [
        (f"{base}/telemetry/#", 1),
        (f"{base}/telemetry/camera/chunk", 1),
        (f"{base}/command", 1),
        (f"{base}/config", 1),
        (f"{base}/ack", 1),
    ]


def start_mqtt(settings: Settings, on_message: MessageHandler) -> mqtt.Client:
    topics = build_topics(settings.device_token)

    def handle_connect(client: mqtt.Client, userdata: Any, flags: dict[str, Any], rc: int) -> None:
        for topic, qos in topics:
            client.subscribe(topic, qos)

    def handle_message(client: mqtt.Client, userdata: Any, msg: mqtt.MQTTMessage) -> None:
        payload = msg.payload.decode("utf-8", errors="replace")
        on_message(msg.topic, payload)

    client = mqtt.Client()
    if settings.mqtt_user:
        client.username_pw_set(settings.mqtt_user, settings.mqtt_pass)
    client.on_connect = handle_connect
    client.on_message = handle_message
    client.connect(settings.mqtt_host, settings.mqtt_port, 60)

    thread = threading.Thread(target=client.loop_forever, daemon=True)
    thread.start()
    return client


def publish_command(client: mqtt.Client, device_id: str, payload: Dict[str, Any]) -> None:
    topic = f"devices/{device_id}/command"
    data = json.dumps(payload)
    client.publish(topic, data, qos=1)
