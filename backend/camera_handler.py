from __future__ import annotations

import base64
import binascii
import os
import struct
import threading
import time
from typing import Any, Dict, Optional


RAW_FORMATS = {"gray", "grayscale", "rgb565"}
RAW_FORMAT_ALIASES = {
    "grayscale": "gray",
}

CAM_SESSIONS: Dict[str, Dict[str, Any]] = {}
CAM_SESSIONS_LOCK = threading.Lock()


def normalize_format(fmt: Optional[str]) -> str:
    if not fmt:
        return "jpeg"
    return RAW_FORMAT_ALIASES.get(fmt, fmt)


def bmp_from_gray(data: bytes, width: int, height: int) -> bytes:
    row_size = ((width + 3) // 4) * 4
    image_size = row_size * height
    palette_size = 256 * 4
    header_size = 14 + 40 + palette_size
    file_size = header_size + image_size

    header = bytearray()
    header += b"BM"
    header += struct.pack("<IHHI", file_size, 0, 0, header_size)
    header += struct.pack(
        "<IIIHHIIIIII",
        40,
        width,
        height,
        1,
        8,
        0,
        image_size,
        0,
        0,
        256,
        0,
    )
    for i in range(256):
        header += struct.pack("<BBBB", i, i, i, 0)

    body = bytearray()
    pad = b"\x00" * (row_size - width)
    for y in range(height - 1, -1, -1):
        offset = y * width
        body += data[offset : offset + width]
        body += pad

    return bytes(header + body)


def bmp_from_rgb565(data: bytes, width: int, height: int) -> bytes:
    row_size = ((width * 3 + 3) // 4) * 4
    image_size = row_size * height
    header_size = 14 + 40
    file_size = header_size + image_size

    header = bytearray()
    header += b"BM"
    header += struct.pack("<IHHI", file_size, 0, 0, header_size)
    header += struct.pack(
        "<IIIHHIIIIII",
        40,
        width,
        height,
        1,
        24,
        0,
        image_size,
        0,
        0,
        0,
        0,
    )

    body = bytearray()
    pad = b"\x00" * (row_size - width * 3)
    for y in range(height - 1, -1, -1):
        row_start = y * width * 2
        for x in range(width):
            idx = row_start + x * 2
            value = (data[idx] << 8) | data[idx + 1]
            r = ((value >> 11) & 0x1F) << 3
            g = ((value >> 5) & 0x3F) << 2
            b = (value & 0x1F) << 3
            body += bytes((b, g, r))
        body += pad

    return bytes(header + body)


def _ensure_captures_dir(path: str) -> None:
    os.makedirs(path, exist_ok=True)


def _init_session(request_id: str) -> Dict[str, Any]:
    return {
        "chunks": None,
        "received": {},
        "format": "jpeg",
        "timestamp": int(time.time()),
        "done": False,
        "width": None,
        "height": None,
    }


def handle_camera_meta(parsed: Dict[str, Any], captures_dir: str) -> Optional[Dict[str, Any]]:
    request_id = parsed.get("id")
    state = parsed.get("state")
    if not request_id:
        return None
    with CAM_SESSIONS_LOCK:
        entry = CAM_SESSIONS.setdefault(request_id, _init_session(request_id))
        if state == "sending":
            entry["chunks"] = parsed.get("chunks")
            entry["format"] = parsed.get("format", "jpeg")
            entry["width"] = parsed.get("width")
            entry["height"] = parsed.get("height")
        elif state == "done":
            entry["done"] = True
        elif state == "error":
            CAM_SESSIONS.pop(request_id, None)
            return None
    return _try_finalize_capture(request_id, captures_dir)


def handle_camera_chunk(parsed: Dict[str, Any], captures_dir: str) -> Optional[Dict[str, Any]]:
    request_id = parsed.get("id")
    index = parsed.get("index")
    data = parsed.get("data")
    if not request_id or data is None:
        return None
    if not isinstance(index, (int, float)) or int(index) != index:
        return None
    with CAM_SESSIONS_LOCK:
        entry = CAM_SESSIONS.setdefault(request_id, _init_session(request_id))
        entry["received"][int(index)] = data
    return _try_finalize_capture(request_id, captures_dir)


def _try_finalize_capture(request_id: str, captures_dir: str) -> Optional[Dict[str, Any]]:
    with CAM_SESSIONS_LOCK:
        entry = CAM_SESSIONS.get(request_id)
        if not entry:
            return None
        expected = entry.get("chunks")
        if not isinstance(expected, int) or expected <= 0:
            return None
        received = entry.get("received", {})
        if len(received) < expected:
            return None

        parts = []
        for idx in range(expected):
            chunk = received.get(idx)
            if chunk is None:
                return None
            try:
                parts.append(base64.b64decode(chunk))
            except (ValueError, binascii.Error):
                CAM_SESSIONS.pop(request_id, None)
                return None

        data = b"".join(parts)
        fmt = normalize_format(entry.get("format", "jpeg"))
        timestamp = entry.get("timestamp", int(time.time()))
        width = entry.get("width")
        height = entry.get("height")
        bmp_data = None
        if fmt in RAW_FORMATS and isinstance(width, int) and isinstance(height, int):
            if fmt == "gray":
                if len(data) == width * height:
                    bmp_data = bmp_from_gray(data, width, height)
            elif fmt == "rgb565":
                if len(data) == width * height * 2:
                    bmp_data = bmp_from_rgb565(data, width, height)

        if bmp_data is not None:
            data = bmp_data
            ext = "bmp"
        else:
            ext = "jpg" if fmt == "jpeg" else (fmt or "bin")

        _ensure_captures_dir(captures_dir)
        filename = f"{timestamp}_{request_id}.{ext}"
        path = os.path.join(captures_dir, filename)
        try:
            with open(path, "wb") as handle:
                handle.write(data)
        except OSError:
            CAM_SESSIONS.pop(request_id, None)
            return None

        CAM_SESSIONS.pop(request_id, None)
        return {
            "id": request_id,
            "path": path,
            "filename": filename,
            "size": len(data),
            "format": ext,
            "timestamp": timestamp,
        }
