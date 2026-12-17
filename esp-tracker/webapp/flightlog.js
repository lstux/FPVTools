// Flight recordings of the cockpit web app: one per flight, kept in the browser (IndexedDB), exported as CSV (the
// same columns as the T-HMI's /fpvlog/NNNN.csv, so the files go both ways) or GPX, and replayed in the cockpit (HUD,
// map, readouts) with a time slider. T-HMI logs can be imported and replayed the same way.
//
//  * Recorder: starts when the drone arms, 5 rows per second, stops 10 s after disarming or losing the telemetry
//    (re-arming within those 10 s continues the same flight), like the T-HMI.
//  * Replay: rebuilds, for any time of a recording, the snapshot the live link would have given (same shape as
//    LocalState.snapshot() in station-local.js), so app.js shows it without knowing it is a replay.
//  * Store (IndexedDB) and the UI (Flights button, list, replay bar): browser only.
//
// The pure parts (CSV, stats, GPX, Recorder, Replay) are exported for the Node tests (tests/flightlog.test.js).
(function (root) {
  'use strict';

  const num = (v) => typeof v === 'number' && Number.isFinite(v);

  // The T-HMI's columns (display/lib/display_core/app.cpp, FLIGHTLOG_HEADER), then the home (cockpit only: the
  // T-HMI does not know it). Empty field = no fresh value.
  const THMI_COLS = ['t_s', 'armed', 'mode', 'lat', 'lon', 'sats', 'gps_alt_m', 'alt_m', 'vspeed_ms', 'speed_kmh', 'heading',
    'pitch', 'roll', 'volts', 'amps', 'mah', 'rssi1', 'rssi2', 'lq', 'snr', 'tx_mw', 'dist_home_m'];
  const COLS = THMI_COLS.concat(['home_lat', 'home_lon', 'home_alt_m']);
  const C = Object.fromEntries(COLS.map((c, i) => [c, i]));
  // decimals when writing (null: text / integer as is)
  const DEC = { t_s: 1, lat: 7, lon: 7, gps_alt_m: 0, alt_m: 1, vspeed_ms: 1, speed_kmh: 1, heading: 0, pitch: 1, roll: 1,
    volts: 2, amps: 1, dist_home_m: 0, home_lat: 7, home_lon: 7, home_alt_m: 0 };
  // same staleness limits as app.js (STALE_S): older values are not written
  const FRESH = { gps: 3, att: 2, bat: 5, rf: 3, trk: 3, baro: 3, vario: 3, mode: 10 };

  const R = 6371000;
  const rad = (d) => (d * Math.PI) / 180;
  const deg = (r) => (r * 180) / Math.PI;
  function distanceM(lat1, lon1, lat2, lon2) {
    const p1 = rad(lat1), p2 = rad(lat2), dp = rad(lat2 - lat1), dl = rad(lon2 - lon1);
    const a = Math.sin(dp / 2) ** 2 + Math.cos(p1) * Math.cos(p2) * Math.sin(dl / 2) ** 2;
    return 2 * R * Math.asin(Math.min(1, Math.sqrt(a)));
  }
  function bearingDeg(lat1, lon1, lat2, lon2) {
    const p1 = rad(lat1), p2 = rad(lat2), dl = rad(lon2 - lon1);
    const b = deg(Math.atan2(Math.sin(dl) * Math.cos(p2), Math.cos(p1) * Math.sin(p2) - Math.sin(p1) * Math.cos(p2) * Math.cos(dl)));
    return ((b % 360) + 360) % 360;
  }

  // ------------------------------------------------------------------------------------------- snapshot -> row
  function isFresh(o, key) { return !!o && num(o.age) && o.age <= FRESH[key]; }

  function rowFromSnapshot(s, tRel) {
    const r = new Array(COLS.length).fill(null);
    const { gps, att, bat, rf, trk, baro, vario, mode, flight } = s;
    r[C.t_s] = tRel;
    r[C.armed] = flight && flight.armed ? 1 : 0;
    if (mode && mode.m) r[C.mode] = String(mode.m).replace(/[",\r\n]/g, ' ');
    const fix = isFresh(gps, 'gps') && num(gps.lat) && num(gps.lon) && !(gps.lat === 0 && gps.lon === 0);
    const home = trk && trk.home && num(trk.hlat) && num(trk.hlon);
    if (fix) {
      r[C.lat] = gps.lat; r[C.lon] = gps.lon; r[C.sats] = num(gps.sats) ? gps.sats : null;
      r[C.gps_alt_m] = num(gps.alt) ? gps.alt : null;
      r[C.speed_kmh] = num(gps.gs) ? gps.gs : null; r[C.heading] = num(gps.hdg) ? gps.hdg : null;
    }
    // altitude above home (like the T-HMI), else the baro's
    if (fix && home && num(gps.alt) && num(trk.halt)) r[C.alt_m] = gps.alt - trk.halt;
    else if (isFresh(baro, 'baro') && num(baro.alt)) r[C.alt_m] = baro.alt;
    if (isFresh(baro, 'baro') && num(baro.vs)) r[C.vspeed_ms] = baro.vs;
    else if (isFresh(vario, 'vario') && num(vario.vs)) r[C.vspeed_ms] = vario.vs;
    if (isFresh(att, 'att')) { r[C.pitch] = num(att.pitch) ? att.pitch : null; r[C.roll] = num(att.roll) ? att.roll : null; }
    if (isFresh(bat, 'bat')) { r[C.volts] = num(bat.v) ? bat.v : null; r[C.amps] = num(bat.a) ? bat.a : null; r[C.mah] = num(bat.mah) ? bat.mah : null; }
    if (isFresh(rf, 'rf')) {
      for (const [c, k] of [['rssi1', 'rssi1'], ['rssi2', 'rssi2'], ['lq', 'lq'], ['snr', 'snr'], ['tx_mw', 'txpwr']]) r[C[c]] = num(rf[k]) ? rf[k] : null;
    }
    if (home) {
      if (fix && isFresh(trk, 'trk') && num(trk.dist)) r[C.dist_home_m] = trk.dist;
      else if (fix) r[C.dist_home_m] = distanceM(trk.hlat, trk.hlon, gps.lat, gps.lon);
      r[C.home_lat] = trk.hlat; r[C.home_lon] = trk.hlon; r[C.home_alt_m] = num(trk.halt) ? trk.halt : null;
    }
    return r;
  }

  // ------------------------------------------------------------------------------------------- CSV
  function fmt(v, col) {
    if (v === null || v === undefined || (typeof v === 'number' && !Number.isFinite(v))) return '';
    if (typeof v === 'number' && DEC[col] !== undefined) return v.toFixed(DEC[col]);
    return String(v);
  }
  const csvHeader = () => COLS.join(',') + '\n';
  const csvLine = (r) => r.map((v, i) => fmt(v, COLS[i])).join(',') + '\n';
  const toCsv = (rows) => csvHeader() + rows.map(csvLine).join('');

  // CSV (the cockpit's or the T-HMI's; columns found by name, missing ones empty) -> rows
  function parseCsv(text) {
    const lines = String(text).replace(/^﻿/, '').split(/\r?\n/).filter((l) => l.trim());
    if (!lines.length) throw new Error('empty file');
    const head = lines[0].split(',').map((h) => h.trim().toLowerCase());
    if (head.indexOf('t_s') < 0 || (head.indexOf('lat') < 0 && head.indexOf('volts') < 0))
      throw new Error('not a flight log (no t_s / lat / volts column)');
    const map = COLS.map((c) => head.indexOf(c));
    const rows = [];
    for (let i = 1; i < lines.length; i++) {
      const f = lines[i].split(',');
      const r = map.map((j, k) => {
        if (j < 0 || j >= f.length) return null;
        const s = f[j].trim();
        if (s === '') return null;
        if (COLS[k] === 'mode') return s;
        const v = Number(s);
        return Number.isFinite(v) ? v : null;
      });
      if (num(r[C.t_s])) rows.push(r);
    }
    if (!rows.length) throw new Error('no data lines');
    // the T-HMI writes the board's uptime: start at 0
    const t0 = rows[0][C.t_s];
    if (t0 !== 0) for (const r of rows) r[C.t_s] = Math.round((r[C.t_s] - t0) * 10) / 10;
    return rows;
  }

  // ------------------------------------------------------------------------------------------- stats, GPX
  function homeOf(rows) {
    for (const r of rows) if (num(r[C.home_lat]) && num(r[C.home_lon])) return { lat: r[C.home_lat], lon: r[C.home_lon], alt: r[C.home_alt_m] };
    return null;
  }

  function stats(rows) {
    const st = { duration_s: 0, armed_s: 0, max_dist_m: null, max_alt_m: null, max_speed_kmh: null, mah: null, path_m: 0,
      min_volts: null, min_lq: null, points: 0, start: null };
    if (!rows.length) return st;
    st.duration_s = rows[rows.length - 1][C.t_s] - rows[0][C.t_s];
    let last = null, mah0 = null, mah1 = null, prevT = null;
    for (const r of rows) {
      const t = r[C.t_s];
      if (prevT !== null && r[C.armed]) st.armed_s += Math.min(1, t - prevT);
      prevT = t;
      const mx = (k, v) => { if (num(v) && (st[k] === null || v > st[k])) st[k] = v; };
      const mn = (k, v) => { if (num(v) && (st[k] === null || v < st[k])) st[k] = v; };
      mx('max_dist_m', r[C.dist_home_m]); mx('max_alt_m', r[C.alt_m]); mx('max_speed_kmh', r[C.speed_kmh]);
      if (num(r[C.volts]) && r[C.volts] > 0.5) mn('min_volts', r[C.volts]);
      mn('min_lq', r[C.lq]);
      if (num(r[C.mah])) { if (mah0 === null) mah0 = r[C.mah]; mah1 = r[C.mah]; }
      if (num(r[C.lat]) && num(r[C.lon])) {
        st.points++;
        if (!st.start) st.start = [r[C.lat], r[C.lon]];
        if (last) st.path_m += distanceM(last[0], last[1], r[C.lat], r[C.lon]);
        last = [r[C.lat], r[C.lon]];
      }
    }
    if (mah1 !== null) st.mah = mah1 - mah0 >= 0 ? mah1 - mah0 : mah1;
    st.armed_s = Math.round(st.armed_s * 10) / 10;
    st.path_m = Math.round(st.path_m);
    return st;
  }

  function toGpx(rows, name, startMs) {
    const esc = (s) => String(s).replace(/[<>&"]/g, (c) => ({ '<': '&lt;', '>': '&gt;', '&': '&amp;', '"': '&quot;' }[c]));
    const pts = rows.filter((r) => num(r[C.lat]) && num(r[C.lon])).map((r) => {
      const ele = num(r[C.gps_alt_m]) ? `<ele>${Math.round(r[C.gps_alt_m])}</ele>` : '';
      const time = num(startMs) ? `<time>${new Date(startMs + r[C.t_s] * 1000).toISOString()}</time>` : '';
      return `<trkpt lat="${r[C.lat].toFixed(7)}" lon="${r[C.lon].toFixed(7)}">${ele}${time}</trkpt>`;
    }).join('\n');
    return '<?xml version="1.0" encoding="UTF-8"?>\n<gpx version="1.1" creator="esptracker cockpit" xmlns="http://www.topografix.com/GPX/1/1">\n' +
      `<trk><name>${esc(name || 'flight')}</name><trkseg>\n${pts}\n</trkseg></trk>\n</gpx>\n`;
  }

  // ------------------------------------------------------------------------------------------- recorder
  // tick(snapshot, nowS) at any rate; returns {start}, {row}, {stop} actions (or null).
  class Recorder {
    constructor(opts = {}) {
      this.period = opts.period || 0.2;
      this.tail = opts.tail || 10;
      this.active = false;
      this.t0 = 0; this.next = 0; this.lastArmed = 0; this.lastRx = 0;
    }

    tick(s, now) {
      const armed = !!(s.flight && s.flight.armed === true);
      const rx = !!(s.conn && s.conn.connected && num(s.conn.last_rx_age) && s.conn.last_rx_age < 3);
      if (!this.active) {
        if (!armed || !rx) return null;
        this.active = true;
        this.t0 = now; this.next = now; this.lastArmed = now; this.lastRx = now;
        return { start: true, row: this.row(s, now) };
      }
      if (rx) this.lastRx = now;
      if (armed && rx) this.lastArmed = now; // without telemetry the armed flag is stale
      if (now - this.lastArmed > this.tail || now - this.lastRx > this.tail) {
        this.active = false;
        return { stop: true };
      }
      if (now + 1e-6 < this.next) return null;
      return { row: this.row(s, now) };
    }

    row(s, now) {
      this.next = Math.max(this.next + this.period, now);
      return rowFromSnapshot(s, Math.round((now - this.t0) * 10) / 10);
    }
  }

  // ------------------------------------------------------------------------------------------- replay
  const GROUPS = {
    gps: ['lat'], att: ['pitch', 'roll'], bat: ['volts', 'amps', 'mah'], rf: ['lq', 'rssi1'], alt: ['alt_m'],
    vs: ['vspeed_ms'], mode: ['mode'], dist: ['dist_home_m'],
  };

  class Replay {
    constructor(rows, meta = {}) {
      if (!rows.length) throw new Error('empty recording');
      this.rows = rows;
      this.meta = meta;
      this.t = rows.map((r) => r[C.t_s]);
      this.duration = this.t[this.t.length - 1];
      this.home = meta.home || homeOf(rows);
      const n = rows.length;
      // for each row and group: index of the last row (<= i) that has the group
      this.last = {};
      for (const g of Object.keys(GROUPS)) {
        const a = new Int32Array(n);
        let k = -1;
        for (let i = 0; i < n; i++) { if (GROUPS[g].some((c) => rows[i][C[c]] !== null)) k = i; a[i] = k; }
        this.last[g] = a;
      }
      // running flight values (what LocalState.flight would hold at row i)
      this.cum = [];
      const f = { max_speed_kmh: 0, max_dist_m: 0, max_alt_rel_m: null, path_m: 0, time_s: 0 };
      let prev = null, prevT = null;
      this.track = []; // [lat, lon, alt, rowIndex], 2 m apart like LocalState
      for (let i = 0; i < n; i++) {
        const r = rows[i];
        if (prevT !== null && r[C.armed]) f.time_s += Math.min(1, r[C.t_s] - prevT);
        prevT = r[C.t_s];
        if (num(r[C.speed_kmh]) && r[C.speed_kmh] > f.max_speed_kmh) f.max_speed_kmh = r[C.speed_kmh];
        const d = this.distAt(i);
        if (num(d) && d > f.max_dist_m) f.max_dist_m = d;
        if (num(r[C.alt_m]) && (f.max_alt_rel_m === null || r[C.alt_m] > f.max_alt_rel_m)) f.max_alt_rel_m = r[C.alt_m];
        if (num(r[C.lat]) && num(r[C.lon]) && !(r[C.sats] !== null && r[C.sats] < 4)) {
          const step = prev ? distanceM(prev[0], prev[1], r[C.lat], r[C.lon]) : Infinity;
          if (step >= 2) {
            if (prev) f.path_m += step;
            prev = [r[C.lat], r[C.lon]];
            this.track.push([r[C.lat], r[C.lon], num(r[C.gps_alt_m]) ? r[C.gps_alt_m] : 0, i]);
          }
        }
        this.cum.push(Object.assign({}, f));
      }
    }

    distAt(i) {
      const r = this.rows[i];
      if (num(r[C.dist_home_m])) return r[C.dist_home_m];
      if (this.home && num(r[C.lat])) return distanceM(this.home.lat, this.home.lon, r[C.lat], r[C.lon]);
      return null;
    }

    index(t) { // last row with t_s <= t
      let lo = 0, hi = this.t.length - 1;
      if (t <= this.t[0]) return 0;
      while (lo < hi) { const m = (lo + hi + 1) >> 1; if (this.t[m] <= t) lo = m; else hi = m - 1; }
      return lo;
    }

    // number of track points up to time t
    trackCount(t) {
      const i = this.index(t);
      let lo = 0, hi = this.track.length;
      while (lo < hi) { const m = (lo + hi) >> 1; if (this.track[m][3] <= i) lo = m + 1; else hi = m; }
      return lo;
    }

    snapshot(t, wallClock) {
      const i = this.index(t);
      const rows = this.rows;
      const r = rows[i];
      const age = (g) => { const k = this.last[g][i]; return k < 0 ? null : Math.round((t - this.t[k]) * 100) / 100; };
      const at = (g) => { const k = this.last[g][i]; return k < 0 ? null : rows[k]; };
      const out = { t: wallClock || Date.now() / 1000, replay: true,
        conn: { source: 'replay', connected: true, error: null, last_rx_age: 0 } };
      const g = at('gps');
      out.gps = g ? { lat: g[C.lat], lon: g[C.lon], alt: num(g[C.gps_alt_m]) ? g[C.gps_alt_m] : 0, gs: num(g[C.speed_kmh]) ? g[C.speed_kmh] : 0,
        hdg: num(g[C.heading]) ? g[C.heading] : 0, sats: num(g[C.sats]) ? g[C.sats] : 8, age: age('gps') } : null;
      const a = at('att');
      out.att = a ? { pitch: a[C.pitch] ?? 0, roll: a[C.roll] ?? 0, yaw: out.gps ? out.gps.hdg : 0, age: age('att') } : null;
      const b = at('bat');
      out.bat = b ? { v: b[C.volts] ?? 0, a: b[C.amps] ?? 0, mah: b[C.mah] ?? 0, pct: 0, age: age('bat') } : null;
      const f = at('rf');
      out.rf = f ? { rssi1: f[C.rssi1] ?? 0, rssi2: f[C.rssi2] ?? 0, lq: f[C.lq] ?? 0, snr: f[C.snr] ?? 0, txpwr: f[C.tx_mw] ?? 0, age: age('rf') } : null;
      const m = at('mode');
      out.mode = m ? { m: m[C.mode], age: age('mode') } : null;
      // altitude and vertical speed: as a baro (the home altitude is not always known)
      const al = at('alt'), vs = at('vs');
      out.baro = al || vs ? { alt: al ? al[C.alt_m] : null, vs: vs ? vs[C.vspeed_ms] : null, age: Math.min(age('alt') ?? 99, age('vs') ?? 99) } : null;
      out.vario = vs ? { vs: vs[C.vspeed_ms], age: age('vs') } : null;
      const h = this.home;
      if (h) {
        const trk = { mode: 'auto', home: true, hlat: h.lat, hlon: h.lon, halt: num(h.alt) ? h.alt : 0, hsrc: 'drone', tracking: false, gps_age: 0,
          pan: 90, tilt: 0, tpan: 90, ttilt: 0, flip: false, az: null, el: null, dist: null, dist3d: null, age: 0 };
        if (out.gps) {
          const dist = distanceM(h.lat, h.lon, out.gps.lat, out.gps.lon), dalt = out.gps.alt - trk.halt;
          Object.assign(trk, { dist, dist3d: Math.hypot(dist, dalt), az: bearingDeg(h.lat, h.lon, out.gps.lat, out.gps.lon),
            el: Math.max(0, Math.min(90, deg(Math.atan2(dalt, Math.max(dist, 0.1))))) });
          // the map draws the home from the trk: with "alt above home" the HUD needs gps.alt - halt = alt_m
          if (num(r[C.alt_m]) && !num(rows[i][C.home_alt_m])) trk.halt = out.gps.alt - r[C.alt_m];
        }
        out.trk = trk;
      } else { // T-HMI log: no home position, but the distance to it is in the file
        const dk = this.last.dist[i];
        out.trk = { mode: 'auto', home: false, hsrc: 'none', tracking: false, pan: 90, tilt: 0, tpan: 90, ttilt: 0, flip: false,
          az: null, el: null, dist: dk >= 0 && t - this.t[dk] < 3 ? rows[dk][C.dist_home_m] : null, dist3d: null, age: 0 };
      }
      for (const k of ['stat', 'hello', 'cfg', 'tgps', 'sens']) out[k] = null;
      const c = this.cum[i];
      out.flight = { max_speed_kmh: c.max_speed_kmh, max_dist_m: c.max_dist_m, max_alt_rel_m: c.max_alt_rel_m, path_m: Math.round(c.path_m),
        time_s: Math.round(c.time_s * 10) / 10, armed: !!r[C.armed] };
      out.track_n = this.trackCount(t);
      return out;
    }
  }

  const exported = { COLS, THMI_COLS, C, rowFromSnapshot, toCsv, csvHeader, csvLine, parseCsv, stats, toGpx, homeOf, Recorder, Replay };
  if (typeof module !== 'undefined' && module.exports) { module.exports = exported; return; }

  // ============================================================================================== browser part
  // ------------------------------------------------------------------------------------------- IndexedDB
  const DB_NAME = 'esptracker-flights';
  class Store {
    open() {
      if (this.db) return Promise.resolve(this.db);
      return new Promise((resolve, reject) => {
        const rq = indexedDB.open(DB_NAME, 1);
        rq.onupgradeneeded = () => {
          const db = rq.result;
          db.createObjectStore('flights', { keyPath: 'id', autoIncrement: true });
          db.createObjectStore('chunks', { keyPath: ['flight', 'seq'] });
        };
        rq.onsuccess = () => { this.db = rq.result; resolve(this.db); };
        rq.onerror = () => reject(rq.error);
      });
    }
    async tx(stores, mode, fn) {
      const db = await this.open();
      return new Promise((resolve, reject) => {
        const t = db.transaction(stores, mode);
        let out;
        t.oncomplete = () => resolve(out);
        t.onerror = () => reject(t.error);
        t.onabort = () => reject(t.error || new Error('storage aborted'));
        out = fn(...stores.map((s) => t.objectStore(s)));
      });
    }
    req(r) { return new Promise((resolve, reject) => { r.onsuccess = () => resolve(r.result); r.onerror = () => reject(r.error); }); }
    async create(meta) {
      let id;
      await this.tx(['flights'], 'readwrite', (f) => { this.req(f.add(meta)).then((k) => { id = k; }); });
      return id;
    }
    put(meta) { return this.tx(['flights'], 'readwrite', (f) => { f.put(meta); }); }
    append(id, seq, rows) { return this.tx(['chunks'], 'readwrite', (c) => { c.put({ flight: id, seq, rows }); }); }
    async list() {
      let all = [];
      await this.tx(['flights'], 'readonly', (f) => { this.req(f.getAll()).then((a) => { all = a; }); });
      return all.sort((a, b) => b.start - a.start);
    }
    async get(id) {
      let meta = null, chunks = [];
      await this.tx(['flights', 'chunks'], 'readonly', (f, c) => {
        this.req(f.get(id)).then((m) => { meta = m; });
        this.req(c.getAll(IDBKeyRange.bound([id, 0], [id, Infinity]))).then((a) => { chunks = a; });
      });
      chunks.sort((a, b) => a.seq - b.seq);
      return { meta, rows: [].concat(...chunks.map((k) => k.rows)) };
    }
    remove(id) {
      return this.tx(['flights', 'chunks'], 'readwrite', (f, c) => { f.delete(id); c.delete(IDBKeyRange.bound([id, 0], [id, Infinity])); });
    }
  }

  // ------------------------------------------------------------------------------------------- session (recording)
  // Station-local calls tick() with each live snapshot (10 Hz) and asks frame() for what to show.
  const PREF = 'esptracker.flightlog.auto';
  const fmtDur = (s) => { s = Math.max(0, Math.round(s)); const m = Math.floor(s / 60); return m >= 60 ? `${Math.floor(m / 60)} h ${String(m % 60).padStart(2, '0')}` : `${m}:${String(s % 60).padStart(2, '0')}`; };
  const fmtDist = (m) => (!num(m) ? '–' : m >= 1000 ? (m / 1000).toFixed(2) + ' km' : Math.round(m) + ' m');
  const fmtDate = (ms) => new Date(ms).toLocaleString([], { year: 'numeric', month: '2-digit', day: '2-digit', hour: '2-digit', minute: '2-digit' });
  const fileStamp = (ms) => { const d = new Date(ms), p = (n) => String(n).padStart(2, '0'); return `${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}-${p(d.getHours())}${p(d.getMinutes())}`; };

  class Session {
    constructor() {
      this.store = new Store();
      this.rec = new Recorder();
      this.auto = (() => { try { return localStorage.getItem(PREF) !== 'off'; } catch (_) { return true; } })();
      this.cur = null;        // {id, meta, buf, seq, rows}
      this.replay = null;     // {model, t, playing, speed, lastWall, gen}
      this.gen = 0;
      this.ui = null;
      this.failed = false;
    }

    // ---- recording
    tick(s) {
      const now = Date.now() / 1000;
      if (!this.auto && !this.cur) return;
      const act = this.rec.tick(s, now);
      if (!act) return;
      if (act.start) this.begin(now);
      if (act.row && this.cur) {
        this.cur.buf.push(act.row);
        this.cur.rows.push(act.row);
        if (this.cur.buf.length >= 25) this.flush(); // every 5 s: little is lost if the tab is killed
      }
      if (act.stop) this.end();
      if (this.ui) this.ui.status();
    }

    begin(now) {
      const meta = { start: Math.round(now * 1000), source: 'cockpit', name: '', rows: 0, stats: stats([]), recording: true };
      this.cur = { id: null, meta, buf: [], seq: 0, rows: [], pending: this.store.create(meta).then((id) => { this.cur && (this.cur.id = id); meta.id = id; return id; }) };
      this.cur.pending.catch((e) => this.fail(e));
      if (navigator.storage && navigator.storage.persist) navigator.storage.persist().catch(() => {});
    }

    async flush(final) {
      const c = this.cur;
      if (!c) return;
      const rows = c.buf;
      c.buf = [];
      try {
        const id = await c.pending;
        if (rows.length) await this.store.append(id, c.seq++, rows);
        c.meta.rows = c.rows.length;
        c.meta.stats = stats(c.rows);
        c.meta.home = homeOf(c.rows);
        if (final) c.meta.recording = false;
        await this.store.put(c.meta);
      } catch (e) { this.fail(e); }
    }

    end() {
      const c = this.cur;
      if (!c) return;
      this.flush(true).then(() => { if (this.ui) this.ui.refresh(); });
      this.cur = null;
    }

    fail(e) {
      if (!this.failed) console.warn('flight log: storage failed', e);
      this.failed = true;
      if (this.ui) this.ui.status();
    }

    setAuto(on) {
      this.auto = on;
      try { localStorage.setItem(PREF, on ? 'on' : 'off'); } catch (_) {}
      if (!on && this.cur) { this.rec.active = false; this.end(); }
    }

    // ---- replay
    startReplay(model) {
      this.gen += 1;
      this.replay = { model, t: 0, playing: true, speed: 1, lastWall: performance.now(), gen: 'replay' + this.gen, sent: 0 };
    }
    stopReplay() { this.replay = null; }

    // What to show now: null = the live link, else {state, track} for app.js
    frame() {
      const r = this.replay;
      if (!r) return null;
      const wall = performance.now();
      if (r.playing) {
        r.t += ((wall - r.lastWall) / 1000) * r.speed;
        if (r.t >= r.model.duration) { r.t = r.model.duration; r.playing = false; }
      }
      r.lastWall = wall;
      const n = r.model.trackCount(r.t);
      let reset = false, pts;
      if (n < r.sent) { reset = true; r.gen = 'replay' + (++this.gen); pts = r.model.track.slice(0, n); }
      else pts = r.model.track.slice(r.sent, n);
      r.sent = n;
      if (this.ui) this.ui.replayTick();
      return { state: r.model.snapshot(r.t), track: { gen: r.gen, next: n, reset, pts: pts.map((p) => [p[0], p[1], p[2]]) }, console: [] };
    }
  }

  // ------------------------------------------------------------------------------------------- UI
  const CSS = `
#flights-btn{font:inherit;text-align:left;cursor:pointer;color:inherit;background:var(--panel,#1d232b)}
#fl-panel{position:fixed;inset:0;z-index:3000;background:rgba(8,11,15,.72);display:flex;align-items:center;justify-content:center}
#fl-panel .box{background:var(--bezel,#1d232b);border:1px solid var(--line,#3b4653);border-radius:6px;width:min(860px,96vw);max-height:90vh;display:flex;flex-direction:column}
#fl-panel header{display:flex;align-items:center;gap:10px;padding:10px 14px;border-bottom:1px solid var(--line,#3b4653)}
#fl-panel header h2{font-size:16px;margin:0;flex:1}
#fl-panel .bar{display:flex;flex-wrap:wrap;gap:8px;align-items:center;padding:10px 14px;border-bottom:1px solid var(--line,#3b4653)}
#fl-panel .list{overflow:auto;padding:4px 14px 12px}
#fl-panel table{width:100%;border-collapse:collapse;font-size:13px}
#fl-panel th{color:var(--muted,#8e9cab);font-weight:400;text-align:left;padding:6px 6px;border-bottom:1px solid var(--line,#3b4653);white-space:nowrap}
#fl-panel td{padding:6px;border-bottom:1px solid var(--panel-2,#2e3843);white-space:nowrap;font-family:var(--num)}
#fl-panel td.act{text-align:right}
#fl-panel td.act button{margin-left:4px}
#fl-panel .empty{color:var(--muted,#8e9cab);padding:18px 4px}
#fl-panel .rec{color:var(--red,#ff4d4d)}
#fl-panel .fl-note{color:var(--muted,#8e9cab);font-size:12px;padding:0 14px 10px}
#fl-replay{position:fixed;left:50%;transform:translateX(-50%);bottom:calc(var(--bottom-h,54px) + 8px);z-index:2500;display:flex;gap:8px;align-items:center;
  background:rgba(29,35,43,.95);border:1px solid var(--cyan,#4fd6ff);border-radius:6px;padding:6px 10px;width:min(720px,94vw)}
#fl-replay input[type=range]{flex:1;min-width:80px;accent-color:var(--cyan,#4fd6ff)}
#fl-replay .lbl{font:700 13px var(--num);color:var(--cyan,#4fd6ff);white-space:nowrap}
#fl-replay .name{font-size:12px;color:var(--muted,#8e9cab);max-width:150px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
@media (max-width:700px){#fl-panel .hide-s{display:none}#fl-replay .name{display:none}}`;

  function el(tag, attrs, ...kids) {
    const e = document.createElement(tag);
    for (const [k, v] of Object.entries(attrs || {})) {
      if (k === 'on') for (const [ev, fn] of Object.entries(v)) e.addEventListener(ev, fn);
      else if (k === 'class') e.className = v;
      else if (v !== undefined && v !== null && v !== false) e.setAttribute(k, v === true ? '' : v);
    }
    for (const k of kids) e.append(k);
    return e;
  }

  function download(name, text, type) {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([text], { type }));
    a.download = name;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  }

  class FlightsUI {
    constructor(session) {
      this.s = session;
      session.ui = this;
      const css = document.createElement('style');
      css.textContent = CSS;
      document.head.appendChild(css);
      this.btn = el('button', { id: 'flights-btn', type: 'button', class: 'ann', title: 'Flight recordings', on: { click: () => this.open() } },
        el('b', {}, 'Flights'), el('span', {}, '–'));
      const anchor = document.getElementById('usb-btn') || document.getElementById('a-conn');
      if (anchor) anchor.parentNode.insertBefore(this.btn, anchor.nextSibling);
      this.panel = null;
      this.bar = null;
      this.status();
    }

    status() {
      const s = this.s, span = this.btn.lastElementChild;
      let text = '–', cls = 'ann';
      if (s.replay) { text = 'REPLAY'; cls += ' info'; }
      else if (s.failed) { text = 'no storage'; cls += ' caution'; }
      else if (s.cur) { text = 'REC ' + fmtDur(s.cur.rows.length ? s.cur.rows[s.cur.rows.length - 1][C.t_s] : 0); cls += ' warning'; }
      else if (!s.auto) text = 'off';
      else text = 'auto';
      if (span.textContent !== text) span.textContent = text;
      if (this.btn.className !== cls) this.btn.className = cls;
      if (this.panel && this.recCell) this.recCell.textContent = s.cur ? 'recording ' + fmtDur(s.cur.rows.length ? s.cur.rows[s.cur.rows.length - 1][C.t_s] : 0) : '';
    }

    async open() {
      if (this.panel) return;
      const file = el('input', { type: 'file', accept: '.csv,text/csv', multiple: true, class: 'hidden', on: { change: (e) => this.importFiles(e.target.files) } });
      const auto = el('input', { type: 'checkbox', id: 'fl-auto' });
      auto.checked = this.s.auto;
      auto.onchange = () => { this.s.setAuto(auto.checked); this.status(); };
      this.recCell = el('span', { class: 'rec' });
      this.list = el('div', { class: 'list' });
      this.usage = el('span', { class: 'muted' });
      this.panel = el('div', { id: 'fl-panel', on: { click: (e) => { if (e.target === this.panel) this.close(); } } },
        el('div', { class: 'box' },
          el('header', {}, el('h2', {}, 'Flights'), this.recCell, el('button', { type: 'button', on: { click: () => this.close() } }, 'Close')),
          el('div', { class: 'bar' },
            el('label', {}, auto, ' Record each flight (from arming to 10 s after disarming)'),
            el('span', { style: 'flex:1' }),
            el('button', { type: 'button', title: 'CSV files of the T-HMI (/fpvlog on its SD card) or exported from here', on: { click: () => file.click() } }, 'Import CSV…'),
            file),
          this.list,
          el('div', { class: 'fl-note' }, 'Kept in this browser on this device. CSV: the same columns as the T-HMI flight log. ', this.usage)));
      document.body.appendChild(this.panel);
      this.status();
      await this.refresh();
    }

    close() { if (this.panel) { this.panel.remove(); this.panel = null; this.recCell = null; } }

    async refresh() {
      if (!this.panel) return;
      let flights = [];
      try { flights = await this.s.store.list(); } catch (e) { this.list.replaceChildren(el('div', { class: 'empty' }, 'Storage not available: ' + e.message)); return; }
      if (navigator.storage && navigator.storage.estimate) {
        navigator.storage.estimate().then((u) => { this.usage.textContent = `Storage used: ${(u.usage / 1e6).toFixed(1)} MB.`; }).catch(() => {});
      }
      if (!flights.length) {
        this.list.replaceChildren(el('div', { class: 'empty' }, 'No flight yet. Recordings start by themselves when the drone arms (try ?sim), or import a T-HMI log.'));
        return;
      }
      const head = el('tr', {}, ...['Date', 'Duration', 'Max dist', 'Max alt', 'Max speed', 'Used', ''].map((h, i) => el('th', { class: i >= 3 && i <= 5 ? 'hide-s' : '' }, h)));
      const rows = flights.map((f) => {
        const st = f.stats || {};
        const name = f.name ? ` · ${f.name}` : '';
        return el('tr', {},
          el('td', {}, fmtDate(f.start) + name + (f.source === 'import' ? ' (T-HMI)' : '') + (f.recording ? (this.s.cur && this.s.cur.meta.id === f.id ? ' (recording)' : ' (cut)') : '')),
          el('td', {}, fmtDur(st.duration_s || 0)),
          el('td', {}, fmtDist(st.max_dist_m)),
          el('td', { class: 'hide-s' }, num(st.max_alt_m) ? Math.round(st.max_alt_m) + ' m' : '–'),
          el('td', { class: 'hide-s' }, num(st.max_speed_kmh) ? Math.round(st.max_speed_kmh) + ' km/h' : '–'),
          el('td', { class: 'hide-s' }, num(st.mah) ? st.mah + ' mAh' : '–'),
          el('td', { class: 'act' },
            el('button', { type: 'button', class: 'small', title: 'Replay in the cockpit', on: { click: () => this.replay(f) } }, '▶ Replay'),
            el('button', { type: 'button', class: 'small', on: { click: () => this.exportCsv(f) } }, 'CSV'),
            el('button', { type: 'button', class: 'small', on: { click: () => this.exportGpx(f) } }, 'GPX'),
            el('button', { type: 'button', class: 'small quiet', title: 'Delete', on: { click: () => this.remove(f) } }, '✕')));
      });
      this.list.replaceChildren(el('table', {}, el('thead', {}, head), el('tbody', {}, ...rows)));
    }

    fileBase(f) { return 'flight-' + fileStamp(f.start) + (f.name ? '-' + f.name.replace(/[^\w.-]+/g, '_') : ''); }

    async exportCsv(f) {
      const { rows } = await this.s.store.get(f.id);
      download(this.fileBase(f) + '.csv', toCsv(rows), 'text/csv');
    }

    async exportGpx(f) {
      const { rows } = await this.s.store.get(f.id);
      download(this.fileBase(f) + '.gpx', toGpx(rows, this.fileBase(f), f.source === 'import' ? null : f.start), 'application/gpx+xml');
    }

    async remove(f) {
      if (!confirm('Delete the flight of ' + fmtDate(f.start) + '?')) return;
      await this.s.store.remove(f.id);
      this.refresh();
    }

    async importFiles(files) {
      const errors = [];
      for (const file of Array.from(files || [])) {
        try {
          const rows = parseCsv(await file.text());
          const st = stats(rows);
          // the T-HMI has no clock: its files carry a meaningless date (1980…); then the import time
          const end = file.lastModified && file.lastModified > Date.UTC(2020, 0, 1) ? file.lastModified : Date.now();
          await this.s.store.create({ start: end - st.duration_s * 1000, source: 'import',
            name: file.name.replace(/\.csv$/i, ''), rows: rows.length, stats: st, home: homeOf(rows), recording: false })
            .then((id) => this.s.store.append(id, 0, rows));
        } catch (e) { errors.push(file.name + ': ' + e.message); }
      }
      if (errors.length) alert('Not imported:\n' + errors.join('\n'));
      this.refresh();
    }

    async replay(f) {
      const { meta, rows } = await this.s.store.get(f.id);
      let model;
      try { model = new Replay(rows, { home: meta.home }); } catch (e) { alert(e.message); return; }
      this.close();
      this.s.startReplay(model);
      this.showBar(meta);
      this.status();
    }

    showBar(meta) {
      if (this.bar) this.bar.remove();
      const r = this.s.replay;
      this.play = el('button', { type: 'button', class: 'small', on: { click: () => { const x = this.s.replay; if (!x) return; if (x.t >= x.model.duration) x.t = 0; x.playing = !x.playing; this.replayTick(); } } }, 'Pause');
      this.slider = el('input', { type: 'range', min: 0, max: Math.max(1, Math.round(r.model.duration * 10)), value: 0, step: 1,
        on: { input: () => { const x = this.s.replay; if (x) { x.t = this.slider.value / 10; this.seeking = true; } }, change: () => { this.seeking = false; } } });
      this.lbl = el('span', { class: 'lbl' }, '0:00');
      const speed = el('select', { title: 'Speed', on: { change: (e) => { if (this.s.replay) this.s.replay.speed = +e.target.value; } } },
        ...[1, 2, 4, 8, 16].map((v) => el('option', { value: v }, v + '×')));
      this.bar = el('div', { id: 'fl-replay' },
        el('span', { class: 'lbl' }, 'REPLAY'), el('span', { class: 'name' }, fmtDate(meta.start)),
        this.play, this.slider, this.lbl, speed,
        el('button', { type: 'button', class: 'small', title: 'Back to the live link', on: { click: () => this.exitReplay() } }, 'Live'));
      document.body.appendChild(this.bar);
    }

    replayTick() {
      const r = this.s.replay;
      if (!r || !this.bar) return;
      if (!this.seeking) this.slider.value = Math.round(r.t * 10);
      const t = `${fmtDur(r.t)} / ${fmtDur(r.model.duration)}`;
      if (this.lbl.textContent !== t) this.lbl.textContent = t;
      const p = r.playing ? 'Pause' : 'Play';
      if (this.play.textContent !== p) this.play.textContent = p;
    }

    exitReplay() {
      this.s.stopReplay();
      if (this.bar) { this.bar.remove(); this.bar = null; }
      this.status();
    }
  }

  root.FlightLog = Object.assign({ Store, Session, FlightsUI }, exported);
})(typeof window !== 'undefined' ? window : globalThis);
