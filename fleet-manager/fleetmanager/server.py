"""FastAPI application: JSON API + the static web UI."""

from __future__ import annotations

import logging
import threading
import time
from pathlib import Path
from typing import Any, Callable, Dict, Optional

from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field, field_validator

from . import __version__
from .db import TOOL_KINDS, Fleet
from .detect import DetectError, Detection, candidate_ports, scan_port
from .diffview import side_by_side

log = logging.getLogger("fleetmanager.server")

STATIC_DIR = Path(__file__).parent / "static"
MAX_PHOTO_BYTES = 10 * 1024 * 1024
PHOTO_TYPES = {"image/jpeg": "jpg", "image/png": "png", "image/webp": "webp"}

class RevalidatedFiles(StaticFiles):
    """Static files the browser must revalidate (ETag, so a 304 when unchanged): after a ``git pull`` the
    new app.js / style.css are picked up at once instead of an old cached copy."""

    async def get_response(self, path, scope):
        response = await super().get_response(path, scope)
        response.headers["Cache-Control"] = "no-cache"
        return response


Scanner = Callable[[Optional[str], bool, bool], Detection]


class DroneIn(BaseModel):
    name: Optional[str] = None
    notes: Optional[str] = None
    specs: Optional[Dict[str, str]] = None


class ComponentIn(BaseModel):
    type: Optional[str] = None
    model: Optional[str] = None
    specs: Optional[Dict[str, str]] = None


class ScanIn(BaseModel):
    port: Optional[str] = "auto"
    cli: bool = True
    esc: bool = False


def _clean_name(v: Optional[str]) -> Optional[str]:
    if v is None:
        return None
    v = v.strip()
    if not v:
        raise ValueError("must not be empty")
    return v


def _clean_url(v: Optional[str]) -> Optional[str]:
    """Only http(s) links: a ``javascript:`` address typed here would run when clicked."""
    v = _clean_name(v)
    if v is not None and not v.lower().startswith(("http://", "https://")):
        raise ValueError("the address must start with http:// or https://")
    return v


class SpotIn(BaseModel):
    name: Optional[str] = Field(None, max_length=120)
    lat: Optional[float] = Field(None, ge=-90, le=90)
    lon: Optional[float] = Field(None, ge=-180, le=180)
    notes: Optional[str] = Field(None, max_length=4000)

    _name = field_validator("name")(_clean_name)


class SectionIn(BaseModel):
    name: Optional[str] = Field(None, max_length=80)
    icon: Optional[str] = Field(None, max_length=8)

    _name = field_validator("name")(_clean_name)


class LinkIn(BaseModel):
    title: Optional[str] = Field(None, max_length=120)
    url: Optional[str] = Field(None, max_length=1000)
    description: Optional[str] = Field(None, max_length=400)

    _title = field_validator("title")(_clean_name)
    _url = field_validator("url")(_clean_url)


class ToolIn(LinkIn):
    kind: Optional[str] = None
    connection: Optional[str] = Field(None, max_length=40)

    @field_validator("kind")
    @classmethod
    def _kind(cls, v: Optional[str]) -> Optional[str]:
        if v is not None and v not in TOOL_KINDS:
            raise ValueError(f"kind must be one of {', '.join(TOOL_KINDS)}")
        return v


def _looks_like(kind: str, data: bytes) -> bool:
    if kind == "jpg":
        return data[:3] == b"\xff\xd8\xff"
    if kind == "png":
        return data[:8] == b"\x89PNG\r\n\x1a\n"
    return data[:4] == b"RIFF" and data[8:12] == b"WEBP"


def create_app(fleet: Fleet, photos_dir: Path, scanner: Scanner = scan_port, simulated: bool = False) -> FastAPI:
    photos_dir = Path(photos_dir)
    photos_dir.mkdir(parents=True, exist_ok=True)
    scan_lock = threading.Lock()
    app = FastAPI(title="fleetmanager", version=__version__)

    @app.get("/", include_in_schema=False)
    def index() -> FileResponse:
        return FileResponse(STATIC_DIR / "index.html", headers={"Cache-Control": "no-cache"})

    app.mount("/static", RevalidatedFiles(directory=STATIC_DIR), name="static")
    app.mount("/photos", StaticFiles(directory=photos_dir), name="photos")

    def drone_or_404(drone_id: int) -> Dict[str, Any]:
        d = fleet.get_drone(drone_id)
        if d is None:
            raise HTTPException(404, "unknown drone")
        return d

    # ------------------------------------------------------------- detection

    @app.get("/api/ports")
    def ports() -> Any:
        if simulated:
            return [{"device": "sim", "description": "simulated flight controllers", "vid": None, "pid": None}]
        return candidate_ports()

    @app.get("/api/info")
    def app_info() -> Dict[str, Any]:
        return {"version": __version__, "simulated": simulated}

    @app.post("/api/scan")
    def scan(body: ScanIn = ScanIn()) -> Dict[str, Any]:
        if not scan_lock.acquire(blocking=False):
            raise HTTPException(409, "a detection is already running")
        try:
            det = scanner(body.port, body.cli, body.esc)
        except DetectError as e:
            raise HTTPException(400, str(e)) from e
        except PermissionError as e:
            raise HTTPException(400, "permission denied on the serial port (dialout group / udev rules?)") from e
        finally:
            scan_lock.release()
        result = fleet.register(det.info, det.diff_text, det.status_text)
        result["warnings"] = det.info.get("warnings", [])
        return result

    # ---------------------------------------------------------------- drones

    @app.get("/api/drones")
    def list_drones() -> Any:
        return fleet.list_drones()

    @app.post("/api/drones", status_code=201)
    def create_drone(body: DroneIn) -> Dict[str, Any]:
        name = (body.name or "").strip()
        if not name:
            raise HTTPException(400, "a name is required")
        return {"id": fleet.create_drone(name)}

    @app.get("/api/drones/{drone_id}")
    def get_drone(drone_id: int) -> Dict[str, Any]:
        return drone_or_404(drone_id)

    @app.patch("/api/drones/{drone_id}")
    def patch_drone(drone_id: int, body: DroneIn) -> Dict[str, Any]:
        fields = body.model_dump(exclude_unset=True)
        if "name" in fields:
            fields["name"] = (fields["name"] or "").strip()
            if not fields["name"]:
                raise HTTPException(400, "the name cannot be empty")
        if not fleet.update_drone(drone_id, fields):
            raise HTTPException(404, "unknown drone")
        return drone_or_404(drone_id)

    @app.delete("/api/drones/{drone_id}", status_code=204)
    def delete_drone(drone_id: int) -> None:
        try:
            photo = fleet.delete_drone(drone_id)
        except KeyError:
            raise HTTPException(404, "unknown drone")
        if photo:
            (photos_dir / photo).unlink(missing_ok=True)

    @app.put("/api/drones/{drone_id}/photo")
    async def put_photo(drone_id: int, request: Request) -> Dict[str, Any]:
        kind = PHOTO_TYPES.get((request.headers.get("content-type") or "").split(";")[0].strip())
        if kind is None:
            raise HTTPException(415, "unsupported image format: use a JPEG, PNG or WebP photo")
        data = await request.body()
        if not data or len(data) > MAX_PHOTO_BYTES:
            raise HTTPException(413, "empty image or larger than 10 MB")
        if not _looks_like(kind, data):
            raise HTTPException(415, "the file is not a valid %s image" % kind)
        drone_or_404(drone_id)
        name = "drone-%d-%d.%s" % (drone_id, int(time.time()), kind)
        (photos_dir / name).write_bytes(data)
        old = fleet.set_photo(drone_id, name)
        if old and old != name:
            (photos_dir / old).unlink(missing_ok=True)
        return {"photo": name}

    @app.delete("/api/drones/{drone_id}/photo", status_code=204)
    def delete_photo(drone_id: int) -> None:
        drone_or_404(drone_id)
        old = fleet.set_photo(drone_id, None)
        if old:
            (photos_dir / old).unlink(missing_ok=True)

    # ------------------------------------------------------------ components

    @app.post("/api/drones/{drone_id}/components", status_code=201)
    def add_component(drone_id: int, body: ComponentIn) -> Dict[str, Any]:
        type_ = (body.type or "").strip()
        if not type_:
            raise HTTPException(400, "a type is required")
        try:
            return {"id": fleet.add_component(drone_id, type_, body.model or "", body.specs)}
        except KeyError:
            raise HTTPException(404, "unknown drone")

    @app.patch("/api/components/{component_id}")
    def patch_component(component_id: int, body: ComponentIn) -> Dict[str, str]:
        fields = body.model_dump(exclude_unset=True)
        if "type" in fields and not (fields["type"] or "").strip():
            raise HTTPException(400, "the type cannot be empty")
        if not fleet.update_component(component_id, fields):
            raise HTTPException(404, "unknown component")
        return {"status": "ok"}

    @app.delete("/api/components/{component_id}", status_code=204)
    def delete_component(component_id: int) -> None:
        if not fleet.delete_component(component_id):
            raise HTTPException(404, "unknown component")

    # ------------------------------------------------------------- snapshots
    # (declared before /api/snapshots/{id} so that "diff" is not taken for an id)

    @app.get("/api/snapshots/diff")
    def snapshot_diff(a: int, b: int, context: int = 3, calibration: bool = False) -> Dict[str, Any]:
        sa, sb = fleet.get_snapshot(a), fleet.get_snapshot(b)
        if sa is None or sb is None:
            raise HTTPException(404, "unknown snapshot")
        meta = lambda s: {k: s[k] for k in ("id", "drone_id", "taken_at", "firmware", "version", "board")}  # noqa: E731
        out = side_by_side(sa["diff_text"], sb["diff_text"], context, calibration)
        out.update(a=meta(sa), b=meta(sb))
        return out

    @app.get("/api/snapshots/{snapshot_id}")
    def get_snapshot(snapshot_id: int) -> Dict[str, Any]:
        s = fleet.get_snapshot(snapshot_id)
        if s is None:
            raise HTTPException(404, "unknown snapshot")
        return s

    @app.delete("/api/snapshots/{snapshot_id}", status_code=204)
    def delete_snapshot(snapshot_id: int) -> None:
        if not fleet.delete_snapshot(snapshot_id):
            raise HTTPException(404, "unknown snapshot")

    # ------------------------------------------------------------- flight spots

    @app.get("/api/spots")
    def list_spots() -> Any:
        return fleet.list_spots()

    @app.post("/api/spots", status_code=201)
    def create_spot(body: SpotIn) -> Dict[str, Any]:
        if not body.name or body.lat is None or body.lon is None:
            raise HTTPException(422, "name, lat and lon are required")
        return fleet.add_spot(body.name, body.lat, body.lon, body.notes or "")

    @app.patch("/api/spots/{spot_id}")
    def update_spot(spot_id: int, body: SpotIn) -> Dict[str, Any]:
        if fleet.get_spot(spot_id) is None:
            raise HTTPException(404, "unknown spot")
        return fleet.update_spot(spot_id, **body.model_dump())

    @app.delete("/api/spots/{spot_id}", status_code=204)
    def delete_spot(spot_id: int) -> None:
        if not fleet.delete_spot(spot_id):
            raise HTTPException(404, "unknown spot")

    # ------------------------------------------------------------- links

    @app.get("/api/links")
    def list_links() -> Any:
        return fleet.list_links()

    @app.post("/api/link-sections", status_code=201)
    def create_section(body: SectionIn) -> Dict[str, Any]:
        if not body.name:
            raise HTTPException(422, "name is required")
        return fleet.add_section(body.name, body.icon or "")

    @app.patch("/api/link-sections/{section_id}")
    def update_section(section_id: int, body: SectionIn) -> Dict[str, Any]:
        sec = fleet.update_section(section_id, **body.model_dump())
        if sec is None:
            raise HTTPException(404, "unknown section")
        return sec

    @app.delete("/api/link-sections/{section_id}", status_code=204)
    def delete_section(section_id: int) -> None:
        if not fleet.delete_section(section_id):
            raise HTTPException(404, "unknown section")

    @app.post("/api/link-sections/{section_id}/links", status_code=201)
    def create_link(section_id: int, body: LinkIn) -> Dict[str, Any]:
        if not body.title or not body.url:
            raise HTTPException(422, "title and url are required")
        link = fleet.add_link(section_id, body.title, body.url, body.description or "")
        if link is None:
            raise HTTPException(404, "unknown section")
        return link

    @app.patch("/api/links/{link_id}")
    def update_link(link_id: int, body: LinkIn) -> Dict[str, Any]:
        if fleet.get_link(link_id) is None:
            raise HTTPException(404, "unknown link")
        return fleet.update_link(link_id, **body.model_dump())

    @app.delete("/api/links/{link_id}", status_code=204)
    def delete_link(link_id: int) -> None:
        if not fleet.delete_link(link_id):
            raise HTTPException(404, "unknown link")

    # ------------------------------------------------------------- tools

    @app.get("/api/tools")
    def list_tools() -> Any:
        return fleet.list_tools()

    @app.post("/api/tools", status_code=201)
    def create_tool(body: ToolIn) -> Dict[str, Any]:
        if not body.title or not body.url:
            raise HTTPException(422, "title and url are required")
        return fleet.add_tool(body.kind or "online", body.title, body.url, body.description or "", body.connection or "")

    @app.patch("/api/tools/{tool_id}")
    def update_tool(tool_id: int, body: ToolIn) -> Dict[str, Any]:
        if fleet.get_tool(tool_id) is None:
            raise HTTPException(404, "unknown tool")
        return fleet.update_tool(tool_id, **body.model_dump())

    @app.delete("/api/tools/{tool_id}", status_code=204)
    def delete_tool(tool_id: int) -> None:
        if not fleet.delete_tool(tool_id):
            raise HTTPException(404, "unknown tool")

    return app
