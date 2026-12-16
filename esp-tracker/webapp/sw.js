// Service worker of the cockpit web app: works with no network at the field.
// * The app itself (precache list filled in by build.sh) is served from the cache, refreshed in the background.
// * Map tiles: left to the browser's own HTTP cache, which follows the server's cache headers. The OpenStreetMap
//   tile policy does not allow keeping tiles for offline use, so the service worker no longer stores them (and
//   deletes the old "cockpit-tiles" cache).
// * Open-Meteo: network only (the page keeps the last forecast itself).
const VERSION = '__VERSION__';
const APP = 'cockpit-app-' + VERSION;
const OLD_TILES = 'cockpit-tiles';
const PRECACHE = __PRECACHE__;

self.addEventListener('install', (e) => {
  e.waitUntil(caches.open(APP).then((c) => c.addAll(PRECACHE)).then(() => self.skipWaiting()));
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys
        .filter((k) => (k.startsWith('cockpit-app-') && k !== APP) || k === OLD_TILES)
        .map((k) => caches.delete(k))))
      .then(() => self.clients.claim()),
  );
});

self.addEventListener('fetch', (e) => {
  const req = e.request;
  if (req.method !== 'GET') return;
  const url = new URL(req.url);
  if (url.origin !== self.location.origin) return;
  // the app: cache first, update in the background
  e.respondWith(
    caches.open(APP).then(async (c) => {
      const hit = await c.match(req, { ignoreSearch: true });
      const net = fetch(req).then((r) => { if (r.ok) c.put(req, r.clone()); return r; }).catch(() => hit);
      return hit || net;
    }),
  );
});
