from __future__ import annotations

from typing import Any, Callable, Dict

from flask import Flask
from flask_login import current_user
from flask_socketio import SocketIO, emit, join_room


def _parse_cors_origins(value: str) -> str | list[str]:
    normalized = value.strip()
    if normalized == "*":
        return "*"
    parts = [part.strip() for part in normalized.split(",") if part.strip()]
    return parts or "*"


CommandSender = Callable[[str, Dict[str, Any]], bool]


def create_socketio(app: Flask, cors_origins: str, command_sender: CommandSender) -> SocketIO:
    origins = _parse_cors_origins(cors_origins)
    socketio = SocketIO(app, cors_allowed_origins=origins, async_mode="threading")
    register_socketio_events(socketio, command_sender)
    return socketio


def register_socketio_events(socketio: SocketIO, command_sender: CommandSender) -> None:
    @socketio.on("connect")
    def socket_connected():
        if current_user.is_authenticated:
            join_room(current_user.id)
            emit("server_ready", {"status": "ok", "user_id": current_user.id})
        else:
            emit("server_ready", {"status": "ok"})

    @socketio.on("subscribe_device")
    def subscribe_device(data: Dict[str, Any]):
        device_id = None
        if isinstance(data, dict):
            device_id = data.get("device_id")
        if device_id:
            join_room(device_id)
            emit("subscribed", {"device_id": device_id})
        else:
            emit("error", {"error": "device_id_missing"})

    @socketio.on("send_command")
    def send_command(data: Dict[str, Any]):
        if not isinstance(data, dict):
            emit("command_result", {"ok": False, "error": "invalid_payload"})
            return
        device_id = data.get("device_id")
        payload = data.get("payload") if "payload" in data else data
        if not isinstance(payload, dict):
            emit("command_result", {"ok": False, "error": "payload_not_object"})
            return
        if not device_id:
            emit("command_result", {"ok": False, "error": "device_id_missing"})
            return
        ok = command_sender(device_id, payload)
        emit("command_result", {"ok": ok, "device_id": device_id})
