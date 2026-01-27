import json
import os
import threading
from typing import Any, Dict

import paho.mqtt.client as mqtt
from flask import Flask, jsonify
from flask_socketio import SocketIO

import firebase_admin
from firebase_admin import credentials, db


BROKER_HOST = os.getenv("MQTT_HOST", "10.49.161.171")
BROKER_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_USER = os.getenv("MQTT_USER", "b4ad95e3decba61fb2f13bdd7f360fff7ce009e833eece72ba4587c59812cee6")
MQTT_PASS = os.getenv("MQTT_PASS", "iot2026")
DEVICE_TOKEN = os.getenv("DEVICE_TOKEN", "cdcf7c4a217ddcbf25f962343196d5cb")

MQTT_TOPIC_BASE = f"devices/{DEVICE_TOKEN}"
TOPICS = [
    (f"{MQTT_TOPIC_BASE}/telemetry/#", 1),
    (f"{MQTT_TOPIC_BASE}/telemetry/camera/chunk", 1),
    (f"{MQTT_TOPIC_BASE}/command", 1),
    (f"{MQTT_TOPIC_BASE}/config", 1),
    (f"{MQTT_TOPIC_BASE}/ack", 1),
]

FIREBASE_CREDENTIALS = os.getenv("FIREBASE_CREDENTIALS", "firebase-service-account.json")
FIREBASE_DB_URL = os.getenv("FIREBASE_DB_URL", "")

app = Flask(__name__)
socketio = SocketIO(app, cors_allowed_origins="*", async_mode="threading")

mqtt_client: mqtt.Client | None = None
firebase_ready = False


def init_firebase() -> None:
    global firebase_ready
    if firebase_admin._apps:
        firebase_ready = True
        return
    if not os.path.exists(FIREBASE_CREDENTIALS):
        return
    cred = credentials.Certificate(FIREBASE_CREDENTIALS)
    options: Dict[str, Any] = {}
    if FIREBASE_DB_URL:
        options["databaseURL"] = FIREBASE_DB_URL
    if options:
        firebase_admin.initialize_app(cred, options)
    else:
        firebase_admin.initialize_app(cred)
    firebase_ready = True


def publish_to_firebase(message: Dict[str, Any]) -> None:
    if not firebase_ready or not FIREBASE_DB_URL:
        return
    try:
        db.reference("mqtt").push(message)
    except Exception:
        return


def handle_connect(client: mqtt.Client, userdata: Any, flags: Dict[str, Any], rc: int) -> None:
    for topic, qos in TOPICS:
        client.subscribe(topic, qos)


def handle_message(client: mqtt.Client, userdata: Any, msg: mqtt.MQTTMessage) -> None:
    payload = msg.payload.decode("utf-8", errors="replace")
    data = {"topic": msg.topic, "payload": payload}
    socketio.emit("mqtt_message", data)
    publish_to_firebase(data)


def start_mqtt() -> mqtt.Client:
    client = mqtt.Client()
    if MQTT_USER:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.on_connect = handle_connect
    client.on_message = handle_message
    client.connect(BROKER_HOST, BROKER_PORT, 60)
    thread = threading.Thread(target=client.loop_forever, daemon=True)
    thread.start()
    return client


@app.route("/healthz", methods=["GET"])
def healthz():
    return jsonify({"status": "ok"})


@socketio.on("connect")
def socket_connected():
    socketio.emit("server_ready", {"status": "ok"})


if __name__ == "__main__":
    init_firebase()
    mqtt_client = start_mqtt()
    socketio.run(app, host="0.0.0.0", port=5000, debug=True)
