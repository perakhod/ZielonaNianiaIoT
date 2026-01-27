import threading
from typing import Any, Dict

from flask import Flask, jsonify, request

from camera_handler import handle_camera_chunk, handle_camera_meta
from config import get_settings
from firebase_client import FirebaseClient
from models import build_message
from mqtt_client import publish_command, start_mqtt
from socketio_server import create_socketio

settings = get_settings()

app = Flask(__name__)

firebase_client = FirebaseClient(settings)
mqtt_client_ref: Any = None

device_state: Dict[str, Dict[str, Any]] = {}
device_state_lock = threading.Lock()


def _update_device_state(device_id: str, message: Dict[str, Any]) -> None:
    if not device_id:
        return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_seen"] = message.get("ts")
        entry["last_category"] = message.get("category")


def _command_sender(device_id: str, payload: Dict[str, Any]) -> bool:
    if not mqtt_client_ref:
        return False
    try:
        publish_command(mqtt_client_ref, device_id, payload)
        return True
    except Exception:
        return False


socketio = create_socketio(app, settings.socketio_cors_origins, _command_sender)


def handle_mqtt_message(topic: str, payload: str) -> None:
    message = build_message(topic, payload)
    device_id = message.get("device_id")
    _update_device_state(device_id, message)

    socketio.emit("mqtt_message", message)
    if device_id:
        socketio.emit("device_message", message, room=device_id)

    firebase_client.push_message(message)

    parsed = message.get("parsed")
    category = message.get("category")
    capture = None
    if isinstance(parsed, dict) and category == "camera_meta":
        capture = handle_camera_meta(parsed, settings.captures_dir)
    elif isinstance(parsed, dict) and category == "camera_chunk":
        capture = handle_camera_chunk(parsed, settings.captures_dir)

    if capture:
        capture["device_id"] = device_id
        if device_id:
            socketio.emit("camera_capture", capture, room=device_id)
        else:
            socketio.emit("camera_capture", capture)
        firebase_client.push_capture(capture)


@app.route("/healthz", methods=["GET"])
def healthz():
    return jsonify({"status": "ok"})


@app.route("/devices", methods=["GET"])
def list_devices():
    with device_state_lock:
        items = [
            {"device_id": device_id, **state}
            for device_id, state in device_state.items()
        ]
    return jsonify({"devices": items})


@app.route("/devices/<device_id>/command", methods=["POST"])
def http_send_command(device_id: str):
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"ok": False, "error": "invalid_payload"}), 400
    ok = _command_sender(device_id, payload)
    return jsonify({"ok": ok, "device_id": device_id})


if __name__ == "__main__":
    mqtt_client_ref = start_mqtt(settings, handle_mqtt_message)
    socketio.run(app, host=settings.server_host, port=settings.server_port, debug=settings.debug)
