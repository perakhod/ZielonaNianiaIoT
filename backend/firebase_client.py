from __future__ import annotations

import json
import os
import re
import threading
import time
import requests  # Do REST API
from typing import Any, Dict, Optional
from datetime import datetime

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
    # AUTH
    # ---------------------------
    def create_user(self, email: str, password: str) -> Dict[str, Any]:
        try:
            user = auth.create_user(email=email, password=password)
            return {"ok": True, "uid": user.uid, "email": user.email}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def sign_in_with_email_and_password(self, email: str, password: str) -> Dict[str, Any]:
        api_key = self._settings.firebase_web_api_key
        request_url = f"https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key={api_key}"
        payload = {"email": email, "password": password, "returnSecureToken": True}
        try:
            r = requests.post(request_url, json=payload, timeout=10)
            data = r.json()
            if "error" in data:
                return {"ok": False, "error": data["error"].get("message", "Unknown error")}
            return {
                "ok": True,
                "uid": data["localId"],
                "email": data["email"],
                "idToken": data.get("idToken"),
            }
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def get_user_by_id(self, uid: str) -> Optional[Dict[str, Any]]:
        try:
            user = auth.get_user(uid)
            return {"uid": user.uid, "email": user.email}
        except Exception:
            return None

    # ---------------------------
    # Helpers: MAC / Cache
    # ---------------------------
    def _normalize_mac(self, mac: Optional[str]) -> Optional[str]:
        if not mac: return None
        normalized = re.sub(r"[^0-9a-fA-F]", "", mac).upper()
        if len(normalized) != 12: return None
        try:
            int(normalized, 16)
        except ValueError:
            return None
        return normalized

    def _format_mac_colon(self, mac12: str) -> str:
        return ":".join(mac12[i:i + 2] for i in range(0, 12, 2))

    def _find_device_by_mac(self, mac: str) -> Optional[firestore.DocumentSnapshot]:
        if not self._ready or not self._db: return None
        normalized = self._normalize_mac(mac)
        if not normalized: return None
        colon = self._format_mac_colon(normalized)
        candidates = [("mac_norm", normalized), ("mac", normalized), ("mac", colon), ("mac", colon.lower()), ("mac", mac.strip())]
        for field, value in candidates:
            if not value: continue
            try:
                docs = self._db.collection("devices").where(field, "==", value).limit(1).stream()
                for doc in docs: return doc
            except Exception: continue
        return None

    def _load_owner_cache(self) -> None:
        if not os.path.exists(self._owner_cache_path): return
        try:
            with open(self._owner_cache_path, "r", encoding="utf-8") as handle:
                data = json.load(handle)
            if isinstance(data, dict):
                self._owner_cache = {str(k): str(v) for k, v in data.items() if k and v}
        except Exception: return

    def _persist_owner_cache(self) -> None:
        tmp_path = f"{self._owner_cache_path}.tmp"
        try:
            with open(tmp_path, "w", encoding="utf-8") as handle:
                json.dump(self._owner_cache, handle)
            os.replace(tmp_path, self._owner_cache_path)
        except Exception: return

    def _set_cached_owner(self, device_id: str, owner_id: str) -> None:
        if not device_id or not owner_id: return
        with self._owner_cache_lock:
            self._owner_cache[device_id] = owner_id
            self._persist_owner_cache()

    def _set_cached_owner_multi(self, owner_id: str, *device_ids: str) -> None:
        if not owner_id: return
        updates = {device_id: owner_id for device_id in device_ids if device_id}
        if not updates: return
        with self._owner_cache_lock:
            self._owner_cache.update(updates)
            self._persist_owner_cache()

    def _get_cached_owner(self, device_id: str) -> Optional[str]:
        if not device_id: return None
        with self._owner_cache_lock:
            return self._owner_cache.get(device_id)

    def _clear_cached_owner(self, device_id: str) -> None:
        if not device_id: return
        with self._owner_cache_lock:
            if device_id in self._owner_cache:
                self._owner_cache.pop(device_id, None)
                self._persist_owner_cache()

    def resolve_owner_id(self, identifier: str) -> Optional[str]:
        if not identifier: return None
        cached = self._get_cached_owner(identifier)
        if cached: return cached
        
        if not self._ready or not self._db: return None
        
        # Szybka ścieżka - bezpośrednie ID
        try:
            snap = self._db.collection("devices").document(identifier).get()
            if snap.exists:
                data = snap.to_dict() or {}
                owner = data.get("owner_id")
                if owner:
                    self._set_cached_owner(identifier, owner)
                    return owner
        except Exception: pass

        # Wolna ścieżka - szukanie po polach MAC
        try:
            doc = self._find_device_by_mac(identifier)
            if doc and doc.exists:
                data = doc.to_dict() or {}
                owner = data.get("owner_id")
                if owner:
                    self._set_cached_owner_multi(owner, identifier, doc.id)
                    return owner
        except Exception: pass
        return None

    # ---------------------------
    # Buffering
    # ---------------------------
    def _bucket_for_category(self, category: str) -> str:
        if category in {"camera_meta", "camera_chunk"}: return "camera"
        if category == "telemetry": return "telemetry"
        if category == "ack": return "ack"
        if category == "status": return "status"
        if category == "config": return "config"
        if category == "command": return "command"
        return "misc"

    def buffer_message(self, message: Dict[str, Any]) -> None:
        if not self._ready or not self._db: return
        with self._buffer_lock:
            self._buffer.append(message)

    def flush_messages(self) -> int:
        if not self._ready or not self._db: return 0
        with self._buffer_lock:
            if not self._buffer: return 0
            messages = list(self._buffer)
            self._buffer.clear()

        batch = self._db.batch()
        written = 0
        
        # Proste cache'owanie właścicieli w ramach batcha
        local_owner_map = {}

        for message in messages:
            device_id = message.get("device_id") or "unknown"
            owner_id = message.get("owner_id")
            
            if not owner_id:
                if device_id in local_owner_map:
                    owner_id = local_owner_map[device_id]
                else:
                    owner_id = self._get_cached_owner(device_id) or self.resolve_owner_id(device_id)
                    if owner_id: local_owner_map[device_id] = owner_id

            if not owner_id: continue

            category = message.get("category") or "unknown"
            bucket = self._bucket_for_category(category)
            
            doc_ref = (
                self._db.collection("users").document(owner_id)
                .collection("devices").document(device_id)
                .collection(bucket).document()
            )
            batch.set(doc_ref, message)
            written += 1

            if category == "telemetry":
                device_ref = self._db.collection("devices").document(device_id)
                batch.set(device_ref, {"last_seen": firestore.SERVER_TIMESTAMP}, merge=True)

        try:
            batch.commit()
            return written
        except Exception as e:
            print(f"[Firebase] Batch error: {e}")
            return 0

    # ---------------------------
    # Uploads & Gallery
    # ---------------------------
    def upload_file(self, file_stream, filename: str, content_type: Optional[str], device_id: Optional[str], owner_id: Optional[str], log_to_db: bool = True) -> Optional[Dict[str, Any]]:
        if not self._ready or not self._bucket: return None
        timestamp = int(time.time())
        safe_name = filename or "upload.bin"
        path = f"uploads/{owner_id or 'anon'}/{device_id or 'unknown'}/{timestamp}_{safe_name}"
        blob = self._bucket.blob(path)
        try:
            blob.upload_from_file(file_stream, content_type=content_type)
            blob.make_public()
        except Exception as e:
            print(f"[Upload] Error: {e}")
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
            except Exception: pass
        return payload

    def get_device_photos(self, device_id: str, limit: int = 50) -> list[Dict[str, Any]]:
        """Pobiera listę zdjęć z kolekcji uploads w Firestore."""
        if not self._ready or not self._db or not device_id:
            return []
        
        photos = []
        try:
            docs = (
                self._db.collection("uploads")
                .where("device_id", "==", device_id)
                .order_by("uploaded_at", direction=firestore.Query.DESCENDING)
                .limit(limit)
                .stream()
            )
            
            for doc in docs:
                data = doc.to_dict()
                # Formatowanie daty dla widoku
                date_str = "--"
                ts = data.get("uploaded_at")
                if ts:
                    # ts to obiekt datetime z firebase
                    date_str = ts.strftime("%Y-%m-%d %H:%M")
                
                photos.append({
                    "url": data.get("url"),
                    "date": date_str,
                    "filename": data.get("path", "").split("/")[-1] # opcjonalnie do wyświetlenia
                })
        except Exception as e:
            print(f"[Firebase] Get Photos Error: {e}")
            return []
        
        return photos

    # ---------------------------
    # Device Mgmt
    # ---------------------------
    def claim_device(self, identifier: str, owner_id: str) -> Dict[str, Any]:
        if not self._ready or not self._db: return {"ok": False, "error": "not_ready"}
        
        # Logika szukania po MAC/ID
        identifier = identifier.strip()
        normalized_mac = self._normalize_mac(identifier)
        device_id = identifier
        
        snap = None
        if normalized_mac:
            snap = self._find_device_by_mac(identifier)
            if snap: device_id = snap.id
            else: device_id = normalized_mac # fallback to creating new with MAC ID
        
        doc_ref = self._db.collection("devices").document(device_id)
        
        payload = {"owner_id": owner_id, "claimed_at": firestore.SERVER_TIMESTAMP}
        if normalized_mac:
            payload["mac"] = normalized_mac
            payload["mac_norm"] = normalized_mac
            
        try:
            doc_ref.set(payload, merge=True)
            self._set_cached_owner(device_id, owner_id)
            return {"ok": True, "device_id": device_id, "owner_id": owner_id}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    def list_devices_for_owner(self, owner_id: str) -> list[Dict[str, Any]]:
        if not self._ready or not self._db: return []
        devices = []
        try:
            docs = self._db.collection("devices").where("owner_id", "==", owner_id).stream()
            for doc in docs:
                data = doc.to_dict()
                devices.append({
                    "id": doc.id,
                    "name": data.get("name") or doc.id,
                    "config": data.get("config") or {},
                    "last_seen": data.get("last_seen"),
                    "last_capture": data.get("last_capture"),
                })
        except Exception: pass
        return devices

    def list_all_device_ids(self) -> list[str]:
        if not self._ready or not self._db: return []
        try:
            return [d.id for d in self._db.collection("devices").stream()]
        except Exception: return []