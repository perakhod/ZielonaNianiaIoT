const CACHE_NAME = 'zielona-niania-v4'; // bump to force cache refresh
const ASSETS_TO_CACHE = [
  "/static/css/style.css",
  "/static/js/app.js",
  "/static/manifest.json",
  "https://cdn.jsdelivr.net/npm/bootstrap@5.3.0/dist/css/bootstrap.min.css",
  "https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.4.0/css/all.min.css",
  "https://cdn.jsdelivr.net/npm/chart.js@4.4.1/dist/chart.umd.min.js"
];

// Instalacja
self.addEventListener("install", (event) => {
  self.skipWaiting();
  event.waitUntil(
    caches.open(CACHE_NAME).then((cache) => cache.addAll(ASSETS_TO_CACHE))
  );
});

// Aktywacja
self.addEventListener("activate", (event) => {
  event.waitUntil(
    caches.keys().then((cacheNames) => {
      return Promise.all(
        cacheNames.map((cacheName) => {
          if (cacheName !== CACHE_NAME) return caches.delete(cacheName);
        })
      );
    })
  );
  self.clients.claim();
});

// Fetch strategy
self.addEventListener("fetch", (event) => {
  const req = event.request;

  // 1) Nie dotykamy requestów innych niż GET
  if (req.method !== "GET") return;

  const url = new URL(req.url);

  // 2) Ignoruj API i Socket.IO
  if (url.pathname.startsWith("/api/") || url.pathname.includes("socket.io")) {
    return;
  }

  // 3) Nawigacja (HTML) -> NETWORK ONLY (żeby nie psuć loginów/redirectów)
  if (req.mode === "navigate") {
    event.respondWith(fetch(req));
    return;
  }

  // 4) Statyczne -> Cache First
  event.respondWith(
    caches.match(req).then((cached) => {
      if (cached) return cached;

      return fetch(req).then((resp) => {
        // cache only same-origin + ok
        if (resp && resp.status === 200 && url.origin === self.location.origin) {
          const respClone = resp.clone();
          caches.open(CACHE_NAME).then((cache) => cache.put(req, respClone));
        }
        return resp;
      });
    })
  );
});
