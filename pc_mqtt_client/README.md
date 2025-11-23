1. Utwórz i aktywuj venv: `python -m venv .venv && source .venv/bin/activate` (Windows: `.\.venv\Scripts\activate`)
2. Zainstaluj zależności: `pip install -r requirements.txt`
3. W pliku `client.py` ustaw `BROKER_HOST`/`BROKER_PORT` oraz ewentualnie `MQTT_USER`/`MQTT_PASS`; dla TLS odkomentuj blok `tls_set` i użyj portu 8883.
4. Uruchom: `python client.py`
