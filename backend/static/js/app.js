document.addEventListener("DOMContentLoaded", () => {
  // ---------- Socket.IO ----------
  const socket = io({
    transports: ["websocket", "polling"],
    withCredentials: true,
  });

  socket.on("connect", () => console.log("[socket] connected:", socket.id));
  socket.on("connect_error", (e) => console.error("[socket] connect_error:", e));
  socket.on("disconnect", (reason) => console.warn("[socket] disconnected:", reason));
  socket.on("server_ready", (m) => console.log("[socket] server_ready:", m));

  // ---------- Chart Storage ----------
  const deviceCharts = {};

  // ---------- Helpers ----------
  function safeText(id, value) {
    const el = document.getElementById(id);
    if (el) el.innerText = value;
  }

  function nowLabel() {
    return new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  }

  function updateChart(chart, label, dataMap) {
    if (!chart) return;

    // Dodaj nową etykietę czasu
    chart.data.labels.push(label);

    // Aktualizuj datasety
    chart.data.datasets.forEach((dataset) => {
      if (dataset.label.includes("Gleba") && dataMap.soil !== undefined) {
        dataset.data.push(dataMap.soil);
      }
      if (dataset.label.includes("Temp") && dataMap.temp !== undefined) {
        dataset.data.push(dataMap.temp);
      }
      if (dataset.label.includes("Światło") && dataMap.light !== undefined) {
        dataset.data.push(dataMap.light);
      }
    });

    // Utrzymuj historię max 30 punktów (przesuwanie okna)
    if (chart.data.labels.length > 30) {
      chart.data.labels.shift();
      chart.data.datasets.forEach((ds) => ds.data.shift());
    }

    chart.update("none"); // "none" zapobiega pełnej animacji przy każdym punkcie
  }

  // ---------- Init Charts (Modern Gradient Look) ----------
  document.querySelectorAll("[data-device-id]").forEach((pane) => {
    const deviceId = pane.getAttribute("data-device-id");
    if (!deviceId) return;

    const canvas = document.getElementById(`chart-main-${deviceId}`);
    const ctx = canvas?.getContext("2d");

    if (ctx && window.Chart) {
      try {
        // Tworzenie gradientu dla wilgotności gleby (zielony zanikający w dół)
        let gradientSoil = ctx.createLinearGradient(0, 0, 0, 300);
        gradientSoil.addColorStop(0, 'rgba(76, 175, 80, 0.5)'); // Start: półprzezroczysty zielony
        gradientSoil.addColorStop(1, 'rgba(76, 175, 80, 0.0)'); // Koniec: przezroczysty

        deviceCharts[deviceId] = new Chart(ctx, {
          type: "line",
          data: {
            labels: [],
            datasets: [
              {
                label: "Gleba (%)",
                borderColor: "#4CAF50",
                backgroundColor: gradientSoil,
                data: [],
                yAxisID: "y_percent",
                fill: true,
                tension: 0.4,     // Gładka linia (krzywa Beziera)
                pointRadius: 3,
                pointHoverRadius: 6,
                borderWidth: 2
              },
              {
                label: "Temp (°C)",
                borderColor: "#FF9800",
                backgroundColor: "transparent",
                data: [],
                yAxisID: "y_temp",
                borderDash: [5, 5], // Linia przerywana
                tension: 0.4,
                pointRadius: 0,     // Ukryte punkty (pokazują się przy hover)
                pointHoverRadius: 5,
                borderWidth: 2
              },
              {
                label: "Światło (lx)",
                borderColor: "#FFC107",
                data: [],
                yAxisID: "y_light",
                hidden: true, // Domyślnie ukryte
                tension: 0.4
              },
            ],
          },
          options: {
            responsive: true,
            maintainAspectRatio: false, // KLUCZOWE: pozwala wykresowi wypełnić kontener
            interaction: { mode: "index", intersect: false },
            plugins: {
              legend: {
                display: true,
                position: "top",
                align: "end",
                labels: {
                  usePointStyle: true,
                  boxWidth: 8,
                  font: { family: "'Poppins', sans-serif", size: 11 }
                }
              },
              tooltip: {
                backgroundColor: 'rgba(255, 255, 255, 0.95)',
                titleColor: '#1f2937',
                bodyColor: '#1f2937',
                borderColor: 'rgba(0,0,0,0.1)',
                borderWidth: 1,
                padding: 10,
                displayColors: true,
                boxPadding: 4
              }
            },
            scales: {
              x: {
                display: false,
                grid: { display: false }
              },
              y_percent: {
                type: "linear",
                display: true,
                position: "left",
                min: 0,
                max: 100,
                grid: {
                  color: "rgba(0,0,0,0.03)",
                  drawBorder: false
                },
                ticks: { font: { size: 10 }, color: "#9ca3af" }
              },
              y_temp: {
                type: "linear",
                display: false,
                position: "right",
                min: 0,
                max: 50,
                grid: { display: false }
              },
              y_light: { display: false, min: 0 }
            },
          },
        });
      } catch (e) {
        console.warn("[chart] init failed for", deviceId, e);
      }
    }
  });

  // ---------- MQTT Messages Handling ----------
  socket.on("mqtt_message", (msg) => {
    if (!msg || !msg.parsed) return;

    const data = msg.parsed;
    const topic = msg.topic || "";
    const deviceId = msg.device_id;
    if (!deviceId) return;

    const label = nowLabel(); // HH:MM

    if (topic.includes("telemetry")) {
      const val = typeof data.value === "number" ? data.value : null;
      if (val === null) return;

      if (topic.endsWith("soil_moisture")) {
        safeText(`soil-${deviceId}`, `${val.toFixed(0)}`);
        
        // Alert wizualny (czerwona ramka)
        const card = document.getElementById(`card-soil-${deviceId}`);
        if (card && val < 30) card.classList.add("alert-state");
        else if (card) card.classList.remove("alert-state");

        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { soil: val });

      } else if (topic.endsWith("water_level")) {
        safeText(`water-${deviceId}`, `${val.toFixed(0)}`);

      } else if (topic.endsWith("temperature")) {
        safeText(`temp-${deviceId}`, `${val.toFixed(1)}`);
        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { temp: val });

      } else if (topic.endsWith("humidity_air")) {
        safeText(`hum-${deviceId}`, `${val.toFixed(0)}`);

      } else if (topic.endsWith("illuminance")) {
        safeText(`light-${deviceId}`, `${val.toFixed(0)}`);
        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { light: val });
      }
    }
  });

  // ---------- Commands ----------
  window.sendCommand = (deviceId, command, extra = {}) => {
    const payload = { command, request_id: `${Date.now()}`, ...extra };
    socket.emit("send_command", { device_id: deviceId, payload });
    console.log(`[CMD] Sent ${command} to ${deviceId}`);
  };

  // ---------- Camera Logic ----------
  window.takePhoto = (deviceId) => {
    if (!deviceId) return;

    const statusEl = document.getElementById(`camera-status-${deviceId}`);
    // Używamy getElementById, aby precyzyjnie trafić w przycisk
    const btn = document.getElementById(`btn-take-photo-${deviceId}`);

    // Pokaż spinner
    if (statusEl) statusEl.classList.remove("d-none");
    
    // Zablokuj przycisk
    if (btn) {
      btn.disabled = true;
      // Zapisz oryginalny tekst, jeśli jeszcze nie jest zapisany
      if (!btn.dataset.prevContent) {
          btn.dataset.prevContent = btn.innerHTML;
      }
      btn.innerHTML = '<i class="fas fa-spinner fa-spin"></i> Czekaj...';
    }

    // Wyślij komendę MQTT
    window.sendCommand(deviceId, "camera_snapshot");

    // Fallback: przywróć stan przycisku po 15s jeśli nie przyjdzie odpowiedź
    setTimeout(() => {
      const statusElCheck = document.getElementById(`camera-status-${deviceId}`);
      const btnCheck = document.getElementById(`btn-take-photo-${deviceId}`);
      
      // Jeśli nadal jest spinner (czyli nie przyszło zdjęcie), ukryj go
      if (statusElCheck && !statusElCheck.classList.contains("d-none")) {
        statusElCheck.classList.add("d-none");
        if (btnCheck) {
          btnCheck.disabled = false;
          btnCheck.innerHTML = btnCheck.dataset.prevContent || '<i class="fas fa-camera me-1"></i> Zdjęcie';
        }
      }
    }, 15000);
  };

  // Odbiór zdjęcia z serwera (Socket.IO)
  socket.on("camera_capture", (capture) => {
    if (!capture || !capture.filename || !capture.device_id) return;

    const deviceId = capture.device_id;
    const img = document.getElementById(`img-${deviceId}`);
    
    // Podmień źródło obrazka
    if (img) {
      img.src = `/captures/${capture.filename}?t=${Date.now()}`;
    }

    // Ukryj spinner
    const statusEl = document.getElementById(`camera-status-${deviceId}`);
    if (statusEl) statusEl.classList.add("d-none");

    // Odblokuj przycisk
    const btn = document.getElementById(`btn-take-photo-${deviceId}`);
    if (btn) {
      btn.disabled = false;
      btn.innerHTML = btn.dataset.prevContent || '<i class="fas fa-camera me-1"></i> Zdjęcie';
    }
  });

  // ---------- BLE Pairing Logic (Web Bluetooth) ----------
  const bleBtn = document.getElementById("btn-ble-device-id");
  const deviceIdInput = document.getElementById("device-id-input");

  function normalizeDeviceId(s) {
    if (!s) return "";
    const trimmed = String(s).trim();
    const hex = trimmed.replace(/[^0-9a-fA-F]/g, "").toUpperCase();
    if (hex.length === 12) return hex;
    return trimmed;
  }

  async function readBleDeviceId(serviceUuid, charUuid) {
    if (!navigator.bluetooth) {
      alert("Twoja przeglądarka nie wspiera Web Bluetooth. Użyj Chrome/Edge na Android/desktop.");
      return null;
    }

    const svc = String(serviceUuid || "").trim().toLowerCase();
    const chr = String(charUuid || "").trim().toLowerCase();

    if (!svc || !chr) {
      alert("Brak UUID w konfiguracji przycisku BLE.");
      return null;
    }

    try {
      const device = await navigator.bluetooth.requestDevice({
        filters: [{ services: [svc] }],
        optionalServices: [svc],
      });

      const server = await device.gatt.connect();
      const service = await server.getPrimaryService(svc);
      const characteristic = await service.getCharacteristic(chr);
      const value = await characteristic.readValue();

      const decoder = new TextDecoder("utf-8");
      let text = decoder.decode(value.buffer);
      text = text.replace(/\0/g, "").trim(); 
      
      if (!text || text.length < 5) {
         const bytes = new Uint8Array(value.buffer);
         text = Array.from(bytes).map((b) => b.toString(16).padStart(2, "0")).join("");
      }
      return text;

    } catch (e) {
      console.error("[ble] error:", e);
      alert("Błąd BLE: " + (e?.message || e));
      return null;
    }
  }

  if (bleBtn && deviceIdInput) {
    const normalizeIntoInput = () => {
      const normalized = normalizeDeviceId(deviceIdInput.value);
      if (normalized) deviceIdInput.value = normalized;
    };

    deviceIdInput.addEventListener("blur", normalizeIntoInput);
    deviceIdInput.addEventListener("change", normalizeIntoInput);

    bleBtn.addEventListener("click", async () => {
      try {
        bleBtn.disabled = true;
        const originalHtml = bleBtn.innerHTML;
        bleBtn.innerHTML = '<i class="fas fa-spinner fa-spin"></i>';

        const serviceUuid = bleBtn.getAttribute("data-ble-service-uuid");
        const charUuid = bleBtn.getAttribute("data-ble-mac-char-uuid");

        const raw = await readBleDeviceId(serviceUuid, charUuid);
        if (raw) {
          deviceIdInput.value = normalizeDeviceId(raw);
        }
        
        bleBtn.innerHTML = originalHtml;
      } catch (e) {
        console.error(e);
      } finally {
        bleBtn.disabled = false;
      }
    });
  }
});