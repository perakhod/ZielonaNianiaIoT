import threading
import time
import os
import re
from typing import Any, Dict
from datetime import datetime, timedelta, timezone

from flask import (
    Flask, jsonify, request, render_template, send_from_directory,
    redirect, url_for, flash, session, send_file, make_response
)
from werkzeug.utils import secure_filename
from werkzeug.middleware.proxy_fix import ProxyFix
from flask_login import LoginManager, login_user, logout_user, login_required, current_user

# Importy modułów projektu
from camera_handler import handle_camera_chunk, handle_camera_meta
from config import get_settings
from firebase_client import FirebaseClient
from models import build_message
from mqtt_client import publish_command, publish_config, start_mqtt, subscribe_device_topics
from socketio_server import create_socketio
from user_model import User

settings = get_settings()
TZ_VALUE = os.getenv("TZ_VALUE", "CET-1CEST,M3.5.0/2,M10.5.0/3")
DEFAULT_CONFIG = {
    "soil_min": 30,
    "soil_max": 80,
    "pump_duration": 3,
    "photo_hour": 12,
    "water_min_alert": 10,
}
DEFAULT_WATER_MAX_DELTA = 10

app = Flask(__name__)
app.secret_key = os.getenv("SECRET_KEY", "sekretny_klucz_zmien_go_na_produkcji")

# ---- ProxyFix (ngrok/reverse proxy) ----
# Dzięki temu Flask widzi poprawnie HTTPS i host (X-Forwarded-Proto/Host).
app.wsgi_app = ProxyFix(app.wsgi_app, x_proto=1, x_host=1)

# ---- Sesje/cookies ----
app.config["SESSION_COOKIE_SAMESITE"] = "Lax"
# Pod ngrok masz HTTPS — ustawiamy Secure dynamicznie, żeby lokalnie nie blokować.
# Jeśli wchodzisz przez https://....ngrok... => request.is_secure True.
app.config["SESSION_COOKIE_SECURE"] = True
app.config["PERMANENT_SESSION_LIFETIME"] = timedelta(days=7)

# --- KONFIGURACJA FLASK-LOGIN ---
login_manager = LoginManager()
login_manager.init_app(app)
login_manager.login_view = "login_page"
login_manager.login_message = "Zaloguj się, aby uzyskać dostęp."
login_manager.login_message_category = "warning"

firebase_client = FirebaseClient(settings)


@app.before_request
def _ensure_background_services() -> None:
    _start_services()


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
device_state: Dict[str, Dict[str, Dict[str, Any]]] = {}
device_state_lock = threading.Lock()

_MAC_HEX_RE = re.compile(r"^[0-9A-F]{12}$")


def _normalize_mac_id(value: str | None) -> str | None:
    if not value:
        return None
    compact = re.sub(r"[^0-9a-fA-F]", "", value).upper()
    if len(compact) != 12:
        return None
    if not _MAC_HEX_RE.match(compact):
        return None
    return compact


def _format_mac_colon(mac12: str) -> str:
    return ":".join(mac12[i:i + 2] for i in range(0, 12, 2))

def _parse_payload_ts(value: Any) -> datetime | None:
    if isinstance(value, (int, float)):
        try:
            return datetime.fromtimestamp(float(value), tz=timezone.utc).astimezone()
        except (OSError, OverflowError, ValueError):
            return None
    if isinstance(value, str) and value:
        try:
            return datetime.strptime(value, "%Y-%m-%dT%H:%M:%S%z").astimezone()
        except ValueError:
            try:
                return datetime.fromisoformat(value).astimezone()
            except ValueError:
                return None
    return None


def _update_device_state(device_id: str, owner_id: str | None, message: Dict[str, Any]) -> None:
    if not device_id or not owner_id:
        return
    with device_state_lock:
        owner_entry = device_state.setdefault(owner_id, {})
        entry = owner_entry.setdefault(device_id, {})
        entry["last_seen"] = message.get("ts")

        if message.get("category") == "telemetry":
            parsed = message.get("parsed", {})
            if isinstance(parsed, dict) and "value" in parsed:
                sensor_type = message.get("topic", "").split("/")[-1]
                entry[sensor_type] = parsed["value"]

def _set_last_capture(device_id: str, owner_id: str | None, filename: str) -> None:
    if not device_id or not owner_id or not filename:
        return
    with device_state_lock:
        owner_entry = device_state.setdefault(owner_id, {})
        entry = owner_entry.setdefault(device_id, {})
        entry["last_capture"] = filename

def _command_sender(device_id: str, payload: Dict[str, Any]) -> bool:
    if not mqtt_client_ref:
        return False
    if not current_user.is_authenticated:
        return False
    owner_id = firebase_client.resolve_owner_id(device_id)
    if not owner_id or owner_id != current_user.id:
        return False
    try:
        normalized = _normalize_mac_id(device_id)
        if normalized and device_id == normalized and ":" in settings.device_token:
            device_id = _format_mac_colon(normalized)
        publish_command(mqtt_client_ref, device_id, payload)
        return True
    except Exception:
        return False

# Inicjalizacja Socket.IO
socketio = create_socketio(app, settings.socketio_cors_origins, _command_sender)

_services_started = False
_services_lock = threading.Lock()


def _start_services() -> None:
    global mqtt_client_ref, _services_started
    if settings.debug and os.environ.get("WERKZEUG_RUN_MAIN") != "true":
        return
    with _services_lock:
        if _services_started:
            return
        device_ids = None
        if settings.device_token == "*":
            device_ids = firebase_client.list_all_device_ids()
        mqtt_client_ref = start_mqtt(settings, handle_mqtt_message, device_ids)
        _start_flush_timer()
        _services_started = True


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
    server_now = datetime.now().astimezone()
    message = build_message(topic, payload)
    device_id = message.get("device_id")
    normalized_id = _normalize_mac_id(device_id)
    owner_id = firebase_client.resolve_owner_id(device_id) if device_id else None
    if owner_id:
        message["owner_id"] = owner_id
    device_ts = None
    parsed = message.get("parsed")
    if isinstance(parsed, dict):
        device_ts = _parse_payload_ts(parsed.get("ts"))

    if device_ts:
        drift = (server_now - device_ts).total_seconds()
        print(
            f"[MQTT] server={server_now.strftime('%Y-%m-%d %H:%M:%S%z')} "
            f"device={device_ts.strftime('%Y-%m-%d %H:%M:%S%z')} "
            f"drift={drift:+.1f}s topic={topic}"
        )
    else:
        print(
            f"[MQTT] server={server_now.strftime('%Y-%m-%d %H:%M:%S%z')} "
            f"topic={topic}"
        )
    if normalized_id and normalized_id != device_id:
        message["device_id_norm"] = normalized_id
        message["device_id_colon"] = _format_mac_colon(normalized_id)

    _update_device_state(device_id, owner_id, message)
    if normalized_id and normalized_id != device_id:
        shadow = dict(message)
        shadow["device_id"] = normalized_id
        _update_device_state(normalized_id, owner_id, shadow)

    if owner_id:
        socketio.emit("mqtt_message", message, room=owner_id)
        socketio.emit("device_message", message, room=owner_id)

    if message.get("category") not in {"camera_meta", "camera_chunk"}:
        firebase_client.buffer_message(message)

    category = message.get("category")
    capture = None

    if isinstance(parsed, dict):
        if category == "camera_meta":
            capture = handle_camera_meta(parsed, settings.captures_dir)
        elif category == "camera_chunk":
            capture = handle_camera_chunk(parsed, settings.captures_dir)

    if capture:
        capture["device_id"] = device_id
        if normalized_id:
            capture["device_id_norm"] = normalized_id
            capture["device_id_colon"] = _format_mac_colon(normalized_id)
        if owner_id:
            socketio.emit("camera_capture", capture, room=owner_id)

        if device_id and capture.get("filename"):
            _set_last_capture(device_id, owner_id, capture["filename"])
            if normalized_id and normalized_id != device_id:
                _set_last_capture(normalized_id, owner_id, capture["filename"])

            if capture.get("path") and owner_id:
                content_type = "application/octet-stream"
                fmt = capture.get("format")
                if fmt in {"jpg", "jpeg"}:
                    content_type = "image/jpeg"
                elif fmt == "bmp":
                    content_type = "image/bmp"
                try:
                    with open(capture["path"], "rb") as handle:
                        firebase_client.upload_file(
                            handle,
                            capture["filename"],
                            content_type,
                            device_id,
                            owner_id,
                            log_to_db=False,
                        )
                except Exception as e:
                    print(f"Błąd uploadu: {e}")


# --- PWA / SERVICE WORKER W ROOT SCOPE ---
@app.route("/sw.js")
def service_worker():
    # serwujemy plik SW z /static, ale pod adresem /sw.js (root)
    resp = make_response(send_file(os.path.join("static", "sw.js")))
    resp.headers["Content-Type"] = "application/javascript"
    # SW nie powinien być cache'owany agresywnie, bo nie będzie się aktualizował
    resp.headers["Cache-Control"] = "no-cache"
    return resp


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

    # dynamicznie ustaw cookie secure w zależności od protokołu
    # (ngrok https => True, localhost http => False)
    app.config["SESSION_COOKIE_SECURE"] = bool(request.is_secure)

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

    app.config["SESSION_COOKIE_SECURE"] = bool(request.is_secure)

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
    devices = firebase_client.list_devices_for_owner(current_user.id)

    with device_state_lock:
        owner_state = device_state.get(current_user.id, {})
        state_snapshot = {k: dict(v) for k, v in owner_state.items()}

    for dev in devices:
        did = dev.get("id")
        live_data = state_snapshot.get(did, {})

        mac_candidate = dev.get("mac_norm") or dev.get("mac")
        dom_id = _normalize_mac_id(mac_candidate) or _normalize_mac_id(did) or did
        dev["dom_id"] = dom_id

        if live_data.get("last_capture"):
            dev["last_capture"] = live_data["last_capture"]

        dev["telemetry"] = {
            "soil": live_data.get("soil_moisture", "--"),
            "water": live_data.get("water_level", "--"),
            "temp": live_data.get("temperature", "--"),
            "hum": live_data.get("humidity_air", "--"),
            "light": live_data.get("light", "--"),
        }

        if firebase_client.ready:
            latest = firebase_client.list_device_uploads(current_user.id, did, limit=1)
            if latest:
                dev["last_capture_url"] = latest[0].get("url")

    return render_template("dashboard.html", devices=devices, user=current_user, defaults=DEFAULT_CONFIG)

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
    identifier = (device_id or "").strip()
    if not identifier:
        flash("Brak ID urządzenia.", "danger")
        return redirect(url_for("dashboard_page"))

    result = firebase_client.claim_device(identifier, current_user.id)

    if result["ok"]:
        # Zapisz przyjazną nazwę
        claimed_id = result.get("device_id") or device_id
        try:
            firebase_client._db.collection("devices").document(claimed_id).update({"name": dev_name})
        except Exception:
            pass
        if mqtt_client_ref:
            subscribe_device_topics(mqtt_client_ref, claimed_id)
        if result.get("previous_owner_id") and result.get("previous_owner_id") != current_user.id:
            flash(
                f'Urządzenie "{dev_name}" było przypisane do innego konta i zostało przeniesione.',
                "warning",
            )
        else:
            flash(f'Urządzenie "{dev_name}" dodane pomyślnie.', "success")
    else:
        err = result.get("error", "unknown_error")
        if err == "device_not_found":
            flash("Nie znaleziono urządzenia o podanym MAC. Upewnij się, że jest zarejestrowane.", "danger")
        else:
            flash(f"Błąd dodawania: {err}", "danger")

    return redirect(url_for("dashboard_page"))

@app.route("/device/settings/<device_id>", methods=["POST"])
@login_required
def update_settings(device_id):
    owner_id = firebase_client.resolve_owner_id(device_id)
    if not owner_id or owner_id != current_user.id:
        flash("Brak dostępu do tego urządzenia.", "danger")
        return redirect(url_for("dashboard_page"))
    try:
        config = {
            "soil_min": int(request.form.get("soil_min", DEFAULT_CONFIG["soil_min"])),
            "soil_max": int(request.form.get("soil_max", DEFAULT_CONFIG["soil_max"])),
            "pump_duration": int(request.form.get("pump_duration", DEFAULT_CONFIG["pump_duration"])),
            "photo_hour": int(request.form.get("photo_hour", DEFAULT_CONFIG["photo_hour"])),
            "water_min_alert": int(request.form.get("water_min_alert", DEFAULT_CONFIG["water_min_alert"])),
        }
        errors = []
        if not (0 <= config["soil_min"] <= 100):
            errors.append("Wilgotność gleby (min) musi być w zakresie 0–100.")
        if not (0 <= config["soil_max"] <= 100):
            errors.append("Wilgotność gleby (max) musi być w zakresie 0–100.")
        if config["soil_max"] <= config["soil_min"]:
            errors.append("Wilgotność gleby: max musi być większe od min.")
        if not (0 <= config["water_min_alert"] <= 99):
            errors.append("Alarm wody musi być w zakresie 0–99.")
        if not (0 <= config["photo_hour"] <= 23):
            errors.append("Godzina zdjęcia musi być w zakresie 0–23.")
        if config["pump_duration"] <= 0:
            errors.append("Czas pompy musi być większy od 0.")
        if errors:
            for err in errors:
                flash(err, "danger")
            return redirect(url_for("dashboard_page"))

        if mqtt_client_ref:
            mqtt_device_id = device_id
            normalized = _normalize_mac_id(device_id)
            if normalized and device_id == normalized and ":" in settings.device_token:
                mqtt_device_id = _format_mac_colon(normalized)

            water_max_threshold = min(config["water_min_alert"] + DEFAULT_WATER_MAX_DELTA, 100)
            if water_max_threshold <= config["water_min_alert"]:
                flash("Alarm wody: wartość max musi być większa od min.", "danger")
                return redirect(url_for("dashboard_page"))

            mqtt_payload = {
                "soil_min_threshold": config["soil_min"],
                "soil_max_threshold": config["soil_max"],
                "water_min_threshold": config["water_min_alert"],
                "water_max_threshold": water_max_threshold,
                "photo_hour": config["photo_hour"],
            }
            if config.get("pump_duration"):
                mqtt_payload["pump_max_seconds"] = config["pump_duration"]

            publish_config(mqtt_client_ref, mqtt_device_id, mqtt_payload)
            flash("Ustawienia wysłane do urządzenia.", "success")
        else:
            flash("Błąd połączenia MQTT - ustawienia zapisane tylko w bazie.", "warning")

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
    device_photos = firebase_client.list_device_uploads(
        current_user.id,
        device_id,
        limit=200,
    )

    if not device_photos:
        try:
            all_files = os.listdir(settings.captures_dir)
        except FileNotFoundError:
            all_files = []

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

@app.route("/api/tz", methods=["GET"])
def api_timezone():
    return jsonify({"tz": TZ_VALUE})

@app.route("/api/claim-device", methods=["POST"])
@login_required
def claim_device_api():
    payload = request.get_json(silent=True)
    if not payload:
        return jsonify({"ok": False, "error": "invalid_payload"}), 400

    identifier = payload.get("mac") or payload.get("device_id")

    if not identifier:
        return jsonify({"ok": False, "error": "missing_device_id"}), 400

    result = firebase_client.claim_device(identifier, current_user.id)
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
    _start_services()

    socketio.run(
        app,
        host=settings.server_host,
        port=settings.server_port,
        debug=settings.debug,
        allow_unsafe_werkzeug=True,
    )
