// Service worker of the cockpit web app: works with no network at the field.
// * The app itself (precache list filled in by build.sh) is served from the cache, refreshed in the background.
// * Map tiles: every tile shown once is kept (cache first), up to MAX_TILES, oldest dropped. Only tiles you have
//   looked at are stored (no bulk download, as the OpenStreetMap tile policy asks).
// * Open-Meteo: network only (the page keeps the last forecast itself).
const VERSION = '__VERSION__';
const APP = 'cockpit-app-' + VERSION;
const TILES = 'cockpit-tiles';
const MAX_TILES = 4000;
const PRECACHE = __PRECACHE__;

self.addEventListener('install', (e) => {
  e.waitUntil(caches.open(APP).then((c) => c.addAll(PRECACHE)).then(() => self.skipWaiting()));
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys.filter((k) => k.startsWith('cockpit-app-') && k !== APP).map((k) => caches.delete(k))))
      .then(() => self.clients.claim()),
  );
});

let tilePuts = 0;
async function trimTiles() {
  const c = await caches.open(TILES);
  const keys = await c.keys();
  for (let i = 0; i < keys.length - MAX_TILES; i++) await c.delete(keys[i]);
}

self.addEventListener('fetch', (e) => {
  const req = e.request;
  if (req.method !== 'GET') return;
  const url = new URL(req.url);
  if (url.hostname.endsWith('tile.openstreetmap.org')) {
    e.respondWith(
      caches.open(TILES).then(async (c) => {
        const hit = await c.match(req);
        if (hit) return hit;
        const r = await fetch(req);
        if (r.ok || r.type === 'opaque') {
          await c.put(req, r.clone());
          if (++tilePuts % 200 === 0) trimTiles();
        }
        return r;
      }),
    );
    return;
  }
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
