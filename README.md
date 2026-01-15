## Zielona Niania

Projekt inteligentnej opiekunki dla roślin doniczkowych.

Autorzy: Anna Moroń, Katsiaryna Naumovich, Zuzanna Pawłowska, Anton Perakhod

#### Projekt

Przygotowywujemy projekt urządzenia IoT, bazującego na płytce ESP32.

Urządzenie będzie wyposażone w: kamerę, czujnik wilgotności gleby, czujnik odległości (do określania poziomu wody w zbiorniku), pompkę perystaltyczną oraz buzzer.

#### Aktualny postęp prac

Aktualnie zaimplementowano połączenie płytki z wifi, pozwalające na pobranie pobieranie danych z przykładowego serwera http. Dodatkowo w przypadku rozłączenia się płytki z wifi sygnalizujemy to miganiem diody LED.

#### MQTT (Mosquitto)

Przykładowa konfiguracja ACL i hasła: `docs/mosquitto.md`.
