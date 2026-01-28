document.addEventListener("DOMContentLoaded", () => {
    const socket = io();

    // Elementy DOM
    const els = {
        logs: document.getElementById("logs")
    };

    // Konfiguracja wykresów (Chart.js)
    const chartConfig = (label, color, bgColor) => ({
        type: 'line',
        data: {
            labels: [],
            datasets: [{
                label: label,
                data: [],
                borderColor: color,
                backgroundColor: bgColor,
                tension: 0.4,
                fill: true,
                pointRadius: 0,
                pointHitRadius: 10
            }]
        },
        options: {
            responsive: true,
            plugins: { legend: { display: false } },
            scales: {
                x: { display: false },
                y: { beginAtZero: false, grid: { borderDash: [5, 5] } }
            }
        }
    });

    const deviceCharts = {};
    const deviceTelemetry = {};

    document.querySelectorAll("[data-device-id]").forEach((pane) => {
        const deviceId = pane.getAttribute("data-device-id");
        if (!deviceId) return;

        const ctxSoil = document.getElementById(`chart-soil-${deviceId}`)?.getContext("2d");
        const ctxEnv = document.getElementById(`chart-env-${deviceId}`)?.getContext("2d");

        const charts = {};
        if (ctxSoil) {
            charts.soil = new Chart(ctxSoil, chartConfig("Wilgotność Gleby", "#4CAF50", "rgba(76, 175, 80, 0.2)"));
        }
        if (ctxEnv) {
            charts.env = new Chart(ctxEnv, {
                type: 'line',
                data: {
                    labels: [],
                    datasets: [
                        { label: 'Temp', borderColor: '#FF69B4', data: [], tension: 0.4, yAxisID: 'y' },
                        { label: 'Wilg', borderColor: '#2196F3', data: [], tension: 0.4, yAxisID: 'y1' }
                    ]
                },
                options: {
                    responsive: true,
                    interaction: { mode: 'index', intersect: false },
                    scales: {
                        x: { display: false },
                        y: { type: 'linear', display: true, position: 'left' },
                        y1: { type: 'linear', display: true, position: 'right', grid: { drawOnChartArea: false } }
                    }
                }
            });
        }
        deviceCharts[deviceId] = charts;
    });

    // Pomocnicza funkcja do aktualizacji wykresu
    function updateChart(chart, label, dataPoints) {
        if (!chart) return;
        
        // Jeśli przekazano tablicę danych (np. [temp, hum])
        if (Array.isArray(dataPoints)) {
            chart.data.labels.push(label);
            dataPoints.forEach((val, idx) => {
                if(chart.data.datasets[idx]) chart.data.datasets[idx].data.push(val);
            });
        } else {
            // Pojedyncza wartość
            chart.data.labels.push(label);
            chart.data.datasets[0].data.push(dataPoints);
        }

        // Limit punktów na wykresie
        if (chart.data.labels.length > 20) {
            chart.data.labels.shift();
            chart.data.datasets.forEach(ds => ds.data.shift());
        }
        chart.update();
    }

    // Obsługa Socket.IO
    socket.on("connect", () => {
        console.log("Connected to server");
        if(els.logs) els.logs.innerText = "Połączono z serwerem...";
    });

    socket.on("mqtt_message", (msg) => {
        // Logika parowania wiadomości MQTT
        if (!msg || !msg.parsed) return;
        const data = msg.parsed;
        const topic = msg.topic;
        const deviceId = msg.device_id;
        const now = new Date().toLocaleTimeString();

        // Jeśli to telemetria
        if (topic.includes("telemetry") && !topic.includes("camera")) {
            // Aktualizacja kafelków
            if (deviceId) {
                const soilEl = document.getElementById(`soil-${deviceId}`);
                const waterEl = document.getElementById(`water-${deviceId}`);
                const value = typeof data.value === "number" ? data.value : null;
                if (value !== null) {
                    if (topic.endsWith("/telemetry/soil_moisture") && soilEl) {
                        soilEl.innerText = value.toFixed(0) + "%";
                    }
                    if (topic.endsWith("/telemetry/water_level") && waterEl) {
                        waterEl.innerText = value.toFixed(0) + "%";
                    }
                }
            }

            // Aktualizacja Wykresów
            if (deviceId && deviceCharts[deviceId]) {
                const value = typeof data.value === "number" ? data.value : null;
                const state = deviceTelemetry[deviceId] || { temp: null, humidity: null };

                if (value !== null) {
                    if (topic.endsWith("/telemetry/soil_moisture")) {
                        updateChart(deviceCharts[deviceId].soil, now, value);
                    } else if (topic.endsWith("/telemetry/temperature")) {
                        state.temp = value;
                    } else if (topic.endsWith("/telemetry/humidity_air")) {
                        state.humidity = value;
                    }
                }

                if (state.temp !== null && state.humidity !== null) {
                    updateChart(deviceCharts[deviceId].env, now, [state.temp, state.humidity]);
                }
                deviceTelemetry[deviceId] = state;
            }
        }
    });

    socket.on("camera_capture", (capture) => {
        if (capture && capture.filename && capture.device_id) {
            const img = document.getElementById(`img-${capture.device_id}`);
            if (img) {
                img.src = `/captures/${capture.filename}?t=${new Date().getTime()}`;
            }
        }
    });

    async function readDeviceIdFromBle() {
        const statusEl = document.getElementById("ble-device-id-status");
        const inputEl = document.getElementById("device-id-input");
        if (!inputEl) return;

        if (!navigator.bluetooth) {
            if (statusEl) statusEl.innerText = "Web Bluetooth niedostępne w tej przeglądarce.";
            alert("Twoja przeglądarka nie obsługuje Web Bluetooth (użyj Chrome/Edge na HTTPS).");
            return;
        }

        try {
            if (statusEl) statusEl.innerText = "Łączenie z urządzeniem...";

            const device = await navigator.bluetooth.requestDevice({
                filters: [{ services: [0xFFF0] }],
                optionalServices: [0xFFF0]
            });

            const server = await device.gatt.connect();
            const service = await server.getPrimaryService(0xFFF0);
            const characteristic = await service.getCharacteristic(0xFFF4);
            const value = await characteristic.readValue();

            const decoder = new TextDecoder("utf-8");
            const mac = decoder.decode(value.buffer).trim();
            if (!mac) {
                throw new Error("Pusta wartość MAC");
            }

            inputEl.value = mac;
            if (statusEl) statusEl.innerText = `Odczytano MAC: ${mac}`;
        } catch (err) {
            if (statusEl) statusEl.innerText = "Błąd odczytu MAC przez BLE.";
            alert(`Nie udało się odczytać MAC: ${err.message || err}`);
        }
    }

    const bleBtn = document.getElementById("btn-ble-device-id");
    if (bleBtn) {
        bleBtn.addEventListener("click", readDeviceIdFromBle);
    }

    // Expose command sender for inline onclick handlers in templates.
    window.sendCommand = (deviceId, command, extra = {}) => {
        if (!deviceId || !command) return;
        const requestId = `${Date.now()}-${Math.random().toString(16).slice(2)}`;
        const payload = { command, request_id: requestId, ...extra };
        if (command === "pump" && !payload.state) {
            payload.state = "on";
        }
        socket.emit("send_command", { device_id: deviceId, payload });
    };
}); 
