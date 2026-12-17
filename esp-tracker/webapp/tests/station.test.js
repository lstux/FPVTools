// Node tests of the stand-alone transport (node --test esp-tracker/webapp/tests/)
'use strict';
const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const path = require('node:path');
const S = require('../station-local.js');

const FIX = path.join(__dirname, '..', '..', 'backend', 'tests', 'fixtures');

test('firmware event fixtures: snapshot', () => {
  let t = 1000;
  const st = new S.LocalState(() => t);
  st.setLink('serial', true);
  for (const line of fs.readFileSync(path.join(FIX, 'firmware_events.jsonl'), 'utf8').split('\n')) st.ingestLine(line);
  st.ingestLine('boot: not json');
  t = 1001.5;
  const s = st.snapshot();
  assert.strictEqual(s.conn.connected, true);
  assert.strictEqual(s.conn.last_rx_age, 1.5);
  assert.strictEqual(s.gps.lat, 48.1234567);
  assert.strictEqual(s.gps.age, 1.5);
  assert.strictEqual(s.rf.lq, 99);
  assert.strictEqual(s.trk.home, false); // the last trk event of the file has no home
  assert.ok(!('e' in s.gps) && !('ms' in s.gps));
  assert.strictEqual(s.flight.armed, false); // ACRO*
  const [, items] = st.consoleSince(0);
  assert.ok(items.some((i) => i.kind === 'ack' && i.text === 'SAVE'));
  assert.ok(items.some((i) => i.kind === 'raw' && i.text === 'boot: not json'));
});

test('flight time, maxima and track', () => {
  let t = 0;
  const st = new S.LocalState(() => t);
  st.ingest({ e: 'trk', home: true, hlat: 47, hlon: -1, halt: 50, dist: 0 });
  st.ingest({ e: 'mode', m: 'ACRO' });
  for (let i = 0; i < 10; i++) {
    t = i;
    st.ingest({ e: 'gps', lat: 47 + i * 0.0001, lon: -1, alt: 50 + i * 10, gs: 30 + i, hdg: 0, sats: 10 });
    st.ingest({ e: 'trk', home: true, hlat: 47, hlon: -1, halt: 50, dist: i * 11.1 });
  }
  st.ingest({ e: 'gps', lat: 47.0009, lon: -1, alt: 140, gs: 0, hdg: 0, sats: 10 }); // same place: not a new point
  st.ingest({ e: 'mode', m: 'ACRO*' }, 12);
  t = 20;
  const s = st.snapshot();
  assert.strictEqual(s.flight.time_s, 12);
  assert.strictEqual(s.flight.max_speed_kmh, 39);
  assert.strictEqual(s.flight.max_alt_rel_m, 90);
  assert.ok(Math.abs(s.flight.max_dist_m - 99.9) < 1e-9);
  assert.strictEqual(s.track_n, 10);
  assert.ok(Math.abs(s.flight.path_m - 100.07) < 0.5);
  let [gen, idx, reset, pts] = st.trackSince(-1, 0);
  assert.ok(reset && pts.length === 10 && idx === 10);
  [gen, idx, reset, pts] = st.trackSince(gen, idx);
  assert.ok(!reset && pts.length === 0);
  st.clearTrack();
  [, , reset, pts] = st.trackSince(gen, idx);
  assert.ok(reset && pts.length === 0);
});

test('commands', () => {
  assert.strictEqual(S.validateCommand('  HOME DRONE '), 'HOME DRONE');
  assert.throws(() => S.validateCommand('RM -rf'), /unknown command/);
  assert.throws(() => S.validateCommand('HOME\nREBOOT'), /single line/);
  assert.throws(() => S.validateCommand('SET ' + 'x'.repeat(200)), /too long/);
  assert.strictEqual(S.displayCommand('bind my phrase'), 'BIND ********');
  assert.strictEqual(S.isArmed('OK'), false);
  assert.strictEqual(S.isArmed('ANGL'), true);
  assert.strictEqual(S.isArmed(''), null);
});

test('line splitter', () => {
  const lines = [];
  const sp = new S.LineSplitter((l) => lines.push(l));
  sp.push(new TextEncoder().encode('{"e":"pi'));
  sp.push(new TextEncoder().encode('ng"}\r\n{"e":"x"}\nrest'));
  assert.deepStrictEqual(lines, ['{"e":"ping"}', '{"e":"x"}']);
});

test('weather: same result as the Python backend on the sample answer', () => {
  const raw = JSON.parse(fs.readFileSync(path.join(FIX, 'openmeteo_sample.json'), 'utf8'));
  const now = raw.hourly.time[0] + 600;
  const w = S.normaliseWeather(raw, now);
  const expected = JSON.parse(fs.readFileSync(path.join(__dirname, 'weather_expected.json'), 'utf8'));
  assert.deepStrictEqual(JSON.parse(JSON.stringify(w)), expected);
  const url = S.weatherUrl(47.12346, -1.5);
  assert.ok(url.startsWith('https://api.open-meteo.com/v1/forecast?latitude=47.1235&longitude=-1.5000&hourly=temperature_2m,'));
  assert.ok(url.includes('geopotential_height_700hPa') && url.includes('daily=sunrise,sunset'));
});

test('weather cache: stale answer when offline', async () => {
  const raw = JSON.parse(fs.readFileSync(path.join(FIX, 'openmeteo_sample.json'), 'utf8'));
  const store = {};
  const storage = { getItem: (k) => store[k] ?? null, setItem: (k, v) => { store[k] = v; } };
  let online = true, calls = 0, t = raw.hourly.time[0];
  const w = new S.LocalWeather(storage, async () => { calls++; if (!online) throw new Error('offline'); return raw; }, () => t);
  const a = await w.get(47, -1, false);
  assert.ok(!a.stale && calls === 1);
  await w.get(47, -1, false);
  assert.strictEqual(calls, 1); // fresh in memory
  online = false;
  t += 3600;
  const b = await w.get(47, -1, false);
  assert.ok(b.stale && b.error === 'offline' && !b.other_place && b.age_s === 3600);
  const w2 = new S.LocalWeather(storage, async () => { throw new Error('offline'); }, () => t);
  const c = await w2.get(45, 5, false); // reloaded from storage, other place
  assert.ok(c.stale && c.other_place);
});

test('simulator speaks the firmware protocol', () => {
  const st = new S.LocalState();
  const sim = new S.Simulator((l) => st.ingestLine(l), [45, 5]);
  sim.drone = sim.droneAt(10);
  sim.send('HOME DRONE');
  sim.tick();
  const s = st.snapshot();
  assert.strictEqual(s.trk.home, true);
  assert.strictEqual(s.trk.hsrc, 'drone');
  assert.ok(s.gps && s.att && s.rf);
});

test('firmware notice: newer firmware on the site', () => {
  const index = { commit: 'def5678', boards: [{ env: 'esp32c3', version: '0.3.0+def5678' }, { env: 'thmi', version: '0.1.0+def5678' }] };
  assert.strictEqual(S.firmwareNotice('0.3.0+def5678', 'ESP32-C3', index), null);  // up to date
  assert.strictEqual(S.firmwareNotice('0.3.0+dev', 'ESP32-C3', index), null);      // local build
  assert.deepStrictEqual(S.firmwareNotice('0.3.0+abc1234', 'ESP32-C3', index), { published: '0.3.0+def5678', thmi: false });
  assert.deepStrictEqual(S.firmwareNotice('0.3.0', 'ESP32-C3', index), { published: '0.3.0+def5678', thmi: false }); // before FW_FULL
  assert.deepStrictEqual(S.firmwareNotice('0.1.0+abc1234', 'ESP32-S3 (T-HMI)', index), { published: '0.1.0+def5678', thmi: true });
  assert.strictEqual(S.firmwareNotice('0.3.0+abc', 'ESP32-C3', null), null);
});
