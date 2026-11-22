"""SQLite catalogue: drones, their components and the history of their FC configuration.

What you type (name, notes, specs, component model/specs, photo) and what the FC reports (``detected``,
component ``hint``, snapshots) live in separate columns, so a re-detection never overwrites your input.
"""

from __future__ import annotations

import json
import sqlite3
import threading
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional

from .volatile import config_hash
from .esc import describe as esc_describe
from .esc import summary as esc_summary

SCHEMA = """
PRAGMA foreign_keys = ON;
CREATE TABLE IF NOT EXISTS drone (
    id         INTEGER PRIMARY KEY,
    fc_uid     TEXT UNIQUE,
    name       TEXT NOT NULL,
    notes      TEXT NOT NULL DEFAULT '',
    photo      TEXT,
    specs      TEXT NOT NULL DEFAULT '{}',
    detected   TEXT NOT NULL DEFAULT '{}',
    created_at TEXT NOT NULL,
    last_seen  TEXT
);
CREATE TABLE IF NOT EXISTS component (
    id       INTEGER PRIMARY KEY,
    drone_id INTEGER NOT NULL REFERENCES drone(id) ON DELETE CASCADE,
    type     TEXT NOT NULL,
    model    TEXT NOT NULL DEFAULT '',
    specs    TEXT NOT NULL DEFAULT '{}',
    hint     TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS component_drone ON component(drone_id);
CREATE TABLE IF NOT EXISTS snapshot (
    id          INTEGER PRIMARY KEY,
    drone_id    INTEGER NOT NULL REFERENCES drone(id) ON DELETE CASCADE,
    taken_at    TEXT NOT NULL,
    firmware    TEXT,
    version     TEXT,
    board       TEXT,
    craft_name  TEXT,
    hash        TEXT NOT NULL,
    diff_text   TEXT NOT NULL,
    status_text TEXT,
    info        TEXT NOT NULL DEFAULT '{}'
);
CREATE INDEX IF NOT EXISTS snapshot_drone ON snapshot(drone_id, id);
CREATE TABLE IF NOT EXISTS meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS spot (
    id         INTEGER PRIMARY KEY,
    name       TEXT NOT NULL,
    lat        REAL NOT NULL,
    lon        REAL NOT NULL,
    notes      TEXT NOT NULL DEFAULT '',
    created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS link_section (
    id       INTEGER PRIMARY KEY,
    name     TEXT NOT NULL,
    icon     TEXT NOT NULL DEFAULT '',
    position INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS link (
    id          INTEGER PRIMARY KEY,
    section_id  INTEGER NOT NULL REFERENCES link_section(id) ON DELETE CASCADE,
    title       TEXT NOT NULL,
    url         TEXT NOT NULL,
    description TEXT NOT NULL DEFAULT '',
    position    INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS link_section_idx ON link(section_id, position);
CREATE TABLE IF NOT EXISTS tool (
    id          INTEGER PRIMARY KEY,
    kind        TEXT NOT NULL DEFAULT 'online',
    title       TEXT NOT NULL,
    url         TEXT NOT NULL,
    description TEXT NOT NULL DEFAULT '',
    connection  TEXT NOT NULL DEFAULT '',
    position    INTEGER NOT NULL DEFAULT 0
);
"""

TOOL_KINDS = ("online", "installed")

# Created for every new drone, to be filled in by hand.
BASE_COMPONENTS = [
    "motor",
    "esc",
    "propeller",
    "camera",
    "vtx",
    "antenna",
    "receiver",
    "gps",
    "compass",
    "optical_flow",
]
# Component types whose ``hint`` is maintained by the detection.
HINTED_COMPONENTS = BASE_COMPONENTS + ["gyro", "accelerometer", "barometer"]

DRONE_FIELDS = {"name", "notes", "specs"}
COMPONENT_FIELDS = {"type", "model", "specs"}
JSON_COLUMNS = ("specs", "detected", "info")


def _now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def normalize_diff(text: str) -> str:
    """Stable form of a ``diff all`` output, so that the hash only changes when the config does."""
    lines = [ln.rstrip() for ln in text.replace("\r\n", "\n").replace("\r", "\n").split("\n")]
    return "\n".join(lines).strip("\n") + "\n"


def hints_from_info(info: Dict[str, Any]) -> Dict[str, str]:
    """What the FC tells about each component type (empty string = nothing known)."""
    sensors = info.get("sensors") or {}
    flags = info.get("sensor_flags") or {}
    settings = info.get("settings") or {}

    def chip(sensor: str) -> str:
        return sensors.get(sensor) or ("detected by the FC" if flags.get(sensor) else "")

    hints = {t: "" for t in HINTED_COMPONENTS if t != "esc"}  # esc: only when read (see below)
    hints["gyro"] = sensors.get("gyro", "")
    hints["accelerometer"] = chip("acc")
    hints["barometer"] = chip("baro")
    hints["compass"] = chip("mag")
    if flags.get("gps"):
        hints["gps"] = "detected by the FC" + (
            " (provider %s)" % settings["gps_provider"] if settings.get("gps_provider") else ""
        )
    if settings.get("serialrx_provider"):
        hints["receiver"] = "serial rx: " + settings["serialrx_provider"]
    vtx = info.get("vtx")
    if vtx:
        hints["vtx"] = "MSP: %d MHz (band %d, channel %d, power %d)" % (
            vtx["freq_mhz"],
            vtx["band"],
            vtx["channel"],
            vtx["power"],
        )
    flow = settings.get("opflow_hardware", "")
    if flow and flow.upper() != "NONE":
        hints["optical_flow"] = flow
    motor = [settings[k] for k in ("motor_pwm_protocol",) if settings.get(k)]
    if settings.get("motor_poles"):
        motor.append("%s poles" % settings["motor_poles"])
    hints["motor"] = ", ".join(motor)
    return hints


ESC_HEADER = "# fleetmanager: ESCs (read through the 4-way interface)"


def esc_section(escs: List[Dict[str, Any]]) -> str:
    return ESC_HEADER + "\n" + "\n".join("# " + esc_describe(e) for e in escs) + "\n"


def split_esc_section(text: str) -> "tuple[str, Optional[str]]":
    i = text.find(ESC_HEADER)
    if i < 0:
        return text, None
    return text[:i].rstrip("\n") + "\n", text[i:]


def _row(r: Optional[sqlite3.Row]) -> Optional[Dict[str, Any]]:
    if r is None:
        return None
    d = dict(r)
    for col in JSON_COLUMNS:
        if col in d and isinstance(d[col], str):
            d[col] = json.loads(d[col])
    return d


class Fleet:
    def __init__(self, path) -> None:
        self.path = str(path)
        self._lock = threading.RLock()
        self._db = sqlite3.connect(self.path, check_same_thread=False)
        self._db.row_factory = sqlite3.Row
        with self._lock:
            self._db.executescript(SCHEMA)
            self._db.commit()
            self._seed()

    def close(self) -> None:
        with self._lock:
            self._db.close()

    # ------------------------------------------------------------------ first content

    def _seed(self) -> None:
        """Fill the Links and Tools tabs once. A ``meta`` flag remembers it, so what you delete stays deleted."""
        from .seed_data import LINK_SECTIONS, TOOLS

        with self._lock, self._db:
            if not self._db.execute("SELECT 1 FROM meta WHERE key = 'seeded_links'").fetchone():
                for i, sec in enumerate(LINK_SECTIONS):
                    sid = self._db.execute(
                        "INSERT INTO link_section (name, icon, position) VALUES (?, ?, ?)", (sec["name"], sec["icon"], i)
                    ).lastrowid
                    for j, (title, url, desc) in enumerate(sec["links"]):
                        self._db.execute(
                            "INSERT INTO link (section_id, title, url, description, position) VALUES (?, ?, ?, ?, ?)",
                            (sid, title, url, desc, j),
                        )
                self._db.execute("INSERT INTO meta (key, value) VALUES ('seeded_links', '1')")
            if not self._db.execute("SELECT 1 FROM meta WHERE key = 'seeded_tools'").fetchone():
                for i, (kind, title, url, desc, conn) in enumerate(TOOLS):
                    self._db.execute(
                        "INSERT INTO tool (kind, title, url, description, connection, position) VALUES (?, ?, ?, ?, ?, ?)",
                        (kind, title, url, desc, conn, i),
                    )
                self._db.execute("INSERT INTO meta (key, value) VALUES ('seeded_tools', '1')")

    # ------------------------------------------------------------------ flight spots

    def list_spots(self) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._db.execute("SELECT * FROM spot ORDER BY name COLLATE NOCASE, id").fetchall()
        return [dict(r) for r in rows]

    def get_spot(self, spot_id: int) -> Optional[Dict[str, Any]]:
        with self._lock:
            r = self._db.execute("SELECT * FROM spot WHERE id = ?", (spot_id,)).fetchone()
        return dict(r) if r else None

    def add_spot(self, name: str, lat: float, lon: float, notes: str = "") -> Dict[str, Any]:
        with self._lock, self._db:
            sid = self._db.execute(
                "INSERT INTO spot (name, lat, lon, notes, created_at) VALUES (?, ?, ?, ?, ?)",
                (name, lat, lon, notes, _now()),
            ).lastrowid
        return self.get_spot(sid)

    def update_spot(self, spot_id: int, **fields: Any) -> Optional[Dict[str, Any]]:
        return self._update_fields("spot", spot_id, fields, ("name", "lat", "lon", "notes"), self.get_spot)

    def delete_spot(self, spot_id: int) -> bool:
        return self._delete("spot", spot_id)

    # ------------------------------------------------------------------ links

    def list_links(self) -> List[Dict[str, Any]]:
        with self._lock:
            secs = [dict(r) for r in self._db.execute("SELECT * FROM link_section ORDER BY position, id")]
            links = [dict(r) for r in self._db.execute("SELECT * FROM link ORDER BY position, id")]
        by = {s["id"]: s for s in secs}
        for s in secs:
            s["links"] = []
        for l in links:
            by[l["section_id"]]["links"].append(l)
        return secs

    def add_section(self, name: str, icon: str = "") -> Dict[str, Any]:
        with self._lock, self._db:
            pos = self._db.execute("SELECT COALESCE(MAX(position), -1) + 1 FROM link_section").fetchone()[0]
            sid = self._db.execute(
                "INSERT INTO link_section (name, icon, position) VALUES (?, ?, ?)", (name, icon, pos)
            ).lastrowid
        return self._section(sid)

    def _section(self, sid: int) -> Optional[Dict[str, Any]]:
        for s in self.list_links():
            if s["id"] == sid:
                return s
        return None

    def update_section(self, sid: int, **fields: Any) -> Optional[Dict[str, Any]]:
        return self._update_fields("link_section", sid, fields, ("name", "icon"), self._section)

    def delete_section(self, sid: int) -> bool:
        return self._delete("link_section", sid)

    def get_link(self, link_id: int) -> Optional[Dict[str, Any]]:
        with self._lock:
            r = self._db.execute("SELECT * FROM link WHERE id = ?", (link_id,)).fetchone()
        return dict(r) if r else None

    def add_link(self, section_id: int, title: str, url: str, description: str = "") -> Optional[Dict[str, Any]]:
        with self._lock, self._db:
            if not self._db.execute("SELECT 1 FROM link_section WHERE id = ?", (section_id,)).fetchone():
                return None
            pos = self._db.execute(
                "SELECT COALESCE(MAX(position), -1) + 1 FROM link WHERE section_id = ?", (section_id,)
            ).fetchone()[0]
            lid = self._db.execute(
                "INSERT INTO link (section_id, title, url, description, position) VALUES (?, ?, ?, ?, ?)",
                (section_id, title, url, description, pos),
            ).lastrowid
        return self.get_link(lid)

    def update_link(self, link_id: int, **fields: Any) -> Optional[Dict[str, Any]]:
        return self._update_fields("link", link_id, fields, ("title", "url", "description"), self.get_link)

    def delete_link(self, link_id: int) -> bool:
        return self._delete("link", link_id)

    # ------------------------------------------------------------------ tools

    def list_tools(self) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._db.execute("SELECT * FROM tool ORDER BY position, id").fetchall()
        return [dict(r) for r in rows]

    def get_tool(self, tool_id: int) -> Optional[Dict[str, Any]]:
        with self._lock:
            r = self._db.execute("SELECT * FROM tool WHERE id = ?", (tool_id,)).fetchone()
        return dict(r) if r else None

    def add_tool(self, kind: str, title: str, url: str, description: str = "", connection: str = "") -> Dict[str, Any]:
        with self._lock, self._db:
            pos = self._db.execute("SELECT COALESCE(MAX(position), -1) + 1 FROM tool").fetchone()[0]
            tid = self._db.execute(
                "INSERT INTO tool (kind, title, url, description, connection, position) VALUES (?, ?, ?, ?, ?, ?)",
                (kind, title, url, description, connection, pos),
            ).lastrowid
        return self.get_tool(tid)

    def update_tool(self, tool_id: int, **fields: Any) -> Optional[Dict[str, Any]]:
        return self._update_fields("tool", tool_id, fields, ("kind", "title", "url", "description", "connection"), self.get_tool)

    def delete_tool(self, tool_id: int) -> bool:
        return self._delete("tool", tool_id)

    # ------------------------------------------------------------------ generic helpers

    def _update_fields(self, table: str, row_id: int, fields: Dict[str, Any], allowed, getter) -> Optional[Dict[str, Any]]:
        sets = {k: v for k, v in fields.items() if k in allowed and v is not None}
        with self._lock, self._db:
            if sets:
                cols = ", ".join(f"{k} = ?" for k in sets)
                self._db.execute(f"UPDATE {table} SET {cols} WHERE id = ?", (*sets.values(), row_id))
        return getter(row_id)

    def _delete(self, table: str, row_id: int) -> bool:
        with self._lock, self._db:
            return self._db.execute(f"DELETE FROM {table} WHERE id = ?", (row_id,)).rowcount > 0

    # ------------------------------------------------------------------ drones

    def list_drones(self) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._db.execute(
                "SELECT d.*, (SELECT COUNT(*) FROM snapshot s WHERE s.drone_id = d.id) AS snapshot_count, "
                "(SELECT COUNT(*) FROM component c WHERE c.drone_id = d.id AND c.model = '') AS todo_count, "
                "(SELECT COUNT(*) FROM component c WHERE c.drone_id = d.id) AS component_count "
                "FROM drone d ORDER BY d.name COLLATE NOCASE"
            ).fetchall()
        return [_row(r) for r in rows]

    def get_drone(self, drone_id: int) -> Optional[Dict[str, Any]]:
        with self._lock:
            r = self._db.execute("SELECT * FROM drone WHERE id = ?", (drone_id,)).fetchone()
            if r is None:
                return None
            drone = _row(r)
            drone["components"] = [
                _row(c)
                for c in self._db.execute(
                    "SELECT * FROM component WHERE drone_id = ? ORDER BY id", (drone_id,)
                )
            ]
            drone["snapshots"] = self.list_snapshots(drone_id)
        return drone

    def create_drone(self, name: str, fc_uid: Optional[str] = None, skeleton: bool = True) -> int:
        with self._lock, self._db:
            return self._insert_drone(name, fc_uid, skeleton)

    def _insert_drone(self, name: str, fc_uid: Optional[str], skeleton: bool) -> int:
        cur = self._db.execute(
            "INSERT INTO drone (name, fc_uid, created_at) VALUES (?, ?, ?)", (name, fc_uid, _now())
        )
        drone_id = cur.lastrowid
        if skeleton:
            self._db.executemany(
                "INSERT INTO component (drone_id, type) VALUES (?, ?)",
                [(drone_id, t) for t in BASE_COMPONENTS],
            )
        return drone_id

    def update_drone(self, drone_id: int, fields: Dict[str, Any]) -> bool:
        return self._update("drone", drone_id, fields, DRONE_FIELDS)

    def set_photo(self, drone_id: int, filename: Optional[str]) -> Optional[str]:
        """Store the photo file name; returns the previous one (to delete the file)."""
        with self._lock, self._db:
            r = self._db.execute("SELECT photo FROM drone WHERE id = ?", (drone_id,)).fetchone()
            if r is None:
                raise KeyError(drone_id)
            self._db.execute("UPDATE drone SET photo = ? WHERE id = ?", (filename, drone_id))
        return r["photo"]

    def delete_drone(self, drone_id: int) -> Optional[str]:
        """Delete a drone (components and snapshots follow); returns its photo file name, if any."""
        with self._lock, self._db:
            r = self._db.execute("SELECT photo FROM drone WHERE id = ?", (drone_id,)).fetchone()
            if r is None:
                raise KeyError(drone_id)
            self._db.execute("DELETE FROM drone WHERE id = ?", (drone_id,))
        return r["photo"]

    # -------------------------------------------------------------- components

    def add_component(self, drone_id: int, type_: str, model: str = "", specs: Optional[dict] = None) -> int:
        with self._lock, self._db:
            if self._db.execute("SELECT 1 FROM drone WHERE id = ?", (drone_id,)).fetchone() is None:
                raise KeyError(drone_id)
            cur = self._db.execute(
                "INSERT INTO component (drone_id, type, model, specs) VALUES (?, ?, ?, ?)",
                (drone_id, type_, model, json.dumps(specs or {})),
            )
        return cur.lastrowid

    def update_component(self, component_id: int, fields: Dict[str, Any]) -> bool:
        return self._update("component", component_id, fields, COMPONENT_FIELDS)

    def delete_component(self, component_id: int) -> bool:
        with self._lock, self._db:
            return self._db.execute("DELETE FROM component WHERE id = ?", (component_id,)).rowcount > 0

    def _update(self, table: str, row_id: int, fields: Dict[str, Any], allowed: set) -> bool:
        fields = {k: v for k, v in fields.items() if k in allowed}
        with self._lock, self._db:
            if self._db.execute("SELECT 1 FROM %s WHERE id = ?" % table, (row_id,)).fetchone() is None:
                return False
            if fields:
                cols = ", ".join("%s = ?" % k for k in fields)  # keys come from the whitelist
                vals = [json.dumps(v) if k == "specs" else v for k, v in fields.items()]
                self._db.execute("UPDATE %s SET %s WHERE id = ?" % (table, cols), vals + [row_id])
        return True

    # --------------------------------------------------------------- snapshots

    def list_snapshots(self, drone_id: int) -> List[Dict[str, Any]]:
        with self._lock:
            rows = self._db.execute(
                "SELECT id, drone_id, taken_at, firmware, version, board, craft_name, hash "
                "FROM snapshot WHERE drone_id = ? ORDER BY id DESC",
                (drone_id,),
            ).fetchall()
        return [_row(r) for r in rows]

    def delete_snapshot(self, snapshot_id: int) -> bool:
        with self._lock, self._db:
            return self._db.execute("DELETE FROM snapshot WHERE id = ?", (snapshot_id,)).rowcount > 0

    def get_snapshot(self, snapshot_id: int) -> Optional[Dict[str, Any]]:
        with self._lock:
            return _row(self._db.execute("SELECT * FROM snapshot WHERE id = ?", (snapshot_id,)).fetchone())

    # ------------------------------------------------------------ registration

    def register(
        self, info: Dict[str, Any], diff_text: Optional[str], status_text: Optional[str]
    ) -> Dict[str, Any]:
        """Record a detection: create the drone (with a skeleton) or refresh it, then snapshot the
        config if it changed since the last snapshot. Manual fields are never touched.

        ESCs are optional at each detection: when they were not read this time, the last known ESC
        data is carried over (hint, ``detected`` and snapshot text), so that toggling the ESC reading
        never creates a snapshot by itself.
        """
        uid = info.get("uid") or "noid:%s:%s" % (info.get("board_id", "?"), info.get("craft_name", "?"))
        now = _now()
        info = dict(info)
        with self._lock, self._db:
            r = self._db.execute("SELECT id, detected FROM drone WHERE fc_uid = ?", (uid,)).fetchone()
            created = r is None
            if created:
                name = info.get("craft_name") or "%s %s" % (info.get("firmware", "FC"), info.get("board_id", ""))
                drone_id = self._insert_drone(name.strip(), uid, True)
            else:
                drone_id = r["id"]
                previous = json.loads(r["detected"] or "{}")
                if "escs" not in info and previous.get("escs"):
                    info["escs"] = previous["escs"]
                    info["escs_read_at"] = previous.get("escs_read_at")
                    info.setdefault("esc_interface", previous.get("esc_interface"))
            if info.get("escs") and not info.get("escs_read_at"):
                info["escs_read_at"] = now
            self._db.execute(
                "UPDATE drone SET detected = ?, last_seen = ? WHERE id = ?",
                (json.dumps(info), now, drone_id),
            )
            hints = hints_from_info(info)
            if info.get("escs"):
                hints["esc"] = esc_summary(info["escs"])
            self._sync_hints(drone_id, hints, create_missing=created)

            snapshot_id = None
            if diff_text and diff_text.strip():
                last = self._db.execute(
                    "SELECT hash, diff_text FROM snapshot WHERE drone_id = ? ORDER BY id DESC LIMIT 1",
                    (drone_id,),
                ).fetchone()
                norm = normalize_diff(diff_text)
                if info.get("escs"):
                    norm += "\n" + esc_section(info["escs"])
                elif last is not None:
                    carried = split_esc_section(last["diff_text"])[1]
                    if carried:
                        norm += "\n" + carried
                digest = config_hash(norm)
                # recompute the last hash: snapshots saved by older versions hashed the raw text
                if last is None or config_hash(last["diff_text"]) != digest:
                    cur = self._db.execute(
                        "INSERT INTO snapshot (drone_id, taken_at, firmware, version, board, craft_name, "
                        "hash, diff_text, status_text, info) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                        (
                            drone_id,
                            now,
                            info.get("firmware"),
                            info.get("version"),
                            info.get("board_id"),
                            info.get("craft_name"),
                            digest,
                            norm,
                            status_text,
                            json.dumps(info),
                        ),
                    )
                    snapshot_id = cur.lastrowid
        return {
            "drone_id": drone_id,
            "created": created,
            "snapshot_id": snapshot_id,
            "changed": snapshot_id is not None,
        }

    def _sync_hints(self, drone_id: int, hints: Dict[str, str], create_missing: bool) -> None:
        """Refresh the hints of existing components. Missing ones are only created for a new drone:
        a component you deleted stays deleted."""
        for type_, hint in hints.items():
            r = self._db.execute(
                "SELECT id FROM component WHERE drone_id = ? AND type = ? ORDER BY id LIMIT 1",
                (drone_id, type_),
            ).fetchone()
            if r is not None:
                self._db.execute("UPDATE component SET hint = ? WHERE id = ?", (hint, r["id"]))
            elif hint and create_missing:
                self._db.execute(
                    "INSERT INTO component (drone_id, type, hint) VALUES (?, ?, ?)", (drone_id, type_, hint)
                )


def open_fleet(data_dir) -> Fleet:
    data_dir = Path(data_dir)
    (data_dir / "photos").mkdir(parents=True, exist_ok=True)
    return Fleet(data_dir / "fleet.db")
