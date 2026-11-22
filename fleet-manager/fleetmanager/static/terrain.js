"use strict";

// Field tab: map, weather, flight restrictions and your saved flight spots.
// The map and the data come straight from the browser (OpenStreetMap / IGN, Open-Meteo, NOAA): this is the
// only part of the app that needs internet. Position data never goes through the fleet-manager server,
// except the spots you choose to save.
// Services and thresholds taken from the FPVTools site (index.html). Needs h(), api(), send(), osd(), render().

const FIELD = {
  // km/h. Indicative only, adjust to your machines and your level.
  wind: { warn: 25, bad: 35 },
  gust: { warn: 30, bad: 45 },
  rainProb: 40,         // % within the next 3 hours
  visibilityKm: 3,
  kp: { warn: 4, bad: 5 },
  placeKey: "fleet-field-place",
  // France and overseas (south, north, west, east): where the restriction layer exists.
  france: [[41.2, 51.3, -5.6, 9.8], [15.7, 16.7, -61.9, -60.9], [14.3, 15.0, -61.3, -60.7], [1.9, 6.0, -55.0, -51.0],
    [-21.6, -20.8, 55.1, 55.9], [-13.1, -12.5, 44.9, 45.4], [46.6, 47.3, -56.6, -56.1]],
};
const COMPASS = ["N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"];

let F = null; // state of the Field view currently on screen

function teardownField() {
  if (!F) return;
  F.token++;            // drop answers still on their way
  if (F.map) F.map.remove();
  F = null;
}

// ------------------------------------------------------------ small helpers
const inFrance = (lat, lon) => FIELD.france.some((z) => lat >= z[0] && lat <= z[1] && lon >= z[2] && lon <= z[3]);
const validCoord = (lat, lon) => Number.isFinite(lat) && Number.isFinite(lon) && Math.abs(lat) <= 90 && Math.abs(lon) <= 180;
const fnum = (n, d = 0) => (n == null || Number.isNaN(n) ? "—" : Number(n).toLocaleString("en-GB", { maximumFractionDigits: d, minimumFractionDigits: d }));
const hhmm = (iso) => (iso ? iso.slice(11, 16) : "—");
const compass = (deg) => (deg == null ? "" : COMPASS[Math.round(deg / 22.5) % 16]);
const coords = (lat, lon) => `${lat.toFixed(5)}, ${lon.toFixed(5)}`;

// One more try when the network fails or times out (a loaded Raspberry Pi loads map and weather at once).
async function fetchJSON(url, ms = 20000, again = true) {
  const ctl = new AbortController();
  const t = setTimeout(() => ctl.abort(), ms);
  try {
    const r = await fetch(url, { signal: ctl.signal });
    if (!r.ok) throw new Error("HTTP " + r.status);
    return await r.json();
  } catch (e) {
    if (again) return fetchJSON(url, ms, false);
    throw e;
  } finally {
    clearTimeout(t);
  }
}

const wmts = (layer, matrixSet, fmt) =>
  `https://data.geopf.fr/wmts?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=${layer}&STYLE=normal&FORMAT=image/${fmt}` +
  `&TILEMATRIXSET=${matrixSet}&TILEMATRIX={z}&TILEROW={y}&TILECOL={x}`;

// ------------------------------------------------------------ data sources
const loadWeather = (lat, lon) => fetchJSON(
  `https://api.open-meteo.com/v1/forecast?latitude=${lat.toFixed(5)}&longitude=${lon.toFixed(5)}` +
  "&current=temperature_2m,apparent_temperature,wind_speed_10m,wind_gusts_10m,wind_direction_10m,precipitation,cloud_cover,visibility,pressure_msl,is_day" +
  "&hourly=temperature_2m,wind_speed_10m,wind_gusts_10m,wind_speed_120m,precipitation_probability" +
  "&daily=sunrise,sunset&forecast_days=2&timezone=auto&wind_speed_unit=kmh");

function loadRestriction(lat, lon) {
  const d = 0.0005;
  const bbox = [lat - d, lon - d, lat + d, lon + d].map((n) => n.toFixed(6)).join(",");
  return fetchJSON("https://data.geopf.fr/wms-r/wms?service=WMS&version=1.3.0&request=GetFeatureInfo" +
    "&layers=TRANSPORTS.DRONES.RESTRICTIONS&query_layers=TRANSPORTS.DRONES.RESTRICTIONS&styles=&format=image/png" +
    `&crs=EPSG:4326&bbox=${bbox}&width=101&height=101&i=50&j=50&info_format=application/json&feature_count=10`, 15000);
}

const loadElevation = (lat, lon) => fetchJSON(
  `https://data.geopf.fr/altimetrie/1.0/calcul/alti/rest/elevation.json?lon=${lon.toFixed(5)}&lat=${lat.toFixed(5)}&resource=ign_rge_alti_wld&zonly=true`, 10000);

async function loadKp() {
  if (F.kp !== undefined) return F.kp;
  const rows = await fetchJSON("https://services.swpc.noaa.gov/products/noaa-planetary-k-index.json", 12000);
  let last = null;
  for (const r of rows) if (r && r.Kp != null && !Number.isNaN(parseFloat(r.Kp))) last = r;
  F.kp = last ? { kp: parseFloat(last.Kp), time: last.time_tag } : null;
  return F.kp;
}

// ------------------------------------------------------------ restrictions
function classify(limit) {
  const t = (limit || "").toLowerCase();
  let m;
  if (/au-dessus de 120/.test(t)) return { rank: 0, level: "ok", short: "120 m max" };
  if ((m = /hauteur maximale de vol de (\d+)/.exec(t))) return { rank: 2, level: "warn", h: parseInt(m[1], 10), short: `${m[1]} m max` };
  if (/notification/.test(t)) return { rank: 1, level: "warn", short: "Notification" };
  if (/interdit/.test(t)) return { rank: 3, level: "bad", short: "Forbidden" };
  return { rank: 1, level: "warn", short: "Check" };
}
function worstRestriction(features) {
  let best = null;
  for (const f of features) {
    const c = classify(f.properties && f.properties.limite);
    if (!best || c.rank > best.rank || (c.rank === best.rank && c.h != null && best.h != null && c.h < best.h)) best = c;
  }
  return best;
}

function renderRestriction(data, lat, lon) {
  const feats = (data && data.features) || [];
  if (!feats.length) {
    return [
      h("p", { class: "big" }, inFrance(lat, lon) ? "No zone listed here" : "Outside the French map"),
      h("p", { class: "dim small" }, inFrance(lat, lon)
        ? "This is not a clearance: check the official map and temporary restrictions."
        : "Restrictions are only available for France and its overseas territories. Ask the local aviation authority."),
    ];
  }
  const seen = new Set();
  const items = [];
  let star = false;
  for (const f of feats) {
    const p = f.properties || {};
    const key = `${p.limite || ""}|${p.remarque || ""}`;
    if (seen.has(key)) continue;
    seen.add(key);
    if (/\*/.test(p.limite || "")) star = true;
    items.push(h("li", { class: classify(p.limite).level },
      (p.limite || "Zone without label").replace(/\s*\*\s*$/, "") + (/\*/.test(p.limite || "") ? " *" : ""),
      p.remarque ? h("small", {}, p.remarque) : null));
  }
  return [h("ul", { class: "zones" }, items),
    star ? h("p", { class: "dim small" }, "* Unless special conditions are published in the French « espaces » order of 3 December 2020.") : null];
}

// ------------------------------------------------------------ weather rendering
const kv = (label, value) => h("div", {}, h("dt", {}, label), h("dd", {}, value));
const hourIndex = (w) => Math.max(0, w.hourly.time.indexOf(w.current.time.slice(0, 13) + ":00"));

function renderWeather(w) {
  const c = w.current, i = hourIndex(w);
  const now = h("dl", { class: "kv" },
    kv("Temperature", `${fnum(c.temperature_2m, 1)} °C (feels ${fnum(c.apparent_temperature, 1)})`),
    kv("Wind at 10 m", `${fnum(c.wind_speed_10m)} km/h ${compass(c.wind_direction_10m)} ${fnum(c.wind_direction_10m)}°`),
    kv("Gusts", `${fnum(c.wind_gusts_10m)} km/h`),
    kv("Wind at 120 m", `${fnum(w.hourly.wind_speed_120m[i])} km/h`),
    kv("Rain now", `${fnum(c.precipitation, 1)} mm`),
    kv("Cloud", `${fnum(c.cloud_cover)} %`),
    kv("Visibility", c.visibility == null ? "—" : `${fnum(c.visibility / 1000, c.visibility >= 10000 ? 0 : 1)} km`),
    kv("Pressure", `${fnum(c.pressure_msl)} hPa`),
    kv("Local time", hhmm(c.time)));

  const rows = [];
  for (let k = i; k < Math.min(i + 12, w.hourly.time.length); k++) {
    const g = w.hourly.wind_gusts_10m[k], rp = w.hourly.precipitation_probability[k];
    rows.push(h("tr", { class: g >= FIELD.gust.bad ? "g-bad" : g >= FIELD.gust.warn ? "g-warn" : "" },
      h("td", {}, w.hourly.time[k].slice(11, 13) + " h"), h("td", {}, fnum(w.hourly.wind_speed_10m[k])), h("td", {}, fnum(g)),
      h("td", {}, rp == null ? "—" : fnum(rp) + " %"), h("td", {}, fnum(w.hourly.temperature_2m[k]))));
  }
  const hours = [
    h("table", { class: "hours" },
      h("thead", {}, h("tr", {}, ["Hour", "Wind", "Gusts", "Rain", "°C"].map((t) => h("th", {}, t)))),
      h("tbody", {}, rows)),
    h("p", { class: "dim small" }, "Wind and gusts in km/h at 10 m. Forecast only: the local terrain can change the wind a lot."),
  ];
  return { now, hours };
}

function renderSky(w, elevIgn, kp) {
  const ign = elevIgn != null && elevIgn > -1000;
  const elev = ign ? elevIgn : (w ? w.elevation : null);
  const dl = h("dl", { class: "kv" }, kv("Ground altitude", elev == null ? "—" : `${fnum(elev)} m${ign ? "" : " (weather model)"}`));
  if (w) {
    const sr = w.daily.sunrise[0], ss = w.daily.sunset[0], now = w.current.time;
    let left = "night";
    if (now >= sr && now <= ss) {
      const mins = Math.round((new Date(ss) - new Date(now)) / 60000);
      left = `${Math.floor(mins / 60)} h ${String(mins % 60).padStart(2, "0")}`;
    }
    dl.append(kv("Sunrise", hhmm(sr)), kv("Sunset", hhmm(ss)), kv("Daylight left", left));
  }
  dl.append(kv("Kp index", kp ? `${fnum(kp.kp, 1)} · ${kp.kp >= FIELD.kp.bad ? "stormy" : kp.kp >= FIELD.kp.warn ? "active" : "quiet"}` : "—"));
  return [dl, kp ? h("p", { class: "dim small" }, `High Kp means a less accurate GPS (NOAA measurement of ${kp.time.slice(0, 10)}).`) : null];
}

function setBadge(key, level, text) {
  const b = F.badges[key];
  b.dataset.level = level;
  b.querySelector(".bv").textContent = text;
}
function renderBadges(r) {
  const { lat, lon } = F.place;
  if (r.restr) setBadge("restr", r.restr.level, r.restr.short);
  else setBadge("restr", "unk", r.restrDone ? (inFrance(lat, lon) ? "No zone" : "Outside FR map") : "Unavailable");
  const w = r.w;
  if (w) {
    const c = w.current, g = c.wind_gusts_10m, v = c.wind_speed_10m;
    setBadge("wind", g >= FIELD.gust.bad || v >= FIELD.wind.bad ? "bad" : g >= FIELD.gust.warn || v >= FIELD.wind.warn ? "warn" : "ok",
      `${fnum(v)} · gusts ${fnum(g)} km/h`);
    const i = hourIndex(w);
    let pmax = 0;
    for (let k = i; k < Math.min(i + 3, w.hourly.time.length); k++) pmax = Math.max(pmax, w.hourly.precipitation_probability[k] || 0);
    const vis = c.visibility == null ? null : c.visibility / 1000;
    if (c.precipitation > 0) setBadge("rain", "bad", "Raining");
    else if (vis != null && vis < FIELD.visibilityKm) setBadge("rain", "warn", `Visibility ${fnum(vis, 1)} km`);
    else if (pmax >= FIELD.rainProb) setBadge("rain", "warn", `Rain possible ${fnum(pmax)} %`);
    else setBadge("rain", "ok", "Dry");
    const sr = w.daily.sunrise[0], ss = w.daily.sunset[0];
    if (c.is_day === 0 || c.time < sr || c.time > ss) setBadge("light", "warn", "Night");
    else setBadge("light", "ok", `Day · sunset ${hhmm(ss)}`);
  } else {
    for (const k of ["wind", "rain", "light"]) setBadge(k, "unk", "Unavailable");
  }
  if (r.kp) setBadge("kp", r.kp.kp >= FIELD.kp.bad ? "bad" : r.kp.kp >= FIELD.kp.warn ? "warn" : "ok", `Kp ${fnum(r.kp.kp, 1)}`);
  else setBadge("kp", "unk", "Unavailable");
}

// ------------------------------------------------------------ place handling
function fieldStatus(msg, kind = "") {
  if (!F) return;
  F.els.status.textContent = msg || "";
  F.els.status.className = "field-status " + kind;
}

function setPlace(lat, lon, label, opt = {}) {
  if (!F) return;
  if (!validCoord(lat, lon)) { fieldStatus("Invalid coordinates.", "warn"); return; }
  // a place that sits on a saved spot (same coordinates) counts as that spot
  const same = opt.spotId ? null : F.spots.find((s) => Math.abs(s.lat - lat) < 1e-6 && Math.abs(s.lon - lon) < 1e-6);
  F.place = { lat, lon, label: label || (same && same.name) || null, spotId: opt.spotId || (same && same.id) || null };
  // Outside France the IGN plan is empty at high zoom: switch to OpenStreetMap unless the user chose a base layer.
  if (!inFrance(lat, lon) && !F.userBase && F.map.hasLayer(F.ign)) { F.map.removeLayer(F.ign); F.osm.addTo(F.map); }
  if (!F.marker) {
    F.marker = L.marker([lat, lon], { draggable: true, icon: L.divIcon({ className: "pin", html: "<i></i>", iconSize: [26, 26], iconAnchor: [13, 13] }), title: "Drag to change the place" }).addTo(F.map);
    F.marker.on("dragend", () => { const p = F.marker.getLatLng(); setPlace(p.lat, p.lng, null, { keepView: true, fromMarker: true }); });
  } else if (!opt.fromMarker) {
    F.marker.setLatLng([lat, lon]);
  }
  if (F.accuracy) { F.map.removeLayer(F.accuracy); F.accuracy = null; }
  if (opt.accuracy > 0) F.accuracy = L.circle([lat, lon], { radius: opt.accuracy, weight: 1, color: "#d9ab4f", fillOpacity: 0.1 }).addTo(F.map);
  if (opt.keepView) F.map.panTo([lat, lon]); else F.map.setView([lat, lon], opt.zoom || Math.max(F.map.getZoom(), 12));
  try { localStorage.setItem(FIELD.placeKey, JSON.stringify({ lat, lon, label: F.place.label })); } catch (_) { /* private mode */ }
  fieldStatus("");
  F.els.info.hidden = false;
  F.els.where.replaceChildren(F.place.label || "Place picked on the map", h("small", {}, coords(lat, lon)));
  F.els.save.disabled = false;
  highlightSpot();
  refreshData();
}

async function refreshData() {
  const token = ++F.token, { lat, lon } = F.place, r = {};
  const alive = () => F && token === F.token;
  for (const k of Object.keys(F.badges)) setBadge(k, "unk", "…");
  for (const k of ["restr", "now", "hours", "sky"]) F.els[k].replaceChildren(h("p", { class: "dim loading" }, "Loading…"));
  const fail = (...keys) => keys.forEach((k) => F.els[k].replaceChildren(h("p", { class: "dim small" }, "Data unavailable right now (network or service). Try again in a moment.")));

  await Promise.all([
    loadWeather(lat, lon).then((w) => { r.w = w; if (alive()) { const x = renderWeather(w); F.els.now.replaceChildren(x.now); F.els.hours.replaceChildren(...x.hours); } })
      .catch(() => alive() && fail("now", "hours")),
    loadRestriction(lat, lon).then((d) => { r.restrDone = true; if (alive()) { F.els.restr.replaceChildren(...renderRestriction(d, lat, lon).filter(Boolean)); r.restr = worstRestriction((d && d.features) || []); } })
      .catch(() => alive() && fail("restr")),
    loadElevation(lat, lon).then((d) => { r.elev = d && d.elevations ? d.elevations[0] : null; }).catch(() => {}),
    loadKp().then((kp) => { r.kp = kp; }).catch(() => {}),
  ]);
  if (!alive()) return;
  F.els.sky.replaceChildren(...renderSky(r.w, r.elev, r.kp).filter(Boolean));
  renderBadges(r);
}

// ------------------------------------------------------------ search, GPS
function chooseResult(r) {
  F.els.results.hidden = true;
  F.els.q.value = r.name;
  setPlace(r.latitude, r.longitude, r.name + (r.admin1 ? ", " + r.admin1 : "") + (r.country ? ` (${r.country})` : ""), { zoom: 13 });
}
async function searchPlace(q) {
  fieldStatus("Searching…");
  F.els.results.hidden = true;
  try {
    const d = await fetchJSON("https://geocoding-api.open-meteo.com/v1/search?count=6&language=en&format=json&name=" + encodeURIComponent(q));
    const rs = (d && d.results) || [];
    if (!rs.length) { fieldStatus(`No place found for "${q}".`, "warn"); return; }
    if (rs.length === 1) { chooseResult(rs[0]); return; }
    F.els.results.replaceChildren(...rs.map((r) => h("li", {}, h("button", { type: "button", onclick: () => chooseResult(r) },
      r.name, h("small", {}, [r.admin1, r.country].filter(Boolean).join(" · ") + (r.elevation != null ? ` · ${fnum(r.elevation)} m` : ""))))));
    F.els.results.hidden = false;
    fieldStatus("Several places: pick the right one.");
  } catch (_) {
    fieldStatus("Place search unavailable (network?). Click the map to pick a place.", "warn");
  }
}
function locateMe() {
  if (!navigator.geolocation) { fieldStatus("No geolocation on this device: search a place or click the map.", "warn"); return; }
  fieldStatus("Finding your position…");
  navigator.geolocation.getCurrentPosition(
    (p) => setPlace(p.coords.latitude, p.coords.longitude, "My position", { zoom: 14, accuracy: p.coords.accuracy }),
    (e) => fieldStatus(e && e.code === 1
      ? "Position refused. Browsers only give it to https pages or localhost: search a place or click the map."
      : e && e.code === 3 ? "The position takes too long: search a place or click the map." : "Position not found: search a place or click the map.", "warn"),
    { enableHighAccuracy: true, timeout: 15000, maximumAge: 60000 });
}

// ------------------------------------------------------------ saved spots
function highlightSpot() {
  if (!F) return;
  for (const [id, m] of F.spotMarkers) m.setStyle(id === (F.place && F.place.spotId) ? { fillColor: "#62e394", color: "#62e394" } : { fillColor: "#d9ab4f", color: "#141817" });
  for (const li of F.els.spots.querySelectorAll("li[data-id]")) li.classList.toggle("on", Number(li.dataset.id) === (F.place && F.place.spotId));
}
function openSpot(s) { setPlace(s.lat, s.lon, s.name, { zoom: 14, spotId: s.id }); }

async function loadSpots() {
  const spots = await api("/api/spots");
  if (!F) return spots;
  F.spots = spots;
  for (const m of F.spotMarkers.values()) F.map.removeLayer(m);
  F.spotMarkers.clear();
  for (const s of spots) {
    const m = L.circleMarker([s.lat, s.lon], { radius: 7, weight: 2, color: "#141817", fillColor: "#d9ab4f", fillOpacity: 1 }).addTo(F.map);
    m.bindTooltip(s.name);
    m.on("click", (e) => { L.DomEvent.stopPropagation(e); openSpot(s); });
    F.spotMarkers.set(s.id, m);
  }
  F.els.spots.replaceChildren(...(spots.length ? spots.map(spotRow) : [h("li", { class: "dim empty" }, "No saved spot yet. Pick a place on the map, then save it here.")]));
  highlightSpot();
  return spots;
}
function spotRow(s) {
  return h("li", { "data-id": s.id },
    h("button", { type: "button", class: "spot-open", onclick: () => openSpot(s) },
      h("b", {}, s.name), h("span", { class: "mono dim" }, coords(s.lat, s.lon)), s.notes ? h("small", {}, s.notes) : null),
    h("span", { class: "row-actions" },
      h("button", { class: "mini", type: "button", title: "Edit", "aria-label": `Edit ${s.name}`, onclick: () => editSpot(s) }, "✎"),
      h("button", { class: "mini danger", type: "button", title: "Delete", "aria-label": `Delete ${s.name}`, onclick: () => deleteSpot(s) }, "✕")));
}
async function saveSpot() {
  if (!F.place) return;
  const v = await askForm("Save this spot", [
    { name: "name", label: "Name", required: true, max: 120, placeholder: "Bob's field" },
    { name: "notes", label: "Notes", type: "textarea", max: 4000, placeholder: "Access, owner, wind directions to avoid, obstacles…" },
  ], { name: F.place.label && F.place.label !== "My position" ? F.place.label : "" });
  if (!v) return;
  try {
    const s = await api("/api/spots", send("POST", { name: v.name, notes: v.notes, lat: F.place.lat, lon: F.place.lon }));
    F.place.spotId = s.id;
    await loadSpots();
    osd(`Spot "${s.name}" saved.`, "ok");
  } catch (e) { osd(e.message, "error"); }
}
async function editSpot(s) {
  const v = await askForm("Edit spot", [
    { name: "name", label: "Name", required: true, max: 120 },
    { name: "notes", label: "Notes", type: "textarea", max: 4000 },
  ], s);
  if (!v) return;
  try { await api(`/api/spots/${s.id}`, send("PATCH", { name: v.name, notes: v.notes })); await loadSpots(); }
  catch (e) { osd(e.message, "error"); }
}
async function deleteSpot(s) {
  if (!confirm(`Delete the spot "${s.name}"?`)) return;
  try {
    await api(`/api/spots/${s.id}`, { method: "DELETE" });
    if (F.place && F.place.spotId === s.id) F.place.spotId = null;
    await loadSpots();
  } catch (e) { osd(e.message, "error"); }
}

// ------------------------------------------------------------ the view
async function viewField(spotId) {
  document.title = "Field · Fleet manager";
  const badge = (key, label) => h("div", { class: "badge", "data-level": "unk", "data-key": key }, h("span", { class: "bl" }, label), h("span", { class: "bv" }, "…"));
  const els = {};
  const card = (key, title, extra) => h("section", { class: "board panel field-card" }, h("h2", {}, title), (els[key] = h("div", { class: "field-body" })), extra);
  const badges = h("div", { class: "badges" }, badge("restr", "Restriction"), badge("wind", "Wind"), badge("rain", "Rain · visibility"), badge("light", "Light"), badge("kp", "GPS (Kp)"));

  els.q = h("input", { type: "search", class: "text-input", placeholder: "Place (town, village…)", autocomplete: "off", "aria-label": "Search a place" });
  els.status = h("p", { class: "field-status", role: "status", "aria-live": "polite" });
  els.results = h("ul", { class: "results", hidden: true });
  els.map = h("div", { id: "map", class: "field-map" });
  els.where = h("p", { class: "where" });
  els.save = h("button", { type: "button", class: "btn", disabled: true, onclick: saveSpot }, "Save as a spot");
  els.spots = h("ul", { class: "spots" });
  els.info = h("div", { hidden: true },
    h("section", { class: "board panel field-card" }, h("div", { class: "section-head where-head" }, els.where, els.save), badges,
      h("p", { class: "dim small" }, "Indicative badges: the thresholds are at the top of terrain.js.")),
    h("div", { class: "field-grid" },
      card("restr", "Flight restrictions", h("details", { class: "legend" },
        h("summary", {}, "Map legend"),
        h("img", { alt: "Legend of the UAS restrictions", width: 300, height: 69, loading: "lazy", src: "https://data.geopf.fr/annexes/ressources/legendes/TRANSPORTS.DRONES.RESTRICTIONS-legend.png" }),
        h("p", { class: "dim small" }, "This map does not cover temporary restrictions (events, rescue, NOTAM): check the ", h("a", { href: "https://www.sia.aviation-civile.gouv.fr/", target: "_blank", rel: "noopener noreferrer" }, "SIA"), " before flying."))),
      card("now", "Weather now"), card("hours", "Next hours"), card("sky", "Ground and sky")),
    h("p", { class: "dim small credits" }, "Indicative information: it replaces neither the regulation nor your own judgement on site. Weather ",
      h("a", { href: "https://open-meteo.com/", target: "_blank", rel: "noopener noreferrer" }, "Open-Meteo"), " (CC BY 4.0) · maps, UAS restrictions and altitude ",
      h("a", { href: "https://geoservices.ign.fr/", target: "_blank", rel: "noopener noreferrer" }, "IGN"), " · base map OpenStreetMap · Kp index NOAA SWPC. Your coordinates go to these services from your browser; the server only stores the spots you save."));

  render(
    h("div", { class: "page-head" }, h("h1", {}, "Field"), h("p", {}, "Weather, flight restrictions and your flying spots")),
    h("section", { class: "board panel field-card" },
      h("form", { class: "field-search", role: "search", onsubmit: (e) => { e.preventDefault(); const q = els.q.value.trim(); if (q.length < 2) fieldStatus("Type at least 2 letters.", "warn"); else searchPlace(q); } },
        els.q, h("button", { class: "btn", type: "submit" }, "Search"), h("button", { class: "btn ghost", type: "button", onclick: locateMe }, "My position")),
      els.results, els.status),
    h("section", { class: "board field-map-board" }, els.map,
      h("p", { class: "dim small map-note" }, "Click the map or drag the pin to change the place. Layers button: base map and restrictions overlay. Gold dots are your saved spots.")),
    els.info,
    h("section", { class: "board panel field-card spots-card" }, h("div", { class: "section-head" }, h("h2", {}, "Flight spots")), els.spots));

  if (typeof L === "undefined") { els.status.textContent = "The map library did not load."; return; }
  F = { token: 0, els, badges: Object.fromEntries([...badges.children].map((b) => [b.dataset.key, b])), place: null, spots: [], spotMarkers: new Map(), kp: undefined, userBase: false };

  const map = (F.map = L.map(els.map, { center: [46.6, 2.4], zoom: 5, worldCopyJump: true, clickTolerance: 14 }));
  F.ign = L.tileLayer(wmts("GEOGRAPHICALGRIDSYSTEMS.PLANIGNV2", "PM", "png"), { maxZoom: 18, attribution: '© <a href="https://geoservices.ign.fr/">IGN</a>' });
  F.osm = L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", { maxZoom: 19, attribution: '© <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>' });
  const ortho = L.tileLayer(wmts("ORTHOIMAGERY.ORTHOPHOTOS", "PM", "jpeg"), { maxZoom: 19, attribution: '© <a href="https://geoservices.ign.fr/">IGN</a>' });
  // restriction tiles exist up to zoom 15: beyond it they are scaled up
  const drones = L.tileLayer(wmts("TRANSPORTS.DRONES.RESTRICTIONS", "PM_3_15", "png"), { minZoom: 3, maxNativeZoom: 15, maxZoom: 19, opacity: 0.65, attribution: "Restrictions: DGAC / IGN" });
  F.ign.addTo(map); drones.addTo(map);
  L.control.layers({ "IGN plan": F.ign, OpenStreetMap: F.osm, "Aerial photos": ortho }, { "Drone restrictions": drones }, { collapsed: true }).addTo(map);
  map.on("baselayerchange", () => { F.userBase = true; });
  map.on("click", (e) => setPlace(e.latlng.lat, e.latlng.lng, null, { keepView: true }));
  setTimeout(() => F && F.map.invalidateSize(), 0);

  let spots = [];
  try { spots = await loadSpots(); } catch (e) { osd(e.message, "error"); }
  if (!F || F.els !== els) return; // the user left the tab meanwhile

  const wanted = spotId && spots.find((s) => s.id === spotId);
  let saved = null;
  try { saved = JSON.parse(localStorage.getItem(FIELD.placeKey) || "null"); } catch (_) { /* ignore */ }
  if (wanted) openSpot(wanted);
  else if (saved && validCoord(saved.lat, saved.lon)) setPlace(saved.lat, saved.lon, saved.label, { zoom: 13 });
  else if (spots.length) map.fitBounds(spots.map((s) => [s.lat, s.lon]), { maxZoom: 12, padding: [30, 30] });
  else fieldStatus("Search a place, click the map or use “My position”.");
}
