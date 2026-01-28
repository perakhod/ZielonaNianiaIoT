import threading
import time
import os
from typing import Any, Dict

from datetime import timedelta
from flask import Flask, jsonify, request, render_template, send_from_directory, redirect, url_for, flash, session
from werkzeug.utils import secure_filename
from flask_login import LoginManager, login_user, logout_user, login_required, current_user

from camera_handler import handle_camera_chunk, handle_camera_meta
from config import get_settings
from firebase_client import FirebaseClient
from models import build_message
from mqtt_client import publish_command, start_mqtt
from socketio_server import create_socketio
from user_model import User  # Importujemy nasz model użytkownika

settings = get_settings()

app = Flask(__name__)
app.secret_key = os.getenv("SECRET_KEY", "sekretny_klucz_zmien_go_na_produkcji")
app.config["SESSION_COOKIE_SAMESITE"] = "Lax"
app.config["SESSION_COOKIE_SECURE"] = False
app.config["PERMANENT_SESSION_LIFETIME"] = timedelta(days=7)

# --- KONFIGURACJA FLASK-LOGIN ---
login_manager = LoginManager()
login_manager.init_app(app)
login_manager.login_view = 'login_page' # Gdzie przekierować niezalogowanych
login_manager.login_message = "Musisz się zalogować, aby zobaczyć tę stronę."
login_manager.login_message_category = "warning"

firebase_client = FirebaseClient(settings)

# Funkcja ładująca użytkownika z sesji
@login_manager.user_loader
def load_user(user_id):
    user_data = firebase_client.get_user_by_id(user_id)
    if user_data:
        return User(uid=user_data['uid'], email=user_data['email'])
    cached_email = session.get("user_email")
    if cached_email:
        return User(uid=user_id, email=cached_email)
    return None

# --- OBSŁUGA MQTT (Bez zmian) ---
mqtt_client_ref: Any = None
device_state: Dict[str, Dict[str, Any]] = {}
device_state_lock = threading.Lock()

def _update_device_state(device_id: str, message: Dict[str, Any]) -> None:
    if not device_id: return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_seen"] = message.get("ts")
        entry["last_category"] = message.get("category")


def _set_last_capture(device_id: str, filename: str) -> None:
    if not device_id or not filename:
        return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_capture"] = filename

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
        socketio.emit("camera_capture", capture)
        if device_id and capture.get("filename"):
            _set_last_capture(device_id, capture["filename"])
        if capture.get("path") and capture.get("filename"):
            try:
                with open(capture["path"], "rb") as handle:
                    firebase_client.upload_file(
                        handle,
                        capture["filename"],
                        "image/jpeg",
                        device_id,
                        None,
                    )
            except OSError:
                pass

# --- ROUTING (WIDOKI) ---

@app.route('/')
def index():
    if current_user.is_authenticated:
        return redirect(url_for('dashboard_page'))
    return redirect(url_for('login_page'))

@app.route('/login', methods=['GET', 'POST'])
def login_page():
    if current_user.is_authenticated:
        return redirect(url_for('dashboard_page'))
        
    if request.method == 'POST':
        email = request.form.get('email')
        password = request.form.get('password')
        
        # Weryfikacja przez REST API
        result = firebase_client.sign_in_with_email_and_password(email, password)
        
        if result['ok']:
            user = User(uid=result['uid'], email=result['email'])
            login_user(user, remember=True)
            session.permanent = True
            session["user_email"] = result["email"]
            flash('Zalogowano pomyślnie!', 'success')
            return redirect(url_for('dashboard_page'))
        else:
            msg = result.get('error', 'Błąd logowania')
            if "INVALID_PASSWORD" in msg: msg = "Nieprawidłowe hasło."
            elif "EMAIL_NOT_FOUND" in msg: msg = "Nie znaleziono takiego adresu email."
            flash(msg, 'danger')
            
    return render_template('login.html')

@app.route('/logout')
@login_required
def logout():
    logout_user()
    flash('Zostałeś wylogowany.', 'info')
    return redirect(url_for('login_page'))

@app.route('/register', methods=['GET', 'POST'])
def register():
    if current_user.is_authenticated:
        return redirect(url_for('dashboard_page'))

    if request.method == 'POST':
        email = request.form.get('email')
        password = request.form.get('password')
        
        if len(password) < 6:
            flash('Hasło musi mieć co najmniej 6 znaków.', 'warning')
            return render_template('register.html')

        result = firebase_client.create_user(email, password)
        
        if result['ok']:
            flash('Konto utworzone! Możesz się teraz zalogować.', 'success')
            return redirect(url_for('login_page'))
        else:
            flash(f"Błąd rejestracji: {result['error']}", 'danger')

    return render_template('register.html')

@app.route('/dashboard')
@login_required
def dashboard_page():
    # Pobieramy urządzenia TYLKO dla zalogowanego użytkownika
    devices = firebase_client.list_devices_for_owner(current_user.id)
    with device_state_lock:
        state_snapshot = {k: dict(v) for k, v in device_state.items()}
    for dev in devices:
        state = state_snapshot.get(dev.get("id"))
        if state and state.get("last_capture"):
            dev["last_capture"] = state["last_capture"]
    return render_template('dashboard.html', devices=devices, user=current_user)

@app.route('/captures/<path:filename>')
@login_required
def serve_capture(filename):
    return send_from_directory(settings.captures_dir, filename)

# --- TRASY URZĄDZEŃ (Zabezpieczone) ---

@app.route('/device/pair', methods=['POST'])
@login_required
def pair_device():
    dev_name = request.form.get('device_name') # Nazwa nadana przez użytkownika
    device_id = request.form.get('device_id')  # MAC / ID urządzenia
    
    # Symulacja MAC (w prawdziwym świecie pobralibyśmy go z urządzenia)
    fake_mac = device_id 
    
    result = firebase_client.claim_device(device_id, fake_mac, current_user.id)
    
    if result['ok']:
        # Opcjonalnie: Zapisz nazwę nadaną przez użytkownika w bazie
        # firebase_client._db.collection('devices').document(device_id).update({'name': dev_name})
        flash(f'Urządzenie "{dev_name}" zostało dodane do Twojego konta.', 'success')
    else:
        flash(f'Błąd dodawania: {result.get("error")}', 'danger')
        
    return redirect(url_for('dashboard_page'))

@app.route('/device/settings/<device_id>', methods=['POST'])
@login_required
def update_settings(device_id):
    # Tutaj warto dodać sprawdzenie, czy current_user jest właścicielem device_id!
    
    flash('Ustawienia wysłane do urządzenia.', 'success')
    
    if mqtt_client_ref:
        try:
            config = {
                'soil_min': int(request.form.get('soil_min', 30)),
                'pump_duration': int(request.form.get('pump_duration', 3)),
                'photo_hour': int(request.form.get('photo_hour', 12)),
                'water_min_alert': int(request.form.get('water_min_alert', 10))
            }
            # Zapisz też w bazie, żeby pamiętać ustawienia
            # firebase_client._db.collection('devices').document(device_id).update({'config': config})
            
            publish_command(mqtt_client_ref, device_id, {"type": "config", "config": config})
        except ValueError:
            flash('Błąd formatu danych.', 'warning')
        
    return redirect(url_for('dashboard_page'))

@app.route('/gallery/<device_id>')
@login_required
def gallery(device_id):
    # Logika skanowania lokalnego folderu (dla uproszczenia hackathonu)
    # W wersji PRO pobieralibyśmy linki z kolekcji 'uploads' w Firebase
    try:
        all_files = os.listdir(settings.captures_dir)
    except FileNotFoundError:
        all_files = []

    device_photos = []
    for f in all_files:
        if (f.endswith('.jpg') or f.endswith('.bmp')) and device_id in f:
            # Zakładamy format nazwy: timestamp_requestID.ext 
            # Ale jeśli plik nie ma device_id w nazwie, to ta prosta galeria lokalna
            # pokaże wszystkie zdjęcia albo żadne. 
            # Sugestia: Dla hackathonu pokazuj wszystkie jeśli nie masz ID w nazwie pliku.
            ts_str = f.split('_')[0]
            try:
                date_str = time.strftime('%Y-%m-%d %H:%M', time.localtime(float(ts_str)))
                device_photos.append({'filename': f, 'date': date_str, 'ts': float(ts_str)})
            except:
                pass
    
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
# @login_required  <-- Możesz odkomentować jeśli API ma być prywatne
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
    # Jeśli upload idzie z przeglądarki (zalogowany user), bierzemy ID z sesji
    # Jeśli z ESP32 - musimy zaufać polu owner_id lub device_id
    owner_id = request.form.get("owner_id")
    if current_user.is_authenticated:
        owner_id = current_user.id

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
# Ten endpoint jest używany przez JS w app.js przy parowaniu
@login_required 
def claim_device_api():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"ok": False, "error": "invalid_payload"}), 400
    
    device_id = payload.get("device_id") # To jest np. MAC
    mac = payload.get("mac") or device_id
    
    # Używamy ID zalogowanego użytkownika, a nie tego z JSONa (bezpieczeństwo)
    owner_id = current_user.id 
    
    if not device_id:
        return jsonify({"ok": False, "error": "missing_fields"}), 400

    result = firebase_client.claim_device(device_id, mac, owner_id)
    # Obsługa błędów identyczna jak w oryginale...
    if not result.get("ok"):
        return jsonify(result), 400
        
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
