// How the cockpit page talks to the tracker: here, through the esptracker ground station program (HTTP + WebSocket).
// The stand-alone web app (esp-tracker/webapp) replaces this file with one that reads the tracker's USB port
// directly from the browser. Both expose the same window.Station object to app.js.
(() => {
  'use strict';

  async function json(r) {
    let body = null;
    try { body = await r.json(); } catch (_) { /* empty body */ }
    return body;
  }

  window.Station = {
    kind: 'server',

    async config() {
      return (await fetch('/api/config')).json();
    },

    // Sends one command line to the tracker; throws an Error with the reason when it is refused.
    async send(line) {
      const r = await fetch('/api/cmd', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ line }) });
      if (!r.ok) {
        const b = await json(r);
        throw new Error((b && b.detail) || r.statusText);
      }
    },

    clearTrack() { return fetch('/api/track/clear', { method: 'POST' }); },

    // -> { ok, status, body } with the same body as the server's /api/weather
    async weather(force) {
      const r = await fetch('/api/weather' + (force ? '?refresh=1' : ''));
      return { ok: r.ok, status: r.status, body: (await json(r)) || {} };
    },

    async videoInfo() { return (await fetch('/api/video')).json(); },
    videoStreamUrl() { return '/video.mjpg?t=' + Date.now(); },

    // onMessage({state, track, console}) about 10 times a second; onDown(text) when the program is unreachable.
    connect(onMessage, onDown) {
      const proto = location.protocol === 'https:' ? 'wss' : 'ws';
      const open = () => {
        const ws = new WebSocket(`${proto}://${location.host}/ws`);
        ws.onmessage = (ev) => onMessage(JSON.parse(ev.data));
        ws.onclose = () => { onDown('The ground station program is not reachable'); setTimeout(open, 1500); };
        ws.onerror = () => ws.close();
      };
      open();
    },
  };
})();
