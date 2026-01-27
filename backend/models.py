from __future__ import annotations

import json
import time
from typing import Any, Dict, Optional


def parse_payload(payload: str) -> Optional[Dict[str, Any]]:
    try:
        return json.loads(payload)
    except json.JSONDecodeError:
        return None


def classify_topic(topic: str) -> str:
    if topic.endswith("/telemetry/camera/chunk"):
        return "camera_chunk"
    if topic.endswith("/telemetry/camera"):
        return "camera_meta"
    if topic.endswith("/ack"):
        return "ack"
    if "/telemetry/" in topic:
        return "telemetry"
    if "/status/" in topic:
        return "status"
    if topic.endswith("/command"):
        return "command"
    if topic.endswith("/config"):
        return "config"
    return "unknown"


def extract_device_id(topic: str) -> Optional[str]:
    parts = topic.split("/")
    if len(parts) >= 2 and parts[0] == "devices":
        return parts[1]
    return None


def build_message(topic: str, payload: str) -> Dict[str, Any]:
    parsed = parse_payload(payload)
    return {
        "topic": topic,
        "payload": payload,
        "parsed": parsed,
        "category": classify_topic(topic),
        "device_id": extract_device_id(topic),
        "ts": time.time(),
    }
