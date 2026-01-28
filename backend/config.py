from __future__ import annotations

from dataclasses import dataclass
import os

ENV_PATH = os.getenv("ENV_PATH", ".env")

def _load_dotenv() -> None:
    if not os.path.exists(ENV_PATH):
        return
    try:
        from dotenv import load_dotenv
    except Exception:
        return
    load_dotenv(ENV_PATH)

def _env_bool(name: str, default: bool = False) -> bool:
    value = os.getenv(name)
    if value is None:
        return default
    return value.strip().lower() in {"1", "true", "yes", "y", "on"}

def _env_int(name: str, default: int) -> int:
    value = os.getenv(name)
    if value is None:
        return default
    try:
        return int(value)
    except ValueError:
        return default

@dataclass(frozen=True)
class Settings:
    mqtt_host: str
    mqtt_port: int
    mqtt_user: str
    mqtt_pass: str
    device_token: str

    firebase_credentials: str
    firebase_storage_bucket: str
    firebase_web_api_key: str

    socketio_cors_origins: str
    server_host: str
    server_port: int
    debug: bool
    captures_dir: str

def get_settings() -> Settings:
    _load_dotenv()

    default_captures = os.path.join(os.path.dirname(__file__), "captures")

    return Settings(
        mqtt_host=os.getenv("MQTT_HOST", "127.0.0.1"),
        mqtt_port=_env_int("MQTT_PORT", 1883),
        mqtt_user=os.getenv("MQTT_USER", "b4ad95e3decba61fb2f13bdd7f360fff7ce009e833eece72ba4587c59812cee6"),
        mqtt_pass=os.getenv("MQTT_PASS", "iot2026"),
        device_token=os.getenv("DEVICE_TOKEN", "cdcf7c4a217ddcbf25f962343196d5cb"),
        
        firebase_credentials=os.getenv("FIREBASE_CREDENTIALS", "firebase-service-account.json"),
        firebase_storage_bucket=os.getenv("FIREBASE_STORAGE_BUCKET", ""),
        firebase_web_api_key=os.getenv("FIREBASE_WEB_API_KEY", "AIzaSyBUR6W4s_rqBzxezydzx8c6Jov_0HOnsiQ"),

        socketio_cors_origins=os.getenv("SOCKETIO_CORS_ORIGINS", "*"),
        server_host=os.getenv("SERVER_HOST", "0.0.0.0"),
        server_port=_env_int("SERVER_PORT", 5000),
        debug=_env_bool("DEBUG", False),
        captures_dir=os.getenv("CAPTURES_DIR", default_captures),
    )