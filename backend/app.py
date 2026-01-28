import threading
import time
import os
from typing import Any, Dict

# Dodano: redirect, url_for, flash do obsługi formularzy
from flask import Flask, jsonify, request, render_template, send_from_directory, redirect, url_for, flash
from werkzeug.utils import secure_filename

from camera_handler import handle_camera_chunk, handle_camera_meta
from config import get_settings
from firebase_client import FirebaseClient
from models import build_message
from mqtt_client import publish_command, start_mqtt
from socketio_server import create_socketio

settings = get_settings()

app = Flask(__name__)
app.secret_key = "klucz_dla_trybu_dev"  # Wymagane, żeby działały komunikaty (flash)

# --- ATRAPA UŻYTKOWNIKA (To naprawia błąd 'current_user undefined') ---
class DummyUser:
    is_authenticated = True
    email = "test@zielonaniania.pl"
    id = "user_123"

# Wstrzykujemy fałszywego użytkownika do każdego szablonu HTML
@app.context_processor
def inject_user():
    return dict(current_user=DummyUser())

# --- OBSŁUGA MQTT (Bez zmian) ---
firebase_client = FirebaseClient(settings)
mqtt_client_ref: Any = None
device_state: Dict[str, Dict[str, Any]] = {}
device_state_lock = threading.Lock()

def _update_device_state(device_id: str, message: Dict[str, Any]) -> None:
    if not device_id: return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_seen"] = message.get("ts")
        entry["last_category"] = message.get("category")

def _command_sender(device_id: str, payload: Dict[str, Any]) -> bool:
    if not mqtt_client_ref: return False
    try:
        publish_command(mqtt_client_ref, device_id, payload)
        return True
    except Exception:
        return False

socketio = create_socketio(app, settings.socketio_cors_origins, _command_sender)

def _start_flush_timer(interval_seconds: int = 3) -> None:
    def loop() -> None:
        while True:
            time.sleep(interval_seconds)
            firebase_client.flush_messages()

    thread = threading.Thread(target=loop, daemon=True)
    thread.start()


def handle_mqtt_message(topic: str, payload: str) -> None:
    message = build_message(topic, payload)
    device_id = message.get("device_id")
    _update_device_state(device_id, message)

    socketio.emit("mqtt_message", message)
    if device_id:
        socketio.emit("device_message", message, room=device_id)

    firebase_client.buffer_message(message)

    parsed = message.get("parsed")
    category = message.get("category")
    capture = None
    if isinstance(parsed, dict) and category == "camera_meta":
        capture = handle_camera_meta(parsed, settings.captures_dir)
    elif isinstance(parsed, dict) and category == "camera_chunk":
        capture = handle_camera_chunk(parsed, settings.captures_dir)

    if capture:
        capture["device_id"] = device_id
        socketio.emit("camera_capture", capture) # Uproszczone emitowanie
        # firebase_client.push_capture(capture)

# --- ROUTING (WIDOKI) ---

@app.route('/')
def login_page():
    return render_template('login.html')

@app.route('/login', methods=['POST'])
def handle_login():
    # Fałszywe logowanie - zawsze wpuszcza
    return redirect(url_for('dashboard_page'))

@app.route('/register', methods=['GET', 'POST'])
def register():
    # Fałszywa rejestracja
    if request.method == 'POST':
        return redirect(url_for('login_page'))
    return render_template('register.html')

@app.route('/dashboard')
def dashboard_page():
    devices = firebase_client.list_devices_for_owner(DummyUser.id)
    return render_template('dashboard.html', devices=devices, user=DummyUser())

@app.route('/captures/<path:filename>')
def serve_capture(filename):
    return send_from_directory(settings.captures_dir, filename)

# --- NOWE TRASY (Obsługa formularzy z Dashboardu) ---

@app.route('/device/pair', methods=['POST'])
def pair_device():
    # Tylko symulacja dodania
    dev_name = request.form.get('device_name')
    flash(f'Dodano urządzenie "{dev_name}" (Tryb Demo).')
    return redirect(url_for('dashboard_page'))

@app.route('/device/settings/<device_id>', methods=['POST'])
def update_settings(device_id):
    # Symulacja zapisu ustawień + wysyłka MQTT jeśli działa
    flash('Ustawienia zapisane (Tryb Demo).')
    
    # Próba wysłania prawdziwego configu przez MQTT
    if mqtt_client_ref:
        config = {
            'soil_min': int(request.form.get('soil_min', 30)),
            'pump_duration': int(request.form.get('pump_duration', 3)),
        }
        publish_command(mqtt_client_ref, device_id, {"type": "config", "config": config})
        
    return redirect(url_for('dashboard_page'))

@app.route('/gallery/<device_id>')
def gallery(device_id):
    # Logika skanowania folderu ze zdjęciami
    try:
        all_files = os.listdir(settings.captures_dir)
    except FileNotFoundError:
        all_files = []

    device_photos = []
    for f in all_files:
        if f.endswith('.jpg') or f.endswith('.bmp'):
            # Proste parsowanie daty z nazwy pliku (timestamp_id.jpg)
            ts_str = f.split('_')[0]
            try:
                date_str = time.strftime('%Y-%m-%d %H:%M', time.localtime(float(ts_str)))
                device_photos.append({'filename': f, 'date': date_str, 'ts': float(ts_str)})
            except:
                pass
    
    # Sortowanie: najnowsze na górze
    device_photos.sort(key=lambda x: x['ts'], reverse=True)
    return render_template('gallery.html', photos=device_photos, device_id=device_id)

# --- API ---

@app.route("/healthz", methods=["GET"])
def healthz():
    return jsonify({"status": "ok"})

@app.route("/devices", methods=["GET"])
def list_devices():
    with device_state_lock:
        items = [{"device_id": did, **st} for did, st in device_state.items()]
    return jsonify({"devices": items})

@app.route("/devices/<device_id>/command", methods=["POST"])
def http_send_command(device_id: str):
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"ok": False, "error": "invalid_payload"}), 400
    ok = _command_sender(device_id, payload)
    return jsonify({"ok": ok, "device_id": device_id})


@app.route("/upload", methods=["POST"])
def upload_file():
    if "file" not in request.files:
        return jsonify({"ok": False, "error": "file_missing"}), 400
    file = request.files["file"]
    if not file or not file.filename:
        return jsonify({"ok": False, "error": "empty_filename"}), 400
    filename = secure_filename(file.filename)
    if not filename:
        return jsonify({"ok": False, "error": "invalid_filename"}), 400

    device_id = request.form.get("device_id")
    owner_id = request.form.get("owner_id") or request.form.get("user_id")

    file.stream.seek(0)
    payload = firebase_client.upload_file(
        file.stream,
        filename,
        file.mimetype,
        device_id,
        owner_id,
    )
    if not payload:
        return jsonify({"ok": False, "error": "upload_failed"}), 500
    return jsonify({"ok": True, "url": payload.get("url"), "path": payload.get("path")})


@app.route("/api/claim-device", methods=["POST"])
def claim_device():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"ok": False, "error": "invalid_payload"}), 400
    device_id = payload.get("device_id")
    mac = payload.get("mac")
    owner_id = payload.get("owner_id") or payload.get("user_id")
    if not device_id or not mac or not owner_id:
        return jsonify({"ok": False, "error": "missing_fields"}), 400

    result = firebase_client.claim_device(device_id, mac, owner_id)
    if not result.get("ok"):
        error = result.get("error") or "claim_failed"
        status = 400
        if error == "device_not_found":
            status = 404
        elif error == "mac_mismatch":
            status = 403
        elif error == "firebase_not_ready":
            status = 503
        elif error == "write_failed":
            status = 500
        return jsonify({"ok": False, "error": error}), status
    return jsonify(result)


@app.route("/api/register-device", methods=["POST"])
def register_device():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"ok": False, "error": "invalid_payload"}), 400
    device_id = payload.get("device_id")
    mac = payload.get("mac")
    if not device_id or not mac:
        return jsonify({"ok": False, "error": "missing_fields"}), 400

    result = firebase_client.register_device(device_id, mac)
    if not result.get("ok"):
        error = result.get("error") or "register_failed"
        status = 400
        if error == "firebase_not_ready":
            status = 503
        elif error == "write_failed":
            status = 500
        return jsonify({"ok": False, "error": error}), status
    return jsonify(result)


if __name__ == "__main__":
    mqtt_client_ref = start_mqtt(settings, handle_mqtt_message)
    _start_flush_timer()
    socketio.run(app, host=settings.server_host, port=settings.server_port, debug=settings.debug)
