// Node tests of the flight recordings (node --test esp-tracker/webapp/tests/)
'use strict';
const test = require('node:test');
const assert = require('node:assert');
const S = require('../station-local.js');
const F = require('../flightlog.js');
const { C } = F;

// A flight with the simulator: 5 s disarmed, armed, then disarmed at 60 s; snapshots every 0.1 s
function simFlight(armUntil = 60, end = 75) {
  let t = 0;
  const st = new S.LocalState(() => t);
  st.setLink('simulator', true);
  const sim = new S.Simulator((l) => st.ingestLine(l), [47.47, -0.55]);
  sim.t0 = 0;
  const realNow = Date.now;
  const snaps = [];
  try {
    Date.now = () => t * 1000;
    sim.start = () => {};
    st.ingest({ e: 'trk', home: true, hlat: 47.47, hlon: -0.55, halt: 100, dist: 0, mode: 'auto' });
    for (let i = 0; i <= end * 10; i++) {
      t = i / 10;
      sim.tick();
      st.ingest({ e: 'trk', home: true, hlat: 47.47, hlon: -0.55, halt: 100, dist: sim.drone ? S.distanceM(47.47, -0.55, sim.drone.lat, sim.drone.lon) : 0 });
      if (t > armUntil) st.ingest({ e: 'mode', m: 'ACRO*' });
      snaps.push([t, st.snapshot()]);
    }
  } finally { Date.now = realNow; }
  return snaps;
}

test('recorder: from arming to 10 s after disarming, 5 rows per second', () => {
  const rec = new F.Recorder();
  const rows = [];
  let started = null, stopped = null;
  for (const [t, s] of simFlight()) {
    const a = rec.tick(s, t);
    if (!a) continue;
    if (a.start) started = t;
    if (a.row) rows.push(a.row);
    if (a.stop) stopped = t;
  }
  assert.ok(started >= 5 && started <= 6, 'starts at arming (' + started + ')');
  assert.ok(stopped > 70 && stopped < 71.5, 'stops 10 s after disarming (' + stopped + ')');
  const dur = rows[rows.length - 1][C.t_s];
  assert.ok(Math.abs(rows.length - dur * 5) <= 2, rows.length + ' rows for ' + dur + ' s');
  const r = rows[100];
  assert.strictEqual(r[C.armed], 1);
  assert.ok(Math.abs(r[C.lat] - 47.47) < 0.01 && r[C.sats] === 14);
  assert.ok(Math.abs(r[C.alt_m] - (r[C.gps_alt_m] - 100)) < 1e-9, 'altitude above home');
  assert.ok(r[C.volts] > 16 && r[C.lq] > 0 && r[C.tx_mw] === 250 && r[C.dist_home_m] > 300);
  assert.strictEqual(r[C.home_lat], 47.47);
  assert.strictEqual(rows[rows.length - 1][C.armed], 0);
});

test('recorder: telemetry lost stops the recording, re-arming within 10 s continues it', () => {
  const rec = new F.Recorder();
  const live = { conn: { connected: true, last_rx_age: 0.1 }, flight: { armed: true } };
  const lost = { conn: { connected: true, last_rx_age: 8 }, flight: { armed: true } };
  const disarmed = { conn: { connected: true, last_rx_age: 0.1 }, flight: { armed: false } };
  assert.ok(rec.tick(live, 0).start);
  assert.ok(!rec.tick(disarmed, 5).stop);
  assert.ok(!rec.tick(live, 9).stop); // re-armed within 10 s: same flight
  assert.ok(!rec.tick(live, 20).stop);
  assert.ok(!rec.tick(lost, 25).stop); // telemetry lost (the armed flag is stale)
  assert.ok(rec.tick(lost, 30.5).stop); // 10 s without telemetry
  assert.ok(rec.tick(live, 40).start); // a new flight
});

test('CSV: round trip, and the T-HMI header', () => {
  const rows = [];
  const rec = new F.Recorder();
  for (const [t, s] of simFlight(20, 32)) { const a = rec.tick(s, t); if (a && a.row) rows.push(a.row); }
  const csv = F.toCsv(rows);
  const head = csv.split('\n')[0];
  assert.ok(head.startsWith(F.THMI_COLS.join(',') + ','), 'the T-HMI columns first, in its order');
  const back = F.parseCsv(csv);
  assert.strictEqual(back.length, rows.length);
  assert.ok(Math.abs(back[10][C.lat] - rows[10][C.lat]) < 1e-7);
  assert.strictEqual(back[10][C.mode], rows[10][C.mode]);
  // a T-HMI file (uptime in t_s, no home columns, empty fields)
  const thmi = 't_s,armed,mode,lat,lon,sats,gps_alt_m,alt_m,vspeed_ms,speed_kmh,heading,pitch,roll,volts,amps,mah,rssi1,rssi2,lq,snr,tx_mw,dist_home_m\n' +
    '812.4,1,ACRO,47.4700000,-0.5500000,12,130,30.0,1.2,45.0,90,2.0,-5.0,16.20,12.5,100,-60,-63,100,9,250,0\n' +
    '812.6,1,ACRO,,,,,31.0,1.0,,,1.0,-4.0,16.10,13.0,101,-61,-64,99,9,250,\n' +
    '813.0,1,ACRO,47.4701000,-0.5500000,12,131,31.0,1.0,46.0,90,0.5,-3.0,16.10,13.0,102,-61,-64,99,9,250,11\n';
  const t = F.parseCsv(thmi);
  assert.deepStrictEqual(t.map((r) => r[C.t_s]), [0, 0.2, 0.6]);
  assert.strictEqual(t[1][C.lat], null);
  assert.strictEqual(t[0][C.home_lat], null);
  const st = F.stats(t);
  assert.strictEqual(st.max_dist_m, 11);
  assert.strictEqual(st.mah, 2);
  assert.ok(st.path_m >= 10 && st.path_m <= 12);
  assert.throws(() => F.parseCsv('a,b\n1,2\n'), /not a flight log/);
});

test('GPX: points with time when the start is known', () => {
  const rows = F.parseCsv('t_s,lat,lon,gps_alt_m\n0,47.1,-0.5,100\n1,47.2,-0.5,110\n2,,,\n');
  const g = F.toGpx(rows, 'a<b', Date.UTC(2026, 0, 2, 3, 4, 5));
  assert.strictEqual((g.match(/<trkpt /g) || []).length, 2);
  assert.ok(g.includes('<time>2026-01-02T03:04:06.000Z</time>'));
  assert.ok(g.includes('<name>a&lt;b</name>'));
  assert.ok(!F.toGpx(rows, 'x', null).includes('<time>'));
});

test('replay: snapshot at any time, as the live link gives it', () => {
  const rows = [];
  const rec = new F.Recorder();
  const live = [];
  for (const [t, s] of simFlight(40, 52)) {
    const a = rec.tick(s, t);
    if (a && a.row) { rows.push(a.row); live.push(s); }
  }
  const rp = new F.Replay(F.parseCsv(F.toCsv(rows)));
  assert.ok(rp.duration > 40);
  assert.ok(rp.home && rp.home.lat === 47.47);
  const k = 80, t = rows[k][C.t_s];
  const s = rp.snapshot(t + 0.05);
  const L = live[k];
  assert.ok(Math.abs(s.gps.lat - L.gps.lat) < 1e-6 && s.gps.sats === L.gps.sats);
  assert.ok(Math.abs(s.att.roll - L.att.roll) < 0.06);
  assert.strictEqual(s.bat.mah, L.bat.mah);
  assert.strictEqual(s.rf.lq, L.rf.lq);
  assert.strictEqual(s.mode.m, L.mode.m);
  assert.ok(s.trk.home && Math.abs(s.trk.dist - L.trk.dist) < 1, 'distance to home');
  assert.ok(Math.abs(s.gps.alt - s.trk.halt - rows[k][C.alt_m]) < 1, 'altitude above home');
  assert.ok(s.gps.age <= 0.5 && s.att.age <= 0.5, 'fresh values');
  assert.strictEqual(s.flight.armed, true);
  assert.ok(s.flight.max_dist_m > 0 && s.flight.path_m > 0);
  // track: grows with time, everything at the end
  assert.ok(rp.trackCount(t) > 0 && rp.trackCount(t) < rp.track.length);
  assert.strictEqual(rp.trackCount(rp.duration), rp.track.length);
  // values go stale where the recording has none
  const gap = F.parseCsv('t_s,lat,lon,sats,volts\n0,47,-0.5,10,16\n1,,,,16\n6,,,,15.9\n');
  const g = new F.Replay(gap).snapshot(6);
  assert.strictEqual(g.gps.age, 6);
  assert.strictEqual(g.bat.age, 0);
  assert.strictEqual(g.trk.home, false);
});
