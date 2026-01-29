from __future__ import annotations

import json
import os
import re
import threading
import time
import requests  # Do REST API
from typing import Any, Dict, Optional

import firebase_admin
from firebase_admin import credentials, firestore, storage, auth

from config import Settings


class FirebaseClient:
    def __init__(self, settings: Settings) -> None:
        self._settings = settings
        self._ready = False
        self._db: Optional[firestore.Client] = None
        self._bucket: Optional[Any] = None

        self._buffer: list[Dict[str, Any]] = []
        self._buffer_lock = threading.Lock()

        self._owner_cache_path = os.path.join(os.path.dirname(__file__), "owner_cache.json")
        self._owner_cache: Dict[str, str] = {}
        self._owner_cache_lock = threading.Lock()

        self._init_app()
        self._load_owner_cache()

    @property
    def ready(self) -> bool:
        return self._ready

    def _init_app(self) -> None:
        # Jeśli app już zainicjalizowany (np. reloader / testy)
        if firebase_admin._apps:
            self._db = firestore.client(database_id="data")
            if self._settings.firebase_storage_bucket:
                self._bucket = storage.bucket()
            self._ready = True
            return

        if not os.path.exists(self._settings.firebase_credentials):
            print(f"[Firebase] Brak pliku klucza: {self._settings.firebase_credentials}")
            return

        cred = credentials.Certificate(self._settings.firebase_credentials)
        options: Dict[str, Any] = {}
        if self._settings.firebase_storage_bucket:
            options["storageBucket"] = self._settings.firebase_storage_bucket

        if options:
            firebase_admin.initialize_app(cred, options)
        else:
            firebase_admin.initialize_app(cred)

        self._db = firestore.client(database_id="data")
        if self._settings.firebase_storage_bucket:
            self._bucket = storage.bucket()
        self._ready = True

    # ---------------------------
    # AUTH (Firebase Auth)
    # ---------------------------

    def create_user(self, email: str, password: str) -> Dict[str, Any]:
        """Tworzy użytkownika w Firebase Auth używając Admin SDK."""
        try:
            user = auth.create_user(email=email, password=password)
            return {"ok": True, "uid": user.uid, "email": user.email}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def sign_in_with_email_and_password(self, email: str, password: str) -> Dict[str, Any]:
        """
        Loguje użytkownika używając Firebase Auth REST API.
        Admin SDK nie posiada funkcji weryfikacji hasła (to robi klient),
        więc symulujemy klienta przez REST API.
        """
        api_key = self._settings.firebase_web_api_key
        request_url = f"https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key={api_key}"

        payload = {"email": email, "password": password, "returnSecureToken": True}
        try:
            r = requests.post(request_url, json=payload, timeout=10)
            data = r.json()

            if "error" in data:
                error_msg = data["error"].get("message", "Unknown error")
                return {"ok": False, "error": error_msg}

            return {
                "ok": True,
                "uid": data["localId"],
                "email": data["email"],
                "idToken": data.get("idToken"),
            }
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def get_user_by_id(self, uid: str) -> Optional[Dict[str, Any]]:
        """Pobiera dane użytkownika po UID (dla Flask-Login)."""
        try:
            user = auth.get_user(uid)
            return {"uid": user.uid, "email": user.email}
        except Exception:
            return None

    # ---------------------------
    # Helpers: MAC / owner cache
    # ---------------------------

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

    def _format_mac_colon(self, mac12: str) -> str:
        return ":".join(mac12[i:i + 2] for i in range(0, 12, 2))

    def _find_device_by_mac(self, mac: str) -> Optional[firestore.DocumentSnapshot]:
        if not self._ready or not self._db:
            return None
        normalized = self._normalize_mac(mac)
        if not normalized:
            return None
        colon = self._format_mac_colon(normalized)
        colon_lower = colon.lower()
        raw = mac.strip()
        candidates = [
            ("mac_norm", normalized),
            ("mac", normalized),
            ("mac", colon),
            ("mac", colon_lower),
            ("mac", raw),
        ]
        for field, value in candidates:
            if not value:
                continue
            try:
                docs = (
                    self._db.collection("devices")
                    .where(field, "==", value)
                    .limit(1)
                    .stream()
                )
                for doc in docs:
                    return doc
            except Exception:
                continue
        return None

    def _load_owner_cache(self) -> None:
        if not os.path.exists(self._owner_cache_path):
            return
        try:
            with open(self._owner_cache_path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
            if isinstance(data, dict):
                self._owner_cache = {str(k): str(v) for k, v in data.items() if k and v}
        except Exception:
            return

    def _persist_owner_cache(self) -> None:
        tmp_path = f"{self._owner_cache_path}.tmp"
        try:
            with open(tmp_path, "w", encoding="utf-8") as handle:
                json.dump(self._owner_cache, handle)
            os.replace(tmp_path, self._owner_cache_path)
        except Exception:
            return

    def _set_cached_owner(self, device_id: str, owner_id: str) -> None:
        if not device_id or not owner_id:
            return
        with self._owner_cache_lock:
            self._owner_cache[device_id] = owner_id
            self._persist_owner_cache()

    def _set_cached_owner_multi(self, owner_id: str, *device_ids: str) -> None:
        if not owner_id:
            return
        updates = {device_id: owner_id for device_id in device_ids if device_id}
        if not updates:
            return
        with self._owner_cache_lock:
            self._owner_cache.update(updates)
            self._persist_owner_cache()

    def _get_cached_owner(self, device_id: str) -> Optional[str]:
        if not device_id:
            return None
        with self._owner_cache_lock:
            return self._owner_cache.get(device_id)

    def _clear_cached_owner(self, device_id: str) -> None:
        if not device_id:
            return
        with self._owner_cache_lock:
            if device_id in self._owner_cache:
                self._owner_cache.pop(device_id, None)
                self._persist_owner_cache()

    def get_owner_id(self, device_id: str) -> Optional[str]:
        return self.resolve_owner_id(device_id)

    def resolve_owner_id(self, identifier: str) -> Optional[str]:
        if not identifier:
            return None

        cached = self._get_cached_owner(identifier)
        if cached:
            return cached

        normalized = self._normalize_mac(identifier)
        if normalized and normalized != identifier:
            cached_norm = self._get_cached_owner(normalized)
            if cached_norm:
                self._set_cached_owner_multi(cached_norm, identifier, normalized)
                return cached_norm

        if not self._ready or not self._db:
            return None

        try:
            snap = self._db.collection("devices").document(identifier).get()
            if snap.exists:
                data = snap.to_dict() or {}
                owner = data.get("owner_id")
                if owner:
                    self._set_cached_owner_multi(owner, identifier, normalized or "")
                    return owner
                self._clear_cached_owner(identifier)
        except Exception:
            return None

        if normalized and normalized != identifier:
            try:
                snap = self._db.collection("devices").document(normalized).get()
                if snap.exists:
                    data = snap.to_dict() or {}
                    owner = data.get("owner_id")
                    if owner:
                        self._set_cached_owner_multi(owner, identifier, normalized)
                        return owner
                    self._clear_cached_owner(normalized)
            except Exception:
                return None

        try:
            doc = self._find_device_by_mac(identifier)
            if doc and doc.exists:
                data = doc.to_dict() or {}
                owner = data.get("owner_id")
                if owner:
                    self._set_cached_owner_multi(owner, identifier, normalized or "", doc.id)
                    return owner
        except Exception:
            return None

        return None

    # ---------------------------
    # Messages buffering / saving
    # ---------------------------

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

        # Pobierz ownerów dla device_ids, żeby nie pytać per message
        device_ids = {msg.get("device_id") for msg in messages if msg.get("device_id")}
        owner_map: Dict[str, Optional[str]] = {}

        if device_ids:
            try:
                refs = [self._db.collection("devices").document(did) for did in device_ids]
                for snap in self._db.get_all(refs):
                    if snap.exists:
                        data = snap.to_dict() or {}
                        owner = data.get("owner_id")
                        if owner:
                            owner_map[snap.id] = owner
                            self._set_cached_owner(snap.id, owner)
            except Exception:
                owner_map = {}

        batch = self._db.batch()
        written = 0

        for message in messages:
            device_id = message.get("device_id") or "unknown"
            owner_id = message.get("owner_id")
            if owner_id is None and "owner_id" in message:
                continue
            if not owner_id:
                owner_id = owner_map.get(device_id) or self._get_cached_owner(device_id)
            if not owner_id and device_id and device_id != "unknown":
                owner_id = self.resolve_owner_id(device_id)
            if not owner_id:
                continue

            category = message.get("category") or "unknown"
            bucket = self._bucket_for_category(category)

            # Historia urządzenia per user
            doc_ref = (
                self._db.collection("users")
                .document(owner_id)
                .collection("devices")
                .document(device_id)
                .collection(bucket)
                .document()
            )
            batch.set(doc_ref, message)
            written += 1

            # last_seen w devices (opcjonalnie)
            if category == "telemetry":
                device_ref = self._db.collection("devices").document(device_id)
                batch.set(device_ref, {"last_seen": firestore.SERVER_TIMESTAMP}, merge=True)

        try:
            batch.commit()
            return written
        except Exception as e:
            print(f"[Firebase] Błąd zapisu batcha: {e}")
            return 0

    # ---------------------------
    # Uploads
    # ---------------------------

    def upload_file(
        self,
        file_stream,
        filename: str,
        content_type: Optional[str],
        device_id: Optional[str],
        owner_id: Optional[str],
        log_to_db: bool = True,
    ) -> Optional[Dict[str, Any]]:
        if not self._ready or not self._bucket:
            return None

        timestamp = int(time.time())
        safe_name = filename or "upload.bin"
        path = f"uploads/{owner_id or 'anon'}/{device_id or 'unknown'}/{timestamp}_{safe_name}"

        blob = self._bucket.blob(path)
        try:
            blob.upload_from_file(file_stream, content_type=content_type)
            blob.make_public()
        except Exception as e:
            print(f"[Upload] Błąd: {e}")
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

        if log_to_db and self._db:
            try:
                self._db.collection("uploads").add(payload)
            except Exception:
                # upload OK, ale log w DB nie wyszedł — zwracamy payload
                pass

        return payload

    def list_device_uploads(
        self,
        owner_id: str,
        device_id: str,
        limit: int = 100,
    ) -> list[Dict[str, Any]]:
        if not self._ready or not self._bucket:
            return []
        if not owner_id or not device_id:
            return []

        prefix = f"uploads/{owner_id}/{device_id}/"
        photos: list[Dict[str, Any]] = []
        try:
            for blob in self._bucket.list_blobs(prefix=prefix):
                name = blob.name or ""
                filename = name.split("/")[-1]
                lower = filename.lower()
                if not lower.endswith((".jpg", ".jpeg", ".png", ".bmp", ".webp")):
                    continue

                ts = None
                if "_" in filename:
                    ts_str = filename.split("_", 1)[0]
                    try:
                        ts = float(ts_str)
                    except ValueError:
                        ts = None

                if ts is None:
                    created = getattr(blob, "time_created", None)
                    if created:
                        ts = created.timestamp()

                ts_value = ts or 0.0
                date_str = ""
                if ts_value:
                    date_str = time.strftime("%Y-%m-%d %H:%M", time.localtime(ts_value))

                photos.append(
                    {
                        "filename": filename,
                        "path": name,
                        "url": blob.public_url,
                        "ts": ts_value,
                        "date": date_str,
                    }
                )
        except Exception as e:
            print(f"[Firebase] Błąd listowania uploadów: {e}")
            return []

        photos.sort(key=lambda x: x.get("ts", 0.0), reverse=True)
        if limit:
            return photos[:limit]
        return photos

    # ---------------------------
    # Devices: claim / unclaim / list
    # ---------------------------

    def claim_device(self, identifier: str, owner_id: str) -> Dict[str, Any]:
        if not self._ready or not self._db:
            return {"ok": False, "error": "firebase_not_ready"}
        if not identifier or not owner_id:
            return {"ok": False, "error": "missing_params"}

        identifier = identifier.strip()
        normalized_mac = self._normalize_mac(identifier)

        device_id = identifier
        doc_ref = None
        snap = None
        previous_owner_id = None

        if normalized_mac:
            snap = self._find_device_by_mac(identifier)
            if snap:
                device_id = snap.id
                doc_ref = snap.reference
            else:
                device_id = normalized_mac
                doc_ref = self._db.collection("devices").document(device_id)

        if not doc_ref:
            doc_ref = self._db.collection("devices").document(device_id)
            try:
                snap = doc_ref.get()
            except Exception:
                snap = None

        if snap and getattr(snap, "exists", False):
            try:
                data = snap.to_dict() or {}
                previous_owner_id = data.get("owner_id")
            except Exception:
                previous_owner_id = None

        payload = {
            "owner_id": owner_id,
            "claimed_at": firestore.SERVER_TIMESTAMP,
        }
        if normalized_mac:
            payload["mac"] = normalized_mac
            payload["mac_norm"] = normalized_mac

        try:
            doc_ref.set(payload, merge=True)
            self._set_cached_owner(device_id, owner_id)
        except Exception:
            return {"ok": False, "error": "write_failed"}

        result = {"ok": True, "device_id": device_id, "owner_id": owner_id}
        if previous_owner_id and previous_owner_id != owner_id:
            result["previous_owner_id"] = previous_owner_id
        return result

    def unclaim_device(self, device_id: str, owner_id: str) -> Dict[str, Any]:
        """
        Usunięcie doniczki z konta = odpięcie owner_id.
        Nie kasujemy całych subkolekcji (na hackathon to jest najlepsze / najbezpieczniejsze).
        """
        if not self._ready or not self._db:
            return {"ok": False, "error": "firebase_not_ready"}
        if not device_id or not owner_id:
            return {"ok": False, "error": "missing_params"}

        doc_ref = self._db.collection("devices").document(device_id)
        try:
            snap = doc_ref.get()
            if not snap.exists:
                return {"ok": False, "error": "device_not_found"}

            data = snap.to_dict() or {}
            if data.get("owner_id") != owner_id:
                return {"ok": False, "error": "not_owner"}

            doc_ref.update(
                {
                    "owner_id": firestore.DELETE_FIELD,
                    "claimed_at": firestore.DELETE_FIELD,
                }
            )
            self._clear_cached_owner(device_id)
            return {"ok": True, "device_id": device_id}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def register_device(self, device_id: str, mac: str) -> Dict[str, Any]:
        """
        Rejestracja urządzenia (np. fabrycznie / provisioning).
        W tej wersji tylko zapisuje MAC (normalized) i znacznik registered_at.
        """
        if not self._ready or not self._db:
            return {"ok": False, "error": "firebase_not_ready"}

        if not device_id:
            return {"ok": False, "error": "missing_device_id"}

        normalized = self._normalize_mac(mac)
        if not normalized:
            return {"ok": False, "error": "invalid_mac"}

        doc_ref = self._db.collection("devices").document(device_id)
        try:
            doc_ref.set(
                {
                    "mac": normalized,
                    "mac_norm": normalized,
                    "registered_at": firestore.SERVER_TIMESTAMP,
                },
                merge=True,
            )
        except Exception:
            return {"ok": False, "error": "write_failed"}

        return {"ok": True, "device_id": device_id, "mac": normalized}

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
            for doc in docs:
                data = doc.to_dict() or {}
                devices.append(
                    {
                        "id": doc.id,
                        "name": data.get("name") or doc.id,
                        "config": data.get("config") or {},
                        "last_seen": data.get("last_seen"),
                        "last_capture": data.get("last_capture"),
                        "mac": data.get("mac"),
                        "mac_norm": data.get("mac_norm"),
                    }
                )
        except Exception as e:
            print(f"[List Devices] Error: {e}")
            return []

        return devices

    def list_all_device_ids(self) -> list[str]:
        if not self._ready or not self._db:
            return []
        ids: list[str] = []
        try:
            docs = self._db.collection("devices").stream()
            for doc in docs:
                ids.append(doc.id)
        except Exception as e:
            print(f"[List Devices] Error: {e}")
            return []
        return ids
