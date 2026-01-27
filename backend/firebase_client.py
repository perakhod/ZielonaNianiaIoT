from __future__ import annotations

import os
from typing import Any, Dict

import firebase_admin
from firebase_admin import credentials, db

from config import Settings


class FirebaseClient:
    def __init__(self, settings: Settings) -> None:
        self._settings = settings
        self._ready = False
        self._init_app()

    @property
    def ready(self) -> bool:
        return self._ready

    def _init_app(self) -> None:
        if firebase_admin._apps:
            self._ready = True
            return
        if not os.path.exists(self._settings.firebase_credentials):
            return
        cred = credentials.Certificate(self._settings.firebase_credentials)
        options: Dict[str, Any] = {}
        if self._settings.firebase_db_url:
            options["databaseURL"] = self._settings.firebase_db_url
        if options:
            firebase_admin.initialize_app(cred, options)
        else:
            firebase_admin.initialize_app(cred)
        self._ready = True

    def _ref(self, path: str):
        return db.reference(path)

    def _bucket_for_category(self, category: str) -> str:
        if category in {"camera_meta", "camera_chunk"}:
            return "camera"
        if category == "telemetry":
            return "telemetry"
        if category == "ack":
            return "ack"
        if category == "status":
            return "status"
        if category == "config":
            return "config"
        if category == "command":
            return "command"
        return "misc"

    def push_message(self, message: Dict[str, Any]) -> None:
        if not self._ready or not self._settings.firebase_db_url:
            return
        device_id = message.get("device_id") or "unknown"
        category = message.get("category") or "unknown"
        bucket = self._bucket_for_category(category)
        try:
            self._ref(f"devices/{device_id}/{bucket}").push(message)
        except Exception:
            return

    def push_capture(self, capture: Dict[str, Any]) -> None:
        if not self._ready or not self._settings.firebase_db_url:
            return
        device_id = capture.get("device_id") or "unknown"
        try:
            self._ref(f"devices/{device_id}/camera_captures").push(capture)
        except Exception:
            return
