# Backend

## Struktura
- `app.py` – serwer Flask + SocketIO + Firebase
- `tools/` – narzędzia developerskie (np. lokalny klient MQTT)

## Backend (serwer)
1. Utwórz i aktywuj venv: `python -m venv .venv && source .venv/bin/activate` (Windows: `\.venv\Scripts\activate`)
2. Zainstaluj zależności: `pip install -r requirements.txt`
3. Ustaw zmienne środowiskowe (opcjonalnie):
   - `MQTT_HOST`, `MQTT_PORT`, `MQTT_USER`, `MQTT_PASS`, `DEVICE_TOKEN`
   - `FIREBASE_CREDENTIALS`, `FIREBASE_STORAGE_BUCKET`
4. Uruchom: `python app.py`

## Client (opcjonalnie, debug)
1. Utwórz i aktywuj venv: `python -m venv .venv && source .venv/bin/activate` (Windows: `\.venv\Scripts\activate`)
2. Zainstaluj zależności: `pip install -r tools/requirements.txt`
3. W pliku `tools/client.py` ustaw `BROKER_HOST`/`BROKER_PORT` oraz ewentualnie `MQTT_USER`/`MQTT_PASS`.
4. Uruchom: `python tools/client.py`
