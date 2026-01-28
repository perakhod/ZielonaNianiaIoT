const CACHE_NAME = 'zielona-niania-v2'; // Zmieniłem wersję na v2, żeby wymusić update
const ASSETS_TO_CACHE = [
  '/static/css/style.css',
  '/static/js/app.js',
  '/static/manifest.json',
  'https://cdn.jsdelivr.net/npm/bootstrap@5.3.0/dist/css/bootstrap.min.css',
  'https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.4.0/css/all.min.css',
  'https://fonts.googleapis.com/css2?family=Fredoka:wght@300..700&family=Nunito:ital,wght@0,200..1000;1,200..1000&display=swap&subset=latin,latin-ext'
];

// Instalacja i cache'owanie plików statycznych
self.addEventListener('install', (event) => {
  self.skipWaiting(); // Wymuś natychmiastową aktywację nowego SW
  event.waitUntil(
    caches.open(CACHE_NAME).then((cache) => {
      return cache.addAll(ASSETS_TO_CACHE);
    })
  );
});

// Aktywacja i czyszczenie starego cache
self.addEventListener('activate', (event) => {
  event.waitUntil(
    caches.keys().then((cacheNames) => {
      return Promise.all(
        cacheNames.map((cacheName) => {
          if (cacheName !== CACHE_NAME) {
            return caches.delete(cacheName);
          }
        })
      );
    })
  );
  self.clients.claim(); // Przejmij kontrolę nad stronami natychmiast
});

// Pobieranie (Fetch Strategy)
self.addEventListener('fetch', (event) => {
  // 1. Ignoruj API, Socket.IO i uploady
  if (event.request.url.includes('/api/') || 
      event.request.url.includes('socket.io') ||
      event.request.method !== 'GET') {
    return;
  }

  // 2. Strategia dla plików HTML (Nawigacja) -> Network Only
  // Naprawia błąd "redirected response was used"
  if (event.request.mode === 'navigate') {
    event.respondWith(fetch(event.request));
    return;
  }

  // 3. Strategia dla plików statycznych -> Cache First, Network Fallback
  event.respondWith(
    caches.match(event.request).then((response) => {
      // Jeśli jest w cache, zwróć
      if (response) {
        return response;
      }
      // Jeśli nie, pobierz z sieci
      return fetch(event.request);
    })
  );
});