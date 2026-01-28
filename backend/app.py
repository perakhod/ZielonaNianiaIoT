import threading
import time
import os
from typing import Any, Dict
from datetime import timedelta

from flask import Flask, jsonify, request, render_template, send_from_directory, redirect, url_for, flash, session
from werkzeug.utils import secure_filename
from flask_login import LoginManager, login_user, logout_user, login_required, current_user

# Importy modułów projektu
from camera_handler import handle_camera_chunk, handle_camera_meta
from config import get_settings
from firebase_client import FirebaseClient
from models import build_message
from mqtt_client import publish_command, start_mqtt
from socketio_server import create_socketio
from user_model import User

settings = get_settings()

app = Flask(__name__)
app.secret_key = os.getenv("SECRET_KEY", "sekretny_klucz_zmien_go_na_produkcji")

# Konfiguracja sesji i ciasteczek
app.config["SESSION_COOKIE_SAMESITE"] = "Lax"
app.config["SESSION_COOKIE_SECURE"] = False  # True jeśli HTTPS
app.config["PERMANENT_SESSION_LIFETIME"] = timedelta(days=7)

# --- KONFIGURACJA FLASK-LOGIN ---
login_manager = LoginManager()
login_manager.init_app(app)
login_manager.login_view = "login_page"
login_manager.login_message = "Zaloguj się, aby uzyskać dostęp."
login_manager.login_message_category = "warning"

firebase_client = FirebaseClient(settings)


@login_manager.user_loader
def load_user(user_id):
    cached_email = session.get("user_email")
    if cached_email:
        return User(uid=user_id, email=cached_email)

    user_data = firebase_client.get_user_by_id(user_id)
    if user_data:
        return User(uid=user_data["uid"], email=user_data["email"])
    return None


# --- OBSŁUGA STANU URZĄDZEŃ (MEMORY STATE) ---
mqtt_client_ref: Any = None

device_state: Dict[str, Dict[str, Any]] = {}
device_state_lock = threading.Lock()


def _update_device_state(device_id: str, message: Dict[str, Any]) -> None:
    if not device_id:
        return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_seen"] = message.get("ts")

        if message.get("category") == "telemetry":
            parsed = message.get("parsed", {})
            if isinstance(parsed, dict) and "value" in parsed:
                sensor_type = message.get("topic", "").split("/")[-1]
                entry[sensor_type] = parsed["value"]


def _set_last_capture(device_id: str, filename: str) -> None:
    if not device_id or not filename:
        return
    with device_state_lock:
        entry = device_state.setdefault(device_id, {})
        entry["last_capture"] = filename


def _command_sender(device_id: str, payload: Dict[str, Any]) -> bool:
    if not mqtt_client_ref:
        return False
    try:
        publish_command(mqtt_client_ref, device_id, payload)
        return True
    except Exception:
        return False


# Inicjalizacja Socket.IO
socketio = create_socketio(app, settings.socketio_cors_origins, _command_sender)


# --- WORKER DO ZAPISU DO BAZY (DLA WYDAJNOŚCI) ---
def _start_flush_timer(interval_seconds: int = 5) -> None:
    def loop() -> None:
        while True:
            time.sleep(interval_seconds)
            try:
                firebase_client.flush_messages()
            except Exception as e:
                print(f"Błąd zapisu do bazy: {e}")

    thread = threading.Thread(target=loop, daemon=True)
    thread.start()


# --- OBSŁUGA MQTT ---
def handle_mqtt_message(topic: str, payload: str) -> None:
    message = build_message(topic, payload)
    device_id = message.get("device_id")

    # 1. Aktualizuj stan w RAM
    _update_device_state(device_id, message)

    # 2. Emit do frontendu
    socketio.emit("mqtt_message", message)
    if device_id:
        socketio.emit("device_message", message, room=device_id)

    # 3. Buforuj do zapisu w Firebase
    firebase_client.buffer_message(message)

    # 4. Kamera
    parsed = message.get("parsed")
    category = message.get("category")
    capture = None

    if isinstance(parsed, dict):
        if category == "camera_meta":
            capture = handle_camera_meta(parsed, settings.captures_dir)
        elif category == "camera_chunk":
            capture = handle_camera_chunk(parsed, settings.captures_dir)

    if capture:
        capture["device_id"] = device_id
        socketio.emit("camera_capture", capture)

        if device_id and capture.get("filename"):
            _set_last_capture(device_id, capture["filename"])

            # Upload do storage (opcjonalnie)
            if capture.get("path"):
                try:
                    with open(capture["path"], "rb") as handle:
                        firebase_client.upload_file(
                            handle,
                            capture["filename"],
                            "image/jpeg",
                            device_id,
                            None,  # owner_id uzupełni się z cache jeśli masz
                        )
                except Exception as e:
                    print(f"Błąd uploadu: {e}")


# --- ROUTING ---

@app.route("/")
def index():
    if current_user.is_authenticated:
        return redirect(url_for("dashboard_page"))
    return redirect(url_for("login_page"))


@app.route("/login", methods=["GET", "POST"])
def login_page():
    if current_user.is_authenticated:
        return redirect(url_for("dashboard_page"))

    if request.method == "POST":
        email = request.form.get("email")
        password = request.form.get("password")

        result = firebase_client.sign_in_with_email_and_password(email, password)

        if result["ok"]:
            user = User(uid=result["uid"], email=result["email"])
            login_user(user, remember=True)
            session.permanent = True
            session["user_email"] = result["email"]
            return redirect(url_for("dashboard_page"))
        else:
            msg = result.get("error", "Błąd logowania")
            if "INVALID_PASSWORD" in msg or "EMAIL_NOT_FOUND" in msg:
                msg = "Nieprawidłowy email lub hasło."
            flash(msg, "danger")

    return render_template("login.html")


@app.route("/logout")
@login_required
def logout():
    logout_user()
    session.pop("user_email", None)
    flash("Wylogowano pomyślnie.", "info")
    return redirect(url_for("login_page"))


@app.route("/register", methods=["GET", "POST"])
def register():
    if current_user.is_authenticated:
        return redirect(url_for("dashboard_page"))

    if request.method == "POST":
        email = request.form.get("email")
        password = request.form.get("password")

        if len(password) < 6:
            flash("Hasło musi mieć co najmniej 6 znaków.", "warning")
            return render_template("register.html")

        result = firebase_client.create_user(email, password)

        if result["ok"]:
            flash("Konto utworzone! Zaloguj się teraz.", "success")
            return redirect(url_for("login_page"))
        else:
            flash(f"Błąd rejestracji: {result.get('error')}", "danger")

    return render_template("register.html")


@app.route("/dashboard")
@login_required
def dashboard_page():
    # 1. Pobierz urządzenia z bazy
    devices = firebase_client.list_devices_for_owner(current_user.id)

    # 2. Snapshot stanu z RAM
    with device_state_lock:
        state_snapshot = {k: dict(v) for k, v in device_state.items()}

    # 3. Merge
    for dev in devices:
        did = dev.get("id")
        live_data = state_snapshot.get(did, {})

        if live_data.get("last_capture"):
            dev["last_capture"] = live_data["last_capture"]

        dev["telemetry"] = {
            "soil": live_data.get("soil_moisture", "--"),
            "water": live_data.get("water_level", "--"),
            "temp": live_data.get("temperature", "--"),
            "hum": live_data.get("humidity_air", "--"),
            "light": live_data.get("illuminance", "--"),
        }

    return render_template("dashboard.html", devices=devices, user=current_user)


@app.route("/captures/<path:filename>")
@login_required
def serve_capture(filename):
    return send_from_directory(settings.captures_dir, filename)


# --- URZĄDZENIA I USTAWIENIA ---

@app.route("/device/pair", methods=["POST"])
@login_required
def pair_device():
    dev_name = request.form.get("device_name")
    device_id = request.form.get("device_id")

    fake_mac = device_id  # demo/hackathon: device_id = mac

    result = firebase_client.claim_device(device_id, fake_mac, current_user.id)

    if result["ok"]:
        # Zapisz przyjazną nazwę
        try:
            firebase_client._db.collection("devices").document(device_id).update({"name": dev_name})
        except Exception:
            pass
        flash(f'Urządzenie "{dev_name}" dodane pomyślnie.', "success")
    else:
        flash(f"Błąd dodawania: {result.get('error')}", "danger")

    return redirect(url_for("dashboard_page"))


@app.route("/device/delete/<device_id>", methods=["POST"])
@login_required
def delete_device(device_id):
    result = firebase_client.unclaim_device(device_id, current_user.id)
    if result.get("ok"):
        flash("Doniczka została usunięta z Twojego konta.", "info")
    else:
        err = result.get("error", "unknown_error")
        if err == "not_owner":
            flash("Nie masz uprawnień do usunięcia tej doniczki.", "danger")
        else:
            flash(f"Nie udało się usunąć doniczki: {err}", "danger")
    return redirect(url_for("dashboard_page"))


@app.route("/device/settings/<device_id>", methods=["POST"])
@login_required
def update_settings(device_id):
    try:
        config = {
            "soil_min": int(request.form.get("soil_min", 30)),
            "soil_max": int(request.form.get("soil_max", 80)),
            "pump_duration": int(request.form.get("pump_duration", 3)),
            "photo_hour": int(request.form.get("photo_hour", 12)),
            "water_min_alert": int(request.form.get("water_min_alert", 10)),
        }

        # 1) MQTT
        if mqtt_client_ref:
            publish_command(mqtt_client_ref, device_id, {"type": "config", "config": config})
            flash("Ustawienia wysłane do urządzenia.", "success")
        else:
            flash("Błąd połączenia MQTT - ustawienia zapisane tylko w bazie.", "warning")

        # 2) Firestore
        if firebase_client.ready and firebase_client._db:
            firebase_client._db.collection("devices").document(device_id).update({"config": config})

    except ValueError:
        flash("Błąd formatu danych. Używaj tylko liczb.", "danger")
    except Exception as e:
        flash(f"Wystąpił błąd: {str(e)}", "danger")

    return redirect(url_for("dashboard_page"))


@app.route("/gallery/<device_id>")
@login_required
def gallery(device_id):
    try:
        all_files = os.listdir(settings.captures_dir)
    except FileNotFoundError:
        all_files = []

    device_photos = []
    for f in all_files:
        if f.lower().endswith((".jpg", ".jpeg", ".bmp", ".png")):
            ts_str = f.split("_")[0]
            try:
                ts = float(ts_str)
                date_str = time.strftime("%Y-%m-%d %H:%M", time.localtime(ts))
                device_photos.append({"filename": f, "date": date_str, "ts": ts})
            except ValueError:
                continue

    device_photos.sort(key=lambda x: x["ts"], reverse=True)
    return render_template("gallery.html", photos=device_photos, device_id=device_id)


# --- API ---

@app.route("/healthz", methods=["GET"])
def healthz():
    return jsonify({"status": "ok", "mqtt": mqtt_client_ref is not None})


@app.route("/api/claim-device", methods=["POST"])
@login_required
def claim_device_api():
    payload = request.get_json(silent=True)
    if not payload:
        return jsonify({"ok": False, "error": "invalid_payload"}), 400

    device_id = payload.get("device_id")
    mac = payload.get("mac") or device_id

    result = firebase_client.claim_device(device_id, mac, current_user.id)
    return jsonify(result)


@app.route("/upload", methods=["POST"])
def upload_file():
    if "file" not in request.files:
        return jsonify({"ok": False, "error": "file_missing"}), 400
    file = request.files["file"]
    if not file or not file.filename:
        return jsonify({"ok": False, "error": "empty_filename"}), 400

    filename = secure_filename(file.filename)
    device_id = request.form.get("device_id")
    owner_id = request.form.get("owner_id")

    if device_id and not owner_id:
        owner_id = firebase_client._get_cached_owner(device_id)

    payload = firebase_client.upload_file(
        file.stream,
        filename,
        file.mimetype,
        device_id,
        owner_id,
    )

    if not payload:
        return jsonify({"ok": False, "error": "upload_failed"}), 500
    return jsonify({"ok": True, "url": payload.get("url")})


if __name__ == "__main__":
    mqtt_client_ref = start_mqtt(settings, handle_mqtt_message)
    _start_flush_timer()

    socketio.run(
        app,
        host=settings.server_host,
        port=settings.server_port,
        debug=settings.debug,
        allow_unsafe_werkzeug=True,
    )
