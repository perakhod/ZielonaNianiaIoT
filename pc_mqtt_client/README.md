# PC MQTT Client / Server

## Struktura
- `backend/` – serwer Flask + SocketIO + Firebase
- `frontend/` – miejsce na frontend (np. React/Vite)
- `client.py` – lokalny klient MQTT (debug/legacy)

## Backend (serwer)
1. Utwórz i aktywuj venv: `python -m venv .venv && source .venv/bin/activate` (Windows: `\.venv\Scripts\activate`)
2. Zainstaluj zależności: `pip install -r backend/requirements.txt`
3. Ustaw zmienne środowiskowe (opcjonalnie):
   - `MQTT_HOST`, `MQTT_PORT`, `MQTT_USER`, `MQTT_PASS`, `DEVICE_TOKEN`
   - `FIREBASE_CREDENTIALS`, `FIREBASE_DB_URL`
4. Uruchom: `python backend/app.py`

## Client (opcjonalnie)
1. Utwórz i aktywuj venv: `python -m venv .venv && source .venv/bin/activate` (Windows: `\.venv\Scripts\activate`)
2. Zainstaluj zależności: `pip install -r requirements.txt`
3. W pliku `client.py` ustaw `BROKER_HOST`/`BROKER_PORT` oraz ewentualnie `MQTT_USER`/`MQTT_PASS`.
4. Uruchom: `python client.py`
