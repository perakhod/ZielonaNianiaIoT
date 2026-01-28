document.addEventListener("DOMContentLoaded", () => {
    const socket = io();

    // Kolory wykresów
    const COLORS = {
        soil: { border: '#4CAF50', bg: 'rgba(76, 175, 80, 0.1)' },
        water: { border: '#2196F3', bg: 'rgba(33, 150, 243, 0.1)' },
        temp: { border: '#FF9800', bg: 'rgba(255, 152, 0, 0)' },
        hum: { border: '#00BCD4', bg: 'rgba(0, 188, 212, 0)' },
        light: { border: '#FFC107', bg: 'rgba(255, 193, 7, 0)' }
    };

    const deviceCharts = {};

    // Inicjalizacja dla każdego urządzenia
    document.querySelectorAll("[data-device-id]").forEach((pane) => {
        const deviceId = pane.getAttribute("data-device-id");
        if (!deviceId) return;

        // 1. Inicjalizacja Wykresu (Combined Chart)
        const ctx = document.getElementById(`chart-main-${deviceId}`)?.getContext("2d");
        if (ctx) {
            deviceCharts[deviceId] = new Chart(ctx, {
                type: 'line',
                data: {
                    labels: [],
                    datasets: [
                        {
                            label: 'Gleba (%)',
                            borderColor: COLORS.soil.border,
                            backgroundColor: COLORS.soil.bg,
                            data: [],
                            yAxisID: 'y_percent',
                            fill: true,
                            tension: 0.4
                        },
                        {
                            label: 'Temp (°C)',
                            borderColor: COLORS.temp.border,
                            data: [],
                            yAxisID: 'y_temp',
                            borderDash: [5, 5],
                            pointRadius: 0
                        },
                        {
                            label: 'Światło (lx)',
                            borderColor: COLORS.light.border,
                            data: [],
                            yAxisID: 'y_light',
                            hidden: true // Domyślnie ukryte, żeby nie zaśmiecać
                        }
                    ]
                },
                options: {
                    responsive: true,
                    interaction: { mode: 'index', intersect: false },
                    scales: {
                        x: { display: false },
                        y_percent: {
                            type: 'linear', display: true, position: 'left', min: 0, max: 100,
                            grid: { color: '#f0f0f0' }
                        },
                        y_temp: {
                            type: 'linear', display: false, position: 'right', min: 0, max: 50
                        },
                        y_light: {
                            type: 'linear', display: false, position: 'right', min: 0
                        }
                    },
                    plugins: {
                        legend: { position: 'top', labels: { usePointStyle: true, boxWidth: 8 } }
                    }
                }
            });
        }

        // 2. Ładowanie Galerii (Symulacja pobierania z API)
        loadGallery(deviceId);
    });

    // Funkcja aktualizacji wykresu
    function updateChart(chart, label, dataMap) {
        if (!chart) return;

        chart.data.labels.push(label);

        // Mapowanie danych do datasetów po labelu
        chart.data.datasets.forEach((dataset) => {
            if (dataset.label.includes('Gleba') && dataMap.soil !== undefined) dataset.data.push(dataMap.soil);
            if (dataset.label.includes('Temp') && dataMap.temp !== undefined) dataset.data.push(dataMap.temp);
            if (dataset.label.includes('Światło') && dataMap.light !== undefined) dataset.data.push(dataMap.light);
        });

        // Limit punktów
        if (chart.data.labels.length > 30) {
            chart.data.labels.shift();
            chart.data.datasets.forEach(ds => ds.data.shift());
        }
        chart.update();
    }

    // Obsługa Socket.IO
    socket.on("mqtt_message", (msg) => {
        if (!msg || !msg.parsed) return;
        const data = msg.parsed;
        const topic = msg.topic;
        const deviceId = msg.device_id;
        const now = new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });

        // Obsługa Telemetrii
        if (topic.includes("telemetry") && deviceId) {
            const val = typeof data.value === "number" ? data.value : null;
            if (val === null) return;

            // Aktualizacja UI (Kafle)
            if (topic.endsWith("soil_moisture")) {
                const el = document.getElementById(`soil-${deviceId}`);
                const card = document.getElementById(`card-soil-${deviceId}`);
                if (el) el.innerText = val.toFixed(0) + "%";
                // Alarm wizualny
                if (card && val < 30) card.classList.add('alert-state');
                else if (card) card.classList.remove('alert-state');

                if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], now, { soil: val });
            }
            else if (topic.endsWith("water_level")) {
                const el = document.getElementById(`water-${deviceId}`);
                if (el) el.innerText = val.toFixed(0) + "%";
            }
            else if (topic.endsWith("temperature")) {
                const el = document.getElementById(`temp-${deviceId}`);
                if (el) el.innerText = val.toFixed(1) + "°C";
                if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], now, { temp: val });
            }
            else if (topic.endsWith("humidity_air")) {
                const el = document.getElementById(`hum-${deviceId}`);
                if (el) el.innerText = val.toFixed(0) + "%";
            }
            else if (topic.endsWith("illuminance")) {
                const el = document.getElementById(`light-${deviceId}`);
                if (el) el.innerText = val.toFixed(0) + " lx";
                if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], now, { light: val });
            }
        }
    });

    socket.on("camera_capture", (capture) => {
        if (capture && capture.filename && capture.device_id) {
            const img = document.getElementById(`img-${capture.device_id}`);
            if (img) {
                // Dodajemy timestamp, żeby uniknąć cache'owania
                img.src = `/captures/${capture.filename}?t=${new Date().getTime()}`;
                img.classList.add("animate__animated", "animate__flash");

                // Odśwież pasek galerii
                loadGallery(capture.device_id);
            }
        }
    });

    // Funkcja pomocnicza: Pobieranie galerii (dostosowana do obecnego backendu)
    async function loadGallery(deviceId) {
        const strip = document.getElementById(`gallery-strip-${deviceId}`);
        if (!strip) return;

        try {
            // Hackathon mode: pobieramy stronę galerii i wyciągamy z niej obrazki
            const response = await fetch(`/gallery/${deviceId}`);
            const html = await response.text();
            const parser = new DOMParser();
            const doc = parser.parseFromString(html, 'text/html');
            const images = doc.querySelectorAll('.gallery-card img');

            strip.innerHTML = '';

            if (images.length === 0) {
                strip.innerHTML = '<small class="text-muted p-2">Brak zdjęć w historii</small>';
                return;
            }

            // Bierzemy 6 ostatnich zdjęć
            for (let i = 0; i < Math.min(images.length, 6); i++) {
                const src = images[i].src;
                const thumb = document.createElement('img');
                thumb.src = src;
                thumb.className = 'gallery-thumb';
                thumb.onclick = () => {
                    const mainImg = document.getElementById(`img-${deviceId}`);
                    if (mainImg) mainImg.src = src;
                };
                strip.appendChild(thumb);
            }

        } catch (e) {
            console.error("Nie udało się załadować galerii", e);
        }
    }

    // Globalna funkcja wysyłania komend
    window.sendCommand = (deviceId, command, extra = {}) => {
        const payload = { command, request_id: `${Date.now()}`, ...extra };
        socket.emit("send_command", { device_id: deviceId, payload });
    };

    // ============================
    // BLE: auto-odczyt MAC -> input
    // ============================

    const btnBle = document.getElementById("btn-ble-device-id");
    const inputDeviceId = document.getElementById("device-id-input");

    function normalizeMac(raw) {
        if (!raw) return null;
        const hex = String(raw).replace(/[^0-9a-fA-F]/g, "").toUpperCase();
        if (hex.length !== 12) return null;
        return hex; // "AABBCCDDEEFF"
    }

    function bytesToHex(bytes) {
        return [...bytes].map(b => b.toString(16).padStart(2, "0")).join("").toUpperCase();
    }

    async function readMacFromBle() {
        if (!btnBle || !inputDeviceId) return;

        // UUID-y bierzemy z HTML (data-*)
        const serviceUuid = btnBle.getAttribute("data-ble-service-uuid");
        const macCharUuid = btnBle.getAttribute("data-ble-mac-char-uuid");

        if (!serviceUuid || !macCharUuid) {
            alert("Brak UUID w HTML (data-ble-service-uuid / data-ble-mac-char-uuid). Uzupełnij w dashboard.html.");
            return;
        }

        if (!navigator.bluetooth) {
            alert("Web Bluetooth niedostępny. Użyj Chrome/Edge i HTTPS albo localhost.");
            return;
        }

        btnBle.disabled = true;
        const prevHtml = btnBle.innerHTML;
        btnBle.innerHTML = '<i class="fas fa-spinner fa-spin"></i>';

        try {
            const device = await navigator.bluetooth.requestDevice({
                optionalServices: [serviceUuid],
                acceptAllDevices: true
                // Możesz zawęzić:
                // filters: [{ namePrefix: "Zielona" }],
            });

            const server = await device.gatt.connect();
            const service = await server.getPrimaryService(serviceUuid);
            const ch = await service.getCharacteristic(macCharUuid);

            const value = await ch.readValue();

            let mac = null;

            // 1) Spróbuj jako tekst UTF-8
            try {
                const text = new TextDecoder("utf-8").decode(value.buffer).trim();
                mac = normalizeMac(text);
            } catch (_) {}

            // 2) Spróbuj jako 6 bajtów
            if (!mac) {
                const bytes = new Uint8Array(value.buffer);
                const six = bytes.length >= 6 ? bytes.slice(0, 6) : bytes;
                mac = normalizeMac(bytesToHex(six));
            }

            if (!mac) {
                alert("Nie udało się odczytać MAC z charakterystyki. Sprawdź format danych w firmware.");
                return;
            }

            inputDeviceId.value = mac;
            inputDeviceId.dispatchEvent(new Event("input", { bubbles: true }));

            // Opcjonalnie: rozłącz
            try { device.gatt.disconnect(); } catch (_) {}
        } catch (err) {
            console.error("BLE error:", err);
            alert("Błąd BLE: " + (err?.message || err));
        } finally {
            btnBle.disabled = false;
            btnBle.innerHTML = prevHtml;
        }
    }

    if (btnBle) {
        btnBle.addEventListener("click", readMacFromBle);
    }
});
