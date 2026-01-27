from __future__ import annotations

import os
import re
import threading
import time
from typing import Any, Dict, Optional

import firebase_admin
from firebase_admin import credentials, firestore, storage

from config import Settings


class FirebaseClient:
    def __init__(self, settings: Settings) -> None:
        self._settings = settings
        self._ready = False
        self._db: Optional[firestore.Client] = None
        self._bucket: Optional[Any] = None
        self._buffer: list[Dict[str, Any]] = []
        self._buffer_lock = threading.Lock()
        self._init_app()

    @property
    def ready(self) -> bool:
        return self._ready

    def _init_app(self) -> None:
        if firebase_admin._apps:
            self._db = firestore.client()
            if self._settings.firebase_storage_bucket:
                self._bucket = storage.bucket()
            self._ready = True
            return
        if not os.path.exists(self._settings.firebase_credentials):
            return
        cred = credentials.Certificate(self._settings.firebase_credentials)
        options: Dict[str, Any] = {}
        if self._settings.firebase_storage_bucket:
            options["storageBucket"] = self._settings.firebase_storage_bucket
        if options:
            firebase_admin.initialize_app(cred, options)
        else:
            firebase_admin.initialize_app(cred)
        self._db = firestore.client()
        if self._settings.firebase_storage_bucket:
            self._bucket = storage.bucket()
        self._ready = True

    def _normalize_mac(self, mac: Optional[str]) -> Optional[str]:
        if not mac:
            return None
        normalized = re.sub(r"[^0-9a-fA-F]", "", mac).upper()
        if len(normalized) != 12:
            return None
        try:
            int(normalized, 16)
        except ValueError:
            return None
        return normalized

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

    def buffer_message(self, message: Dict[str, Any]) -> None:
        if not self._ready or not self._db:
            return
        with self._buffer_lock:
            self._buffer.append(message)

    def flush_messages(self) -> int:
        if not self._ready or not self._db:
            return 0
        with self._buffer_lock:
            if not self._buffer:
                return 0
            messages = list(self._buffer)
            self._buffer.clear()

        batch = self._db.batch()
        for message in messages:
            device_id = message.get("device_id") or "unknown"
            category = message.get("category") or "unknown"
            bucket = self._bucket_for_category(category)
            doc_ref = (
                self._db.collection("devices")
                .document(device_id)
                .collection(bucket)
                .document()
            )
            batch.set(doc_ref, message)
        try:
            batch.commit()
            return len(messages)
        except Exception:
            return 0

    def push_capture(self, capture: Dict[str, Any]) -> None:
        if not self._ready or not self._db:
            return
        device_id = capture.get("device_id") or "unknown"
        try:
            (
                self._db.collection("devices")
                .document(device_id)
                .collection("camera_captures")
                .add(capture)
            )
        except Exception:
            return

    def upload_file(
        self,
        file_stream,
        filename: str,
        content_type: Optional[str],
        device_id: Optional[str],
        owner_id: Optional[str],
    ) -> Optional[Dict[str, Any]]:
        if not self._ready or not self._bucket or not self._db:
            return None
        timestamp = int(time.time())
        safe_name = filename or "upload.bin"
        path = f"uploads/{timestamp}_{safe_name}"
        if device_id:
            path = f"uploads/{device_id}/{timestamp}_{safe_name}"
        blob = self._bucket.blob(path)
        try:
            blob.upload_from_file(file_stream, content_type=content_type)
            blob.make_public()
        except Exception:
            return None
        url = blob.public_url
        payload = {
            "url": url,
            "path": path,
            "content_type": content_type,
            "device_id": device_id,
            "owner_id": owner_id,
            "uploaded_at": firestore.SERVER_TIMESTAMP,
        }
        try:
            self._db.collection("uploads").add(payload)
        except Exception:
            return None
        payload["url"] = url
        return payload

    def claim_device(self, device_id: str, mac: str, owner_id: str) -> Dict[str, Any]:
        if not self._ready or not self._db:
            return {"ok": False, "error": "firebase_not_ready"}
        normalized = self._normalize_mac(mac)
        if not normalized:
            return {"ok": False, "error": "invalid_mac"}
        doc_ref = self._db.collection("devices").document(device_id)
        snapshot = doc_ref.get()
        if not snapshot.exists:
            return {"ok": False, "error": "device_not_found"}
        data = snapshot.to_dict() or {}
        stored = self._normalize_mac(data.get("mac"))
        if not stored:
            return {"ok": False, "error": "mac_missing"}
        if stored != normalized:
            return {"ok": False, "error": "mac_mismatch"}
        try:
            doc_ref.set(
                {"owner_id": owner_id, "claimed_at": firestore.SERVER_TIMESTAMP},
                merge=True,
            )
        except Exception:
            return {"ok": False, "error": "write_failed"}
        return {"ok": True, "device_id": device_id, "owner_id": owner_id}

    def list_devices_for_owner(self, owner_id: str) -> list[Dict[str, Any]]:
        if not self._ready or not self._db or not owner_id:
            return []
        devices: list[Dict[str, Any]] = []
        try:
            docs = (
                self._db.collection("devices")
                .where("owner_id", "==", owner_id)
                .stream()
            )
        except Exception:
            return []
        for doc in docs:
            data = doc.to_dict() or {}
            devices.append(
                {
                    "id": doc.id,
                    "name": data.get("name") or doc.id,
                    "config": data.get("config") or {},
                }
            )
        return devices
