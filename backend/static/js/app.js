document.addEventListener("DOMContentLoaded", () => {
  // ---------- Socket.IO ----------
  const socket = io({
    transports: ["polling"],
    upgrade: false,
    withCredentials: true,
  });

  socket.on("connect", () => console.log("[socket] connected:", socket.id));
  socket.on("connect_error", (e) => console.error("[socket] connect_error:", e));
  socket.on("disconnect", (reason) => console.warn("[socket] disconnected:", reason));
  socket.on("server_ready", (m) => console.log("[socket] server_ready:", m));

  // ---------- Chart config ----------
  const COLORS = {
    soil: { border: "#4CAF50", bg: "rgba(76, 175, 80, 0.1)" },
    water: { border: "#2196F3", bg: "rgba(33, 150, 243, 0.1)" },
    temp: { border: "#FF9800", bg: "rgba(255, 152, 0, 0)" },
    hum: { border: "#00BCD4", bg: "rgba(0, 188, 212, 0)" },
    light: { border: "#FFC107", bg: "rgba(255, 193, 7, 0)" },
  };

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

    chart.data.labels.push(label);

    chart.data.datasets.forEach((dataset) => {
      if (dataset.label.includes("Gleba") && dataMap.soil !== undefined) dataset.data.push(dataMap.soil);
      if (dataset.label.includes("Temp") && dataMap.temp !== undefined) dataset.data.push(dataMap.temp);
      if (dataset.label.includes("Światło") && dataMap.light !== undefined) dataset.data.push(dataMap.light);
    });

    // Limit punktów
    if (chart.data.labels.length > 30) {
      chart.data.labels.shift();
      chart.data.datasets.forEach((ds) => ds.data.shift());
    }

    chart.update();
  }

  // ---------- Init charts + gallery for each device ----------
  const deviceIdMap = {};
  document.querySelectorAll("[data-device-id]").forEach((pane) => {
    const deviceId = pane.getAttribute("data-device-id");
    const deviceToken = pane.getAttribute("data-device-token");
    if (!deviceId) return;
    if (deviceToken) deviceIdMap[deviceToken] = deviceId;

    const canvas = document.getElementById(`chart-main-${deviceId}`);
    const ctx = canvas?.getContext("2d");

    if (ctx && window.Chart) {
      try {
        deviceCharts[deviceId] = new Chart(ctx, {
          type: "line",
          data: {
            labels: [],
            datasets: [
              {
                label: "Gleba (%)",
                borderColor: COLORS.soil.border,
                backgroundColor: COLORS.soil.bg,
                data: [],
                yAxisID: "y_percent",
                fill: true,
                tension: 0.4,
              },
              {
                label: "Temp (°C)",
                borderColor: COLORS.temp.border,
                data: [],
                yAxisID: "y_temp",
                borderDash: [5, 5],
                pointRadius: 0,
              },
              {
                label: "Światło (lx)",
                borderColor: COLORS.light.border,
                data: [],
                yAxisID: "y_light",
                hidden: true,
              },
            ],
          },
          options: {
            responsive: true,
            interaction: { mode: "index", intersect: false },
            scales: {
              x: { display: false },
              y_percent: {
                type: "linear",
                display: true,
                position: "left",
                min: 0,
                max: 100,
                grid: { color: "#f0f0f0" },
              },
              y_temp: { type: "linear", display: false, position: "right", min: 0, max: 50 },
              y_light: { type: "linear", display: false, position: "right", min: 0 },
            },
            plugins: {
              legend: { position: "top", labels: { usePointStyle: true, boxWidth: 8 } },
            },
          },
        });
      } catch (e) {
        console.warn("[chart] init failed for", deviceId, e);
      }
    } else {
      console.warn("[chart] Chart.js missing or canvas not found for", deviceId);
    }

    // Start gallery strip
    loadGallery(deviceId).catch(() => {});
  });

  // ---------- MQTT messages ----------
  socket.on("mqtt_message", (msg) => {
    // Debug: widzisz że event przychodzi
    // (jak nie przychodzi, to problem jest w Socket.IO, nie w UI)
    // console.log("[mqtt_message]", msg);

    if (!msg || !msg.parsed) return;

    const data = msg.parsed;
    const topic = msg.topic || "";
    let deviceId = msg.device_id;

    if (!deviceId) return;
    if (deviceIdMap[deviceId]) deviceId = deviceIdMap[deviceId];
    const fallbackId = msg.device_id_norm;
    if (fallbackId && !document.getElementById(`soil-${deviceId}`)) {
      if (document.getElementById(`soil-${fallbackId}`)) deviceId = fallbackId;
    }
    const label = nowLabel();

    // Telemetry topics
    if (topic.includes("telemetry")) {
      const val = typeof data.value === "number" ? data.value : null;
      if (val === null) return;

      if (topic.endsWith("soil_moisture")) {
        safeText(`soil-${deviceId}`, `${val.toFixed(0)}%`);
        const card = document.getElementById(`card-soil-${deviceId}`);
        if (card && val < 30) card.classList.add("alert-state");
        else if (card) card.classList.remove("alert-state");

        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { soil: val });
      } else if (topic.endsWith("water_level")) {
        safeText(`water-${deviceId}`, `${val.toFixed(0)}%`);
      } else if (topic.endsWith("temperature")) {
        safeText(`temp-${deviceId}`, `${val.toFixed(1)}°C`);
        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { temp: val });
      } else if (topic.endsWith("humidity_air")) {
        safeText(`hum-${deviceId}`, `${val.toFixed(0)}%`);
      } else if (topic.endsWith("light")) {
        safeText(`light-${deviceId}`, `${val.toFixed(0)} lx`);
        if (deviceCharts[deviceId]) updateChart(deviceCharts[deviceId], label, { light: val });
      }
    }
  });

  // ---------- Camera capture event ----------
  socket.on("camera_capture", (capture) => {
    if (capture && capture.filename && capture.device_id) {
      let deviceId = capture.device_id;
      if (deviceIdMap[deviceId]) deviceId = deviceIdMap[deviceId];
      const fallbackId = capture.device_id_norm;
      if (fallbackId && !document.getElementById(`img-${deviceId}`)) {
        if (document.getElementById(`img-${fallbackId}`)) deviceId = fallbackId;
      }
      const img = document.getElementById(`img-${deviceId}`);
      if (img) {
        img.src = `/captures/${capture.filename}?t=${Date.now()}`;
      }
      loadGallery(deviceId).catch(() => {});
    }
  });

  // ---------- Gallery strip (hackathon mode: fetch HTML, parse images) ----------
  async function loadGallery(deviceId) {
    const strip = document.getElementById(`gallery-strip-${deviceId}`);
    if (!strip) return;

    try {
      const response = await fetch(`/gallery/${deviceId}`, { cache: "no-store" });
      const html = await response.text();
      const parser = new DOMParser();
      const doc = parser.parseFromString(html, "text/html");
      const images = doc.querySelectorAll(".gallery-card img");

      strip.innerHTML = "";

      if (!images.length) {
        strip.innerHTML = '<small class="text-muted p-2">Brak zdjęć w historii</small>';
        return;
      }

      for (let i = 0; i < Math.min(images.length, 6); i++) {
        const src = images[i].getAttribute("src") || images[i].src;
        const thumb = document.createElement("img");
        thumb.src = src;
        thumb.className = "gallery-thumb";
        thumb.onclick = () => {
          const mainImg = document.getElementById(`img-${deviceId}`);
          if (mainImg) mainImg.src = src;
        };
        strip.appendChild(thumb);
      }
    } catch (e) {
      console.error("[gallery] load failed:", e);
      strip.innerHTML = '<small class="text-danger p-2">Błąd ładowania galerii</small>';
    }
  }

  // ---------- Commands ----------
  window.sendCommand = (deviceId, command, extra = {}) => {
    const payload = { command, request_id: `${Date.now()}`, ...extra };
    socket.emit("send_command", { device_id: deviceId, payload });
  };

  // ---------- BLE: read Device ID / MAC into input ----------
  const bleBtn = document.getElementById("btn-ble-device-id");
  const deviceIdInput = document.getElementById("device-id-input");

  function normalizeDeviceId(s) {
    if (!s) return "";
    const trimmed = String(s).trim();

    // Jeśli to MAC (12 hex), ujednolić do formatu AABBCCDDEEFF (bez separatorów).
    const hex = trimmed.replace(/[^0-9a-fA-F]/g, "").toUpperCase();
    if (hex.length === 12) return hex;

    // fallback: zwróć oryginalny tekst
    return trimmed;
  }

  async function readBleDeviceId(serviceUuid, charUuid) {
    if (!navigator.bluetooth) {
      alert("Twoja przeglądarka nie wspiera Web Bluetooth. Użyj Chrome/Edge na Android/desktop.");
      return null;
    }

    // Chrome bywa wybredny: UUID musi być lower-case (dla 128-bit) lub alias np. 0xfff0
    const svc = String(serviceUuid || "").trim().toLowerCase();
    const chr = String(charUuid || "").trim().toLowerCase();

    if (!svc || !chr) {
      alert("Brak UUID w przycisku BLE (data-ble-service-uuid / data-ble-mac-char-uuid).");
      return null;
    }

    const device = await navigator.bluetooth.requestDevice({
      // Jedno wywołanie requestDevice na kliknięcie (wymóg user gesture)
      acceptAllDevices: true,
      optionalServices: [svc],
    });

    const server = await device.gatt.connect();
    const service = await server.getPrimaryService(svc);
    const characteristic = await service.getCharacteristic(chr);

    const value = await characteristic.readValue();

    // Spróbuj jako tekst ASCII/UTF-8
    try {
      const decoder = new TextDecoder("utf-8");
      const text = decoder.decode(value.buffer);
      return text.replace(/\0/g, "").trim();
    } catch {
      // fallback: bajty -> hex
      const bytes = new Uint8Array(value.buffer);
      const hex = Array.from(bytes).map((b) => b.toString(16).padStart(2, "0")).join("");
      return hex;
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
        bleBtn.innerHTML = '<i class="fas fa-spinner fa-spin"></i>';

        const serviceUuid = bleBtn.getAttribute("data-ble-service-uuid");
        const charUuid = bleBtn.getAttribute("data-ble-mac-char-uuid");

        const raw = await readBleDeviceId(serviceUuid, charUuid);
        if (!raw) return;

        const normalized = normalizeDeviceId(raw);
        deviceIdInput.value = normalized;

        console.log("[ble] read device id:", raw, "->", normalized);
      } catch (e) {
        console.error("[ble] error:", e);
        alert("Błąd BLE: " + (e?.message || e));
      } finally {
        bleBtn.disabled = false;
        bleBtn.innerHTML = '<i class="fas fa-bluetooth"></i>';
      }
    });
  }
});
