// Stand-alone transport for the cockpit page: the browser reads the tracker board's USB port itself, no ground station
// program. Built into the web app in place of the backend's static/station.js (see build.sh); app.js is unchanged.
//
//  * USB serial through the Web Serial API (Chrome / Edge on a computer), else through WebUSB with the USB serial
//    drivers of ESP Web Tools (Chrome on Android): CDC-ACM (ESP32-C3 / S2 / S3 native USB), CP210x, CH34x, FTDI.
//    They keep DTR and RTS low when opening, so the ESP is not reset into its bootloader.
//  * The board runs the esp-tracker firmware (servos optional) and prints one JSON event per line, as for the
//    Python backend. This file rebuilds the same state snapshot as backend/esptracker/state.py.
//  * ?sim (or ?sim=lat,lon) replaces the board with a simulated tracker and drone.
//  * Weather straight from Open-Meteo (CORS allowed), last answer kept in localStorage.
//  * Flight recordings and replay: flightlog.js (window.FlightLog), fed with each snapshot.
//
// The pure parts (LocalState, weather normalisation, command checks) are exported for the Node tests (tests/).
(function (root) {
  'use strict';

  const VERSION = '0.3.0-web';
  const OSM_TILE_URL = 'https://tile.openstreetmap.org/{z}/{x}/{y}.png';
  const num = (v) => typeof v === 'number' && Number.isFinite(v);

  // ---------------------------------------------------------------------------------------------- geo
  const R = 6371000;
  const rad = (d) => (d * Math.PI) / 180;
  const deg = (r) => (r * 180) / Math.PI;
  const wrap360 = (d) => ((d % 360) + 360) % 360;
  function distanceM(lat1, lon1, lat2, lon2) {
    const p1 = rad(lat1), p2 = rad(lat2), dp = rad(lat2 - lat1), dl = rad(lon2 - lon1);
    const a = Math.sin(dp / 2) ** 2 + Math.cos(p1) * Math.cos(p2) * Math.sin(dl / 2) ** 2;
    return 2 * R * Math.asin(Math.min(1, Math.sqrt(a)));
  }
  function bearingDeg(lat1, lon1, lat2, lon2) {
    const p1 = rad(lat1), p2 = rad(lat2), dl = rad(lon2 - lon1);
    return wrap360(deg(Math.atan2(Math.sin(dl) * Math.cos(p2), Math.cos(p1) * Math.sin(p2) - Math.sin(p1) * Math.cos(p2) * Math.cos(dl))));
  }
  function offsetPosition(lat, lon, east, north) {
    return [lat + deg(north / R), lon + deg(east / (R * Math.cos(rad(lat))))];
  }

  // ---------------------------------------------------------------------------------------------- state
  // Same as backend/esptracker/state.py: firmware event name -> key in the snapshot
  const EVENT_KEYS = {
    gps: 'gps', bat: 'bat', link: 'rf', att: 'att', vario: 'vario', baro: 'baro', mode: 'mode', trk: 'trk',
    stat: 'stat', hello: 'hello', cfg: 'cfg', tgps: 'tgps', sens: 'sens',
  };
  const DISARMED_MODES = ['OK', 'WAIT', '!ERR'];
  const MIN_TRACK_SATS = 4;
  const MIN_TRACK_STEP_M = 2.0;

  function isArmed(mode) {
    if (typeof mode !== 'string' || !mode) return null;
    const m = mode.trim();
    return !(m.endsWith('*') || DISARMED_MODES.includes(m.toUpperCase()));
  }

  class LocalState {
    constructor(clock, trackMax = 50000, consoleMax = 300) {
      this.clock = clock || (() => Date.now() / 1000);
      this.trackMax = trackMax;
      this.consoleMax = consoleMax;
      this.data = {};
      this.tRx = {};
      this.conn = { source: '', connected: false, error: null, last_rx: null };
      this.console = [];
      this.consoleSeq = 0;
      this.track = [];
      this.trackTotal = 0;
      this.trackGen = 0;
      this.lastPt = null;
      this.flight = LocalState.newFlight();
      this.armedSince = null;
      this.listeners = [];
    }

    static newFlight() { return { max_speed_kmh: 0, max_dist_m: 0, max_alt_rel_m: null, path_m: 0, time_s: 0 }; }

    setLink(source, connected, error = null) {
      Object.assign(this.conn, { source, connected, error });
      if (!connected) this.conn.last_rx = null;
    }

    ingestLine(line) {
      line = line.trim();
      if (!line) return;
      if (line.startsWith('{')) {
        let ev = null;
        try { ev = JSON.parse(line); } catch (_) { ev = null; }
        if (ev && typeof ev === 'object' && !Array.isArray(ev) && 'e' in ev) { this.ingest(ev); return; }
      }
      this.logConsole('raw', line);
    }

    ingest(event, t) {
      const now = t === undefined ? this.clock() : t;
      const name = event.e;
      this.conn.last_rx = now;
      if (Object.prototype.hasOwnProperty.call(EVENT_KEYS, name)) {
        const key = EVENT_KEYS[name];
        const body = {};
        for (const k of Object.keys(event)) if (k !== 'e' && k !== 'ms') body[k] = event[k];
        this.data[key] = body;
        this.tRx[key] = now;
        if (name === 'gps') this.onGps(body);
        else if (name === 'trk') this.onTrk(body);
        else if (name === 'mode') this.onMode(body, now);
      } else if (name === 'ack') this.logConsole('ack', String(event.cmd ?? ''));
      else if (name === 'err') this.logConsole('err', String(event.msg ?? ''));
      else if (name === 'help') this.logConsole('help', String(event.text ?? ''));
      for (const fn of this.listeners) fn(event, now);
    }

    onGps(g) {
      if (num(g.gs) && g.gs > this.flight.max_speed_kmh) this.flight.max_speed_kmh = g.gs;
      const { lat, lon, alt } = g;
      const sats = g.sats || 0;
      if (!num(lat) || !num(lon) || (lat === 0 && lon === 0) || sats < MIN_TRACK_SATS) return;
      if (this.lastPt) {
        const step = distanceM(this.lastPt[0], this.lastPt[1], lat, lon);
        if (step < MIN_TRACK_STEP_M) return;
        this.flight.path_m += step;
      }
      this.lastPt = [lat, lon];
      this.track.push([lat, lon, num(alt) ? alt : 0]);
      if (this.track.length > this.trackMax) this.track.shift();
      this.trackTotal += 1;
      const trk = this.data.trk;
      if (trk && trk.home && num(alt) && num(trk.halt)) {
        const rel = alt - trk.halt;
        if (this.flight.max_alt_rel_m === null || rel > this.flight.max_alt_rel_m) this.flight.max_alt_rel_m = rel;
      }
    }

    onMode(m, now) {
      const armed = isArmed(m.m);
      if (armed && this.armedSince === null) this.armedSince = now;
      else if (!armed && this.armedSince !== null) { this.flight.time_s += now - this.armedSince; this.armedSince = null; }
    }

    onTrk(trk) {
      if (num(trk.dist) && trk.dist > this.flight.max_dist_m) this.flight.max_dist_m = trk.dist;
    }

    logConsole(kind, text) {
      this.consoleSeq += 1;
      this.console.push({ seq: this.consoleSeq, t: this.clock(), kind, text });
      if (this.console.length > this.consoleMax) this.console.shift();
    }

    consoleSince(seq) { return [this.consoleSeq, this.console.filter((c) => c.seq > seq)]; }

    trackSince(gen, idx) {
      const reset = gen !== this.trackGen;
      if (reset) idx = 0;
      const offset = this.trackTotal - this.track.length;
      if (idx < offset) idx = offset;
      return [this.trackGen, this.trackTotal, reset, this.track.slice(idx - offset)];
    }

    clearTrack() {
      this.track = [];
      this.trackTotal = 0;
      this.trackGen += 1;
      this.lastPt = null;
      this.flight = LocalState.newFlight();
      if (this.armedSince !== null) this.armedSince = this.clock();
    }

    snapshot() {
      const now = this.clock();
      const round2 = (x) => Math.round(x * 100) / 100;
      const out = { t: now };
      const conn = Object.assign({}, this.conn);
      const last = conn.last_rx;
      delete conn.last_rx;
      conn.last_rx_age = last === null ? null : round2(now - last);
      out.conn = conn;
      for (const key of Object.values(EVENT_KEYS)) {
        const body = this.data[key];
        out[key] = body === undefined ? null : Object.assign({}, body, { age: round2(now - this.tRx[key]) });
      }
      const flight = Object.assign({}, this.flight);
      flight.armed = this.data.mode ? isArmed(this.data.mode.m) : null;
      if (this.armedSince !== null) flight.time_s += Math.max(0, now - this.armedSince);
      flight.time_s = Math.round(flight.time_s * 10) / 10;
      out.flight = flight;
      out.track_n = this.trackTotal;
      return out;
    }
  }

  // ---------------------------------------------------------------------------------------------- commands
  const ALLOWED_VERBS = ['HELP', 'PING', 'STATUS', 'BIND', 'UID', 'HOME', 'MODE', 'AIM', 'SET', 'SAVE', 'FACTORY', 'REBOOT', 'CAL'];
  const MAX_COMMAND_LEN = 100;
  function validateCommand(line) {
    if (typeof line !== 'string') throw new Error('command must be a string');
    if (/[\r\n\0]/.test(line)) throw new Error('command must be a single line');
    line = line.trim();
    if (!line) throw new Error('empty command');
    if (line.length > MAX_COMMAND_LEN) throw new Error('command too long');
    const verb = line.split(/\s+/)[0].toUpperCase();
    if (!ALLOWED_VERBS.includes(verb)) throw new Error(`unknown command '${verb.slice(0, 20)}'`);
    return line;
  }
  const displayCommand = (line) => (line.split(/\s+/)[0].toUpperCase() === 'BIND' ? 'BIND ********' : line);

  // ---------------------------------------------------------------------------------------------- weather
  // Port of backend/esptracker/weather.py (Open-Meteo, CC BY 4.0).
  const WX_API = 'https://api.open-meteo.com/v1/forecast';
  const WX_TTL_S = 15 * 60;
  const HEIGHT_LEVELS_M = [10, 80, 120, 180];
  const PRESSURE_LEVELS_HPA = [1000, 975, 950, 925, 900, 850, 800, 700];
  const MAX_PROFILE_AGL_M = 3500;
  const SURFACE_VARS = ['temperature_2m', 'dew_point_2m', 'relative_humidity_2m', 'precipitation_probability', 'precipitation',
    'weather_code', 'cloud_cover', 'cloud_cover_low', 'cloud_cover_mid', 'cloud_cover_high', 'visibility', 'wind_gusts_10m',
    'cape', 'freezing_level_height', 'pressure_msl', 'is_day'];

  function weatherUrl(lat, lon) {
    let hourly = SURFACE_VARS.slice();
    for (const h of HEIGHT_LEVELS_M) hourly.push(`wind_speed_${h}m`, `wind_direction_${h}m`);
    for (const p of PRESSURE_LEVELS_HPA) hourly.push(`wind_speed_${p}hPa`, `wind_direction_${p}hPa`, `geopotential_height_${p}hPa`);
    const q = new URLSearchParams({
      latitude: lat.toFixed(4), longitude: lon.toFixed(4), hourly: hourly.join(','), daily: 'sunrise,sunset',
      wind_speed_unit: 'kmh', timeformat: 'unixtime', timezone: 'auto', forecast_days: '2',
    });
    return WX_API + '?' + q.toString().replace(/%2C/g, ',');
  }

  const numOrNull = (v) => (num(v) && typeof v !== 'boolean' ? v : null);
  const col = (hourly, key, i) => { const a = hourly[key]; return Array.isArray(a) && i < a.length ? numOrNull(a[i]) : null; };
  const cloudBase = (t, d) => (t === null || d === null ? null : Math.max(0, (t - d) * 125));

  function windProfile(hourly, i, elevation) {
    const rows = [];
    for (const h of HEIGHT_LEVELS_M) {
      const spd = col(hourly, `wind_speed_${h}m`, i), d = col(hourly, `wind_direction_${h}m`, i);
      if (spd !== null) rows.push({ agl: h, speed: spd, dir: d, src: 'height' });
    }
    const top = rows.reduce((m, r) => Math.max(m, r.agl), 0);
    if (elevation !== null) {
      for (const p of PRESSURE_LEVELS_HPA) {
        const gph = col(hourly, `geopotential_height_${p}hPa`, i);
        const spd = col(hourly, `wind_speed_${p}hPa`, i), d = col(hourly, `wind_direction_${p}hPa`, i);
        if (gph === null || spd === null) continue;
        const agl = gph - elevation;
        if (agl <= top + 50 || agl > MAX_PROFILE_AGL_M) continue;
        rows.push({ agl: Math.round(agl), speed: spd, dir: d, src: `${p} hPa` });
      }
    }
    rows.sort((a, b) => a.agl - b.agl);
    return rows;
  }

  function normaliseWeather(raw, now, hours = 24) {
    if (raw.error) throw new Error(String(raw.reason || 'Open-Meteo error'));
    const hourly = raw.hourly;
    if (!hourly || !Array.isArray(hourly.time)) throw new Error('unexpected Open-Meteo answer (no hourly data)');
    const times = hourly.time;
    const elevation = numOrNull(raw.elevation);
    let start = times.findIndex((t) => num(t) && t + 3600 > now);
    if (start < 0) start = Math.max(0, times.length - 1);
    const out = [];
    for (let i = start; i < Math.min(times.length, start + hours); i++) {
      const temp = col(hourly, 'temperature_2m', i), dew = col(hourly, 'dew_point_2m', i);
      out.push({
        t: times[i], temp, dew, rh: col(hourly, 'relative_humidity_2m', i), pop: col(hourly, 'precipitation_probability', i),
        precip: col(hourly, 'precipitation', i), code: col(hourly, 'weather_code', i), cloud: col(hourly, 'cloud_cover', i),
        cloud_low: col(hourly, 'cloud_cover_low', i), cloud_mid: col(hourly, 'cloud_cover_mid', i),
        cloud_high: col(hourly, 'cloud_cover_high', i), cloud_base: cloudBase(temp, dew), vis: col(hourly, 'visibility', i),
        gust: col(hourly, 'wind_gusts_10m', i), cape: col(hourly, 'cape', i), freezing: col(hourly, 'freezing_level_height', i),
        pressure: col(hourly, 'pressure_msl', i), is_day: col(hourly, 'is_day', i), wind: windProfile(hourly, i, elevation),
      });
    }
    const sun = { sunrise: null, sunset: null };
    const daily = raw.daily;
    if (daily && typeof daily === 'object') {
      sun.sunrise = (daily.sunrise || []).find((t) => num(t) && t > now - 12 * 3600) ?? null;
      sun.sunset = (daily.sunset || []).find((t) => num(t) && t > now - 3600) ?? null;
    }
    return {
      lat: numOrNull(raw.latitude), lon: numOrNull(raw.longitude), elevation, utc_offset: numOrNull(raw.utc_offset_seconds) || 0,
      timezone: raw.timezone, hours: out, sun,
    };
  }

  class LocalWeather {
    constructor(storage, fetcher, clock) {
      this.storage = storage;
      this.fetcher = fetcher;
      this.clock = clock || (() => Date.now() / 1000);
      this.mem = null;
      try { this.mem = JSON.parse(storage.getItem('esptracker.weather') || 'null'); } catch (_) { this.mem = null; }
    }

    static key(lat, lon) { return `${lat.toFixed(2)},${lon.toFixed(2)}`; }

    async get(lat, lon, force) {
      const now = this.clock();
      const key = LocalWeather.key(lat, lon);
      const mem = this.mem;
      if (!force && mem && mem.key === key && now - mem.fetched < WX_TTL_S) return this.answer(mem, now, false, null);
      try {
        const raw = await this.fetcher(weatherUrl(lat, lon));
        normaliseWeather(raw, now);
        this.mem = { key, fetched: now, raw };
        try { this.storage.setItem('esptracker.weather', JSON.stringify(this.mem)); } catch (_) { /* quota */ }
        return this.answer(this.mem, now, false, null);
      } catch (err) {
        const msg = err.message || String(err);
        if (mem) return this.answer(mem, now, true, msg, mem.key !== key);
        throw new Error(msg);
      }
    }

    answer(mem, now, stale, error, otherPlace = false) {
      return Object.assign(normaliseWeather(mem.raw, now), {
        source: 'Open-Meteo.com (CC BY 4.0)', fetched: mem.fetched, age_s: Math.round(now - mem.fetched), stale, error,
        other_place: otherPlace,
      });
    }
  }

  // ---------------------------------------------------------------------------------------------- simulator
  // A tracker board and a drone flying circles, speaking the firmware's JSON lines (enough to try the app).
  class Simulator {
    constructor(lineOut, center) {
      this.out = (ev) => lineOut(JSON.stringify(ev));
      this.center = center || [48.8566, 2.3522];
      this.t0 = Date.now();
      this.cfg = { uid: '3b933b37b1e4', home: false, hlat: 0, hlon: 0, halt: 0, offset: 0, alt_src: 0, home_src: 0 };
      this.mode = 'auto';
      this.counters = { espnow: 0, msp_ok: 0, msp_bad: 0, crsf_ok: 0, crsf_bad: 0, crsf_other: 0 };
      this.timer = null;
      this.step = 0;
      this.drone = null;
    }

    droneAt(t) {
      const radius = 400, speed = 14, ang = (speed / radius) * t;
      const [lat, lon] = offsetPosition(this.center[0], this.center[1], radius * Math.sin(ang), radius * Math.cos(ang));
      return {
        lat, lon, alt: 120 + 45 * Math.sin(t / 18), vs: (45 / 18) * Math.cos(t / 18), kmh: speed * 3.6,
        hdg: wrap360(deg(ang) + 90), roll: 25 * Math.sin(t / 5), pitch: 8 * Math.sin(t / 3),
      };
    }

    start() {
      this.out({ e: 'hello', fw: 'sim', chip: 'SIMULATOR', uid: this.cfg.uid, espnow: true });
      this.emitTrk();
      this.timer = setInterval(() => this.tick(), 100);
    }

    stop() { clearInterval(this.timer); }

    tick() {
      const t = (Date.now() - this.t0) / 1000;
      const d = (this.drone = this.droneAt(t));
      const s = this.step++;
      const yaw = ((d.hdg + 180) % 360) - 180;
      this.out({ e: 'att', pitch: +d.pitch.toFixed(1), roll: +d.roll.toFixed(1), yaw: +yaw.toFixed(1) });
      if (s % 2 === 0) {
        this.out({ e: 'gps', lat: +d.lat.toFixed(7), lon: +d.lon.toFixed(7), alt: Math.round(d.alt), gs: +d.kmh.toFixed(1), hdg: +d.hdg.toFixed(1), sats: t > 3 ? 14 : 7 });
        this.counters.espnow++; this.counters.msp_ok++; this.counters.crsf_ok++;
        this.out({ e: 'baro', alt: +(d.alt - 75).toFixed(1), vs: +d.vs.toFixed(2) });
      }
      if (s % 5 === 0) {
        const dist = this.cfg.home ? distanceM(this.cfg.hlat, this.cfg.hlon, d.lat, d.lon) : 0;
        const rssi = Math.round(Math.min(115, 45 + dist / 25 + 4 * Math.sin(t)));
        this.out({ e: 'link', rssi1: -rssi, rssi2: -rssi - 3, lq: Math.max(20, 100 - Math.max(0, rssi - 80)), snr: 9, ant: 0, rfmode: 7, txpwr: 250, drssi: -55, dlq: 100, dsnr: 8 });
        this.out({ e: 'bat', v: +(16.6 - t * 0.004).toFixed(1), a: 14.5, mah: Math.round(t * 4), pct: 0 });
        this.emitTrk();
      }
      if (s % 10 === 0) this.out({ e: 'mode', m: t < 5 ? 'ACRO*' : 'ACRO' });
      if (s % 50 === 0) this.out(Object.assign({ e: 'stat' }, this.counters, { dropped: 0 }));
    }

    emitTrk() {
      const c = this.cfg, d = this.drone;
      const trk = { e: 'trk', mode: this.mode, home: c.home, hlat: c.hlat, hlon: c.hlon, halt: c.halt, gps_age: d ? 0 : -1, az: null, el: null,
        dist: null, dist3d: null, hsrc: ['none', 'manual', 'drone', 'gps'][c.home_src] || 'none', altsrc: c.alt_src ? 'baro' : 'gps', offset: c.offset,
        tracking: !!(c.home && d && this.mode === 'auto'), pan: 90, tilt: 0, tpan: 90, ttilt: 0, flip: false };
      if (c.home && d) {
        const dist = distanceM(c.hlat, c.hlon, d.lat, d.lon), dalt = d.alt - c.halt;
        Object.assign(trk, { az: +bearingDeg(c.hlat, c.hlon, d.lat, d.lon).toFixed(1), el: +Math.max(0, Math.min(90, deg(Math.atan2(dalt, dist)))).toFixed(1),
          dist: +dist.toFixed(1), dist3d: +Math.hypot(dist, dalt).toFixed(1) });
      }
      this.out(trk);
    }

    send(line) {
      const p = line.trim().split(/\s+/), verb = p[0].toUpperCase();
      const arg = (p[1] || '').toUpperCase();
      if (verb === 'HOME' && p.length === 4) Object.assign(this.cfg, { home: true, hlat: +p[1], hlon: +p[2], halt: +p[3], home_src: 1 });
      else if (verb === 'HOME' && arg === 'DRONE') { const d = this.drone || this.droneAt(0); Object.assign(this.cfg, { home: true, hlat: d.lat, hlon: d.lon, halt: Math.round(d.alt), home_src: 2 }); }
      else if (verb === 'HOME' && arg === 'CLEAR') Object.assign(this.cfg, { home: false, home_src: 0 });
      else if (verb === 'HOME' && arg === 'GPS') { this.out({ e: 'err', msg: 'no GPS on this tracker' }); return; }
      else if (verb === 'MODE') this.mode = (p[1] || 'auto').toLowerCase();
      else if (verb === 'HELP') { this.out({ e: 'help', text: 'simulator: commands are accepted like on the real tracker' }); return; }
      else if (verb === 'STATUS') { this.out({ e: 'hello', fw: 'sim', chip: 'SIMULATOR', uid: this.cfg.uid, espnow: true }); this.emitTrk(); return; }
      this.out({ e: 'ack', cmd: ['HOME', 'MODE'].includes(verb) && p.length === 2 ? `${verb} ${arg}` : verb });
      this.emitTrk();
    }
  }

  // ---------------------------------------------------------------------------------------------- serial
  // Turns a byte stream into lines (the firmware ends each event with \n).
  class LineSplitter {
    constructor(onLine) { this.onLine = onLine; this.buf = ''; this.dec = typeof TextDecoder !== 'undefined' ? new TextDecoder() : null; }
    push(bytes) {
      this.buf += typeof bytes === 'string' ? bytes : this.dec.decode(bytes, { stream: true });
      let i;
      while ((i = this.buf.indexOf('\n')) >= 0) {
        const line = this.buf.slice(0, i).replace(/\r$/, '');
        this.buf = this.buf.slice(i + 1);
        this.onLine(line);
      }
      if (this.buf.length > 4096) this.buf = ''; // garbage without newlines: start over
    }
  }

  // ---------------------------------------------------------------------------------------------- firmware updates
  // The site publishes firmware/index.json (.github/pages/build-site.sh): the commit of the firmwares on the site.
  // The boards report "<version>+<commit>" (FW_FULL); an older commit, or no commit at all (firmware from before
  // this), means a newer firmware is out. Local builds ("+dev") are left alone.
  function firmwareNotice(fw, chip, index) {
    if (typeof fw !== 'string' || !fw || !index || typeof index.commit !== 'string' || !index.commit) return null;
    const build = fw.includes('+') ? fw.split('+').pop() : '';
    if (build === 'dev' || build === index.commit) return null;
    const thmi = /T-HMI/i.test(String(chip || ''));
    const pub = (index.boards || []).find((b) => (thmi ? b.env === 'thmi' : b.env !== 'thmi'));
    return { published: pub ? pub.version : index.commit, thmi };
  }

  const exported = { firmwareNotice, LocalState, isArmed, validateCommand, displayCommand, normaliseWeather, weatherUrl, LocalWeather, Simulator, LineSplitter, distanceM, bearingDeg };
  if (typeof module !== 'undefined' && module.exports) { module.exports = exported; return; }

  // ============================================================================================== browser part
  const params = new URLSearchParams(location.search);
  const simParam = params.has('sim') ? params.get('sim') : null;
  const state = new LocalState();
  const weather = new LocalWeather(localStorage, async (url) => {
    const r = await fetch(url);
    const body = await r.json().catch(() => ({}));
    if (!r.ok) throw new Error(`Open-Meteo HTTP ${r.status}: ${body.reason || r.statusText}`);
    return body;
  });

  let sim = null;
  let port = null, reader = null, writer = null, reading = false, viaPolyfill = false;
  let usbSerial = null;
  let wakeLock = null;
  let autoHomeDone = false;
  let flights = null; // FlightLog.Session (flightlog.js), when loaded

  async function loadUsbSerial() {
    if (!usbSerial) usbSerial = await import('./vendor/esp-usb-serial/index.js');
    return usbSerial;
  }
  async function wrapUsbDevice(device) {
    const m = await loadUsbSerial();
    const def = m.findUsbSerialDriver(device);
    if (!def) return null;
    const [create, { UsbSerialPort }] = await Promise.all([def.load(), import('./vendor/esp-usb-serial/port.js')]);
    return new UsbSerialPort(device, create);
  }
  // Chrome on Android has a navigator.serial that only lists *Bluetooth* serial ports: USB boards must go through
  // WebUSB there (ESP Web Tools does the same). Elsewhere the real Web Serial API is preferred.
  const isAndroid = () => /Android/i.test(navigator.userAgent);
  const hasUsb = () => !!navigator.usb;
  const hasNativeSerial = () => !!navigator.serial && !(isAndroid() && hasUsb());

  // The "Tracker" annunciator becomes the USB button: tap to connect / disconnect.
  const USB_TITLE = 'USB link to the tracker board (ESP32-C3 / S3 with native USB, plugged in with an OTG cable): tap to connect';
  function setStatus(text, level, title) {
    const el = document.getElementById('usb-btn');
    if (el) {
      el.lastElementChild.textContent = text;
      el.className = 'ann usb-btn' + (level ? ' ' + level : '');
      el.title = title || USB_TITLE;
    }
  }

  async function keepAwake(on) {
    try {
      if (on && 'wakeLock' in navigator && !wakeLock) {
        wakeLock = await navigator.wakeLock.request('screen');
        wakeLock.addEventListener('release', () => { wakeLock = null; });
      } else if (!on && wakeLock) { await wakeLock.release(); wakeLock = null; }
    } catch (_) { /* not allowed now (page hidden): retried on visibilitychange */ }
  }

  async function openPort(p, how) {
    port = p;
    viaPolyfill = how === 'webusb';
    try {
      await port.open({ baudRate: 115200 });
    } catch (err) {
      const msg = err.message || String(err);
      state.setLink(how, false, msg);
      state.logConsole('err', `USB: ${msg}`);
      setStatus('USB error', 'warning', msg + ' (details in the Console panel; unplug and plug the board back in, then try again)');
      port = null;
      return;
    }
    state.setLink(how, true);
    state.logConsole('raw', `USB connected (${how === 'webusb' ? 'WebUSB' : 'Web Serial'})`);
    setStatus('USB OK', 'ok');
    autoHomeDone = false;
    keepAwake(true);
    writer = port.writable.getWriter();
    send('STATUS').catch(() => {});
    readLoop(how);
  }

  async function readLoop(how) {
    reading = true;
    const split = new LineSplitter((l) => state.ingestLine(l));
    while (reading && port && port.readable) {
      reader = port.readable.getReader();
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) break;
          if (value) split.push(value);
        }
      } catch (err) {
        if (reading) state.logConsole('err', `USB: ${err.message || err}`);
        break;
      } finally {
        try { reader.releaseLock(); } catch (_) { /* gone */ }
      }
    }
    if (reading) await closePort(`unplugged or read error (${how})`);
  }

  async function closePort(why) {
    reading = false;
    try { if (reader) await reader.cancel(); } catch (_) { /* already closed */ }
    try { if (writer) { writer.releaseLock(); } } catch (_) { /* already released */ }
    try { if (port) await port.close(); } catch (_) { /* already closed */ }
    port = reader = writer = null;
    state.setLink(state.conn.source, false, why || 'disconnected');
    setStatus('Connect', 'caution');
    keepAwake(false);
  }

  async function connectClicked() {
    if (sim) return;
    if (port) { await closePort('disconnected'); return; }
    try {
      if (hasNativeSerial()) {
        await openPort(await navigator.serial.requestPort(), 'serial');
      } else if (hasUsb()) {
        const m = await loadUsbSerial();
        setStatus('…', 'caution');
        await openPort(await m.requestUsbSerialPort(), 'webusb');
      } else {
        state.logConsole('err', 'This browser cannot reach USB devices: use Chrome (Android or computer), or Edge.');
        setStatus('No USB', 'warning');
      }
    } catch (err) {
      // the user closed the chooser: not an error worth shouting about
      if (err && err.name !== 'NotFoundError') {
        state.logConsole('err', `USB: ${err.message || err}`);
        setStatus('USB error', 'warning', err.message || String(err));
      } else if (!port) setStatus('Connect', 'caution');
    }
  }

  // reopen a board this page was already allowed to use (after a reload, or when it is plugged in again)
  async function reopenKnown() {
    if (sim || port) return;
    try {
      if (hasNativeSerial()) {
        const ports = await navigator.serial.getPorts();
        if (ports.length) await openPort(ports[0], 'serial');
      } else if (hasUsb()) {
        for (const d of await navigator.usb.getDevices()) {
          const p = await wrapUsbDevice(d);
          if (p) { await openPort(p, 'webusb'); break; }
        }
      }
    } catch (_) { /* nothing allowed yet */ }
  }

  async function send(line) {
    line = validateCommand(line);
    state.logConsole('tx', displayCommand(line));
    if (sim) { setTimeout(() => sim.send(line), 0); return; }
    if (!writer) throw new Error('tracker not connected (tap Connect)');
    await writer.write(new TextEncoder().encode(line + '\n'));
  }

  // Home: if none is set, take the drone's position the first time it has a good fix while disarmed (it sits next to
  // the pilot before take-off). Tracker boards with their own GPS set it themselves.
  function autoHome() {
    if (autoHomeDone || !state.conn.connected) return;
    const s = state.snapshot();
    const { trk, gps, flight } = s;
    if (!trk || trk.age > 3 || trk.home) { if (trk && trk.home) autoHomeDone = true; return; }
    if (!gps || gps.age > 3 || gps.sats < 6 || (gps.lat === 0 && gps.lon === 0) || flight.armed === true) return;
    autoHomeDone = true;
    state.logConsole('raw', 'No home yet: taking the drone position (disarmed, good GPS fix) as home');
    send('HOME DRONE').catch(() => {});
  }

  function addUi() {
    const css = document.createElement('style');
    css.textContent =
      '#a-conn{display:none}' +
      '.usb-btn{font:inherit;text-align:left;cursor:pointer;color:inherit;background:var(--panel,#1d232b)}' +
      '.usb-btn span{text-decoration:underline dotted;text-underline-offset:3px}' +
      '@media (max-width:980px){.clock{display:none}.ann{min-width:62px;padding:0 6px}.tabs button{padding:5px 6px}}';
    document.head.appendChild(css);
    const btn = document.createElement('button');
    btn.id = 'usb-btn';
    btn.type = 'button';
    btn.innerHTML = '<b>Tracker</b><span></span>';
    btn.onclick = connectClicked;
    const conn = document.getElementById('a-conn');
    if (conn) conn.parentNode.insertBefore(btn, conn);
    setStatus(sim ? 'sim' : 'Connect', sim ? 'ok' : 'caution');
    // the "ground station video" choice makes no sense without the Python program
    const sel = document.getElementById('sel-video');
    if (sel) for (const o of Array.from(sel.options)) if (o.value === 'server') o.remove();
    // GPX of the flight, made here
    const gpx = document.getElementById('btn-gpx');
    if (gpx) gpx.onclick = (e) => { e.preventDefault(); downloadGpx(); };
    // flight recordings (Flights button, list, replay bar)
    if (root.FlightLog && typeof indexedDB !== 'undefined') {
      flights = new root.FlightLog.Session();
      new root.FlightLog.FlightsUI(flights);
    }
  }

  // Tracker firmware: newer one on the site? (checked once per board, shown under "Firmware" in the Link panel)
  const SITE = /github\.io$/.test(location.hostname) ? new URL('../', location.href).href : 'https://lstux.github.io/FPVTools/';
  let fwIndex = null, fwIndexAsked = false, fwShownFor = null;
  function checkFirmware(s) {
    const h = s.hello;
    if (!h || !h.fw) return;
    if (!fwIndexAsked) {
      fwIndexAsked = true;
      fetch(SITE + 'firmware/index.json', { cache: 'no-cache' }).then((r) => (r.ok ? r.json() : null)).then((j) => { fwIndex = j; }).catch(() => {});
    }
    if (!fwIndex || fwShownFor === h.fw) return;
    fwShownFor = h.fw;
    const n = firmwareNotice(h.fw, h.chip, fwIndex);
    let dd = document.getElementById('v-fwup');
    if (!n) { if (dd) dd.parentNode.removeChild(dd.previousSibling), dd.remove(); return; }
    const fwdd = document.getElementById('v-fw');
    if (!dd && fwdd) {
      const dt = document.createElement('dt');
      dt.textContent = 'Update';
      dd = document.createElement('dd');
      dd.id = 'v-fwup';
      fwdd.after(dt, dd);
    }
    if (!dd) return;
    dd.textContent = '';
    dd.append(`newer firmware published (${n.published}): `);
    if (n.thmi) dd.append('on the T-HMI, Réglages → Mise à jour, or ');
    const a = document.createElement('a');
    a.href = SITE + 'flasher.html';
    a.target = '_blank';
    a.rel = 'noopener';
    a.textContent = 'flash it over USB';
    dd.append(a);
    state.logConsole('raw', `Newer tracker firmware on the site: ${n.published} (this board: ${h.fw})`);
  }

  function downloadGpx() {
    const rows = state.track.map(([la, lo, al]) => `<trkpt lat="${la.toFixed(7)}" lon="${lo.toFixed(7)}"><ele>${Math.round(al)}</ele></trkpt>`).join('');
    const gpx = '<?xml version="1.0" encoding="UTF-8"?><gpx version="1.1" creator="esptracker web" xmlns="http://www.topografix.com/GPX/1/1">' +
      `<trk><name>flight</name><trkseg>${rows}</trkseg></trk></gpx>`;
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([gpx], { type: 'application/gpx+xml' }));
    a.download = 'flight.gpx';
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  }

  root.Station = {
    kind: 'local',

    async config() {
      return {
        version: VERSION, source: sim ? 'simulator' : 'usb', read_only: false, tile_url: OSM_TILE_URL, local_tiles: null,
        video: null, weather: true, standalone: true,
      };
    },

    send,
    clearTrack() { state.clearTrack(); return Promise.resolve(); },

    async weather(force) {
      const s = state.snapshot();
      let lat, lon, place;
      if (s.trk && s.trk.home) { lat = s.trk.hlat; lon = s.trk.hlon; place = 'home'; }
      else if (s.gps && s.gps.sats >= 4 && !(s.gps.lat === 0 && s.gps.lon === 0)) { lat = s.gps.lat; lon = s.gps.lon; place = 'drone'; }
      else return { ok: false, status: 400, body: { detail: 'no position yet: set the home or wait for a GPS fix' } };
      try {
        const body = await weather.get(lat, lon, !!force);
        body.place = place;
        return { ok: true, status: 200, body };
      } catch (err) {
        return { ok: false, status: 502, body: { detail: err.message || String(err) } };
      }
    },

    async videoInfo() { return { enabled: false, devices: [], error: 'no ground station program: choose a camera on this device' }; },
    videoStreamUrl() { return ''; },
    downloadGpx,

    connect(onMessage) {
      if (simParam !== null) {
        const c = simParam.split(',').map(Number);
        sim = new Simulator((l) => state.ingestLine(l), c.length === 2 && c.every(num) ? c : undefined);
        state.setLink('simulator', true);
        sim.start();
      }
      addUi();
      setInterval(() => checkFirmware(state.snapshot()), 2000); // newer tracker firmware on the site?
      let gen = -1, idx = 0, cseq = 0, replaying = false;
      setInterval(() => {
        autoHome();
        if (port) { // connected but nothing received: wrong board, or the firmware is not running
          const age = state.conn.last_rx === null ? Infinity : state.clock() - state.conn.last_rx;
          if (age > 3) setStatus('silent', 'caution'); else setStatus('USB OK', 'ok');
        }
        const snap = state.snapshot();
        if (flights) {
          flights.tick(snap); // records while armed, even during a replay
          const fr = flights.frame();
          if (fr) { replaying = true; onMessage(fr); return; } // replay: the recording instead of the live link
          if (replaying) { replaying = false; gen = -1; idx = 0; } // back to live: the whole live track again
        }
        let reset, pts, items;
        [gen, idx, reset, pts] = state.trackSince(gen, idx);
        [cseq, items] = state.consoleSince(cseq);
        onMessage({ state: snap, track: { gen, next: idx, reset, pts }, console: items });
      }, 100);
      if (!sim) {
        state.setLink(hasNativeSerial() ? 'serial' : 'webusb', false, 'tap Connect and choose the tracker board');
        reopenKnown();
        if (hasNativeSerial()) navigator.serial.addEventListener('connect', reopenKnown);
        else if (hasUsb()) navigator.usb.addEventListener('connect', () => setTimeout(reopenKnown, 300));
      }
      document.addEventListener('visibilitychange', () => { if (!document.hidden && (port || sim)) keepAwake(true); });
      if (sim) keepAwake(true);
    },
  };
})(typeof window !== 'undefined' ? window : globalThis);
