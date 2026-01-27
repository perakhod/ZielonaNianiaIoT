document.addEventListener("DOMContentLoaded", () => {
    const socket = io();

    // Elementy DOM
    const els = {
        temp: document.getElementById("val-temp"),
        hum: document.getElementById("val-hum"),
        soil: document.getElementById("val-soil"),
        light: document.getElementById("val-light"),
        lastSeen: document.getElementById("last-seen"),
        logs: document.getElementById("logs"),
        camImg: document.getElementById("camera-stream"),
        btnPump: document.getElementById("btn-pump")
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

    const ctxSoil = document.getElementById("chart-soil")?.getContext("2d");
    const ctxEnv = document.getElementById("chart-env")?.getContext("2d");

    let chartSoil, chartEnv;

    if (ctxSoil) {
        chartSoil = new Chart(ctxSoil, chartConfig("Wilgotność Gleby", "#4CAF50", "rgba(76, 175, 80, 0.2)"));
    }
    if (ctxEnv) {
        chartEnv = new Chart(ctxEnv, {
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
        const now = new Date().toLocaleTimeString();

        // Jeśli to telemetria
        if (topic.includes("telemetry") && !topic.includes("camera")) {
            if (els.lastSeen) els.lastSeen.innerText = now;
            
            // Aktualizacja kafelków
            if (data.temp !== undefined && els.temp) els.temp.innerText = data.temp.toFixed(1);
            if (data.humidity !== undefined && els.hum) els.hum.innerText = data.humidity.toFixed(0);
            if (data.soil !== undefined && els.soil) els.soil.innerText = data.soil.toFixed(0);
            if (data.light !== undefined && els.light) els.light.innerText = data.light.toFixed(0);

            // Aktualizacja Wykresów
            if (data.soil !== undefined) updateChart(chartSoil, now, data.soil);
            if (data.temp !== undefined && data.humidity !== undefined) {
                updateChart(chartEnv, now, [data.temp, data.humidity]);
            }
        }
    });

    socket.on("camera_capture", (capture) => {
        if (capture && capture.filename && els.camImg) {
            // Dodajemy losowy parametr, żeby ominąć cache przeglądarki
            els.camImg.src = `/captures/${capture.filename}?t=${new Date().getTime()}`;
        }
    });

    // Obsługa przycisku pompy
    if (els.btnPump) {
        els.btnPump.addEventListener("click", () => {
            const deviceId = "test_device"; // Tutaj w przyszłości dynamiczne ID
            
            // Animacja przycisku
            const originalText = els.btnPump.innerHTML;
            els.btnPump.innerHTML = '<i class="fas fa-spinner fa-spin"></i> Podlewam...';
            els.btnPump.disabled = true;

            socket.emit("send_command", {
                device_id: deviceId, // To musi pasować do Twojego device_token w config.py lub być pobierane dynamicznie
                payload: { command: "pump", state: "on", duration: 3 }
            });

            // Reset przycisku po 3 sekundach
            setTimeout(() => {
                els.btnPump.innerHTML = originalText;
                els.btnPump.disabled = false;
            }, 3000);
        });
    }
    
    // Obsługa przycisku zdjęcia
    const btnSnapshot = document.getElementById("btn-snapshot");
    if (btnSnapshot) {
        btnSnapshot.addEventListener("click", () => {
             socket.emit("send_command", {
                device_id: "test_device", 
                payload: { command: "camera_snapshot" }
            });
            alert("Wysłano żądanie zdjęcia!");
        });
    }
});