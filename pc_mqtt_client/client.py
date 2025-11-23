import json
import signal
import sys
import time
from typing import Any, Dict

import paho.mqtt.client as mqtt

# Parametry połączenia z brokerem -> do ustawienia
BROKER_HOST = "192.168.71.171"
BROKER_PORT = 1883               # 8883 dla TLS
MQTT_USER = None 
MQTT_PASS = None

TOPICS = [
    ("users/+/devices/+/telemetry/#", 1),
    ("users/+/devices/+/command", 1),
    ("users/+/devices/+/status/#", 1),
    ("users/+/devices/+/config", 1),
]

def on_connect(client: mqtt.Client, userdata, flags, rc, properties=None):
    ok = rc == 0 or (hasattr(rc, "is_failure") and not rc.is_failure())
    if ok:
        print("Connected OK")
        for topic, qos in TOPICS:
            client.subscribe(topic, qos=qos)
            print(f"Subscribed to {topic} (QoS {qos})")
    else:
        print(f"Bad connection, rc={rc}")

def on_disconnect(client: mqtt.Client, userdata, flags, rc=0, properties=None):
    print(f"Disconnected (rc={rc})")


def on_message(client: mqtt.Client, userdata: Dict[str, Any], msg: mqtt.MQTTMessage):
    topic = msg.topic
    payload = msg.payload.decode("utf-8", errors="replace")
    print(f"\n[{topic}] {payload}")
    try:
        parsed = json.loads(payload)
        print(f"   JSON: {json.dumps(parsed, indent=2)}")
    except json.JSONDecodeError:
        pass

def install_signal_handlers(client: mqtt.Client):
    def handler(sig, frame):
        print("Stopping...")
        client.disconnect()
        client.loop_stop()
        sys.exit(0)
    signal.signal(signal.SIGINT, handler)
    signal.signal(signal.SIGTERM, handler)

def main():
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    if MQTT_USER and MQTT_PASS:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.on_connect = on_connect
    client.on_message = on_message
    client.on_disconnect = on_disconnect

    # TLS (mqtts://)
    # import ssl
    # client.tls_set(ca_certs="ca.crt", certfile=None, keyfile=None,
    #                tls_version=ssl.PROTOCOL_TLS_CLIENT)

    install_signal_handlers(client)
    client.connect(BROKER_HOST, BROKER_PORT, keepalive=60)
    client.loop_start()

    while True:
        time.sleep(1)

if __name__ == "__main__":
    main()
