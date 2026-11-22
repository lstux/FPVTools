import pytest
from fastapi.testclient import TestClient

from fleetmanager.db import Fleet
from fleetmanager.server import create_app


@pytest.fixture
def env(tmp_path):
    fleet = Fleet(tmp_path / "fleet.db")
    yield fleet, TestClient(create_app(fleet, tmp_path / "photos")), tmp_path
    fleet.close()


def test_seed_content_from_the_site(env):
    _, client, _ = env
    sections = client.get("/api/links").json()
    assert len(sections) == 9
    assert sum(len(s["links"]) for s in sections) == 96
    assert sections[0]["name"] == "Radio · ExpressLRS"
    tools = client.get("/api/tools").json()
    assert [t["kind"] for t in tools].count("online") == 5
    assert [t["kind"] for t in tools].count("installed") == 3
    assert {t["connection"] for t in tools} == {"USB série", "fichier", "USB", ""}


def test_seed_runs_once_and_deletions_stick(env):
    fleet, client, tmp_path = env
    for t in client.get("/api/tools").json():
        assert client.delete(f"/api/tools/{t['id']}").status_code == 204
    for s in client.get("/api/links").json():
        assert client.delete(f"/api/link-sections/{s['id']}").status_code == 204
    fleet.close()
    again = Fleet(tmp_path / "fleet.db")  # reopened: must not seed again
    try:
        assert again.list_tools() == [] and again.list_links() == []
    finally:
        again.close()
    fleet.__init__(tmp_path / "fleet.db")  # let the fixture close it


def test_deleting_a_section_deletes_its_links(env):
    fleet, client, _ = env
    sec = client.get("/api/links").json()[0]
    client.delete(f"/api/link-sections/{sec['id']}")
    assert fleet.get_link(sec["links"][0]["id"]) is None


def test_link_crud(env):
    _, client, _ = env
    sec = client.post("/api/link-sections", json={"name": "Spots", "icon": "📍"}).json()
    assert sec["name"] == "Spots" and sec["links"] == []
    link = client.post(f"/api/link-sections/{sec['id']}/links", json={"title": "A", "url": "https://a.example/", "description": "d"}).json()
    client.post(f"/api/link-sections/{sec['id']}/links", json={"title": "B", "url": "http://b.example"})
    r = client.patch(f"/api/links/{link['id']}", json={"title": "A2"})
    assert r.json()["title"] == "A2" and r.json()["url"] == "https://a.example/"
    sec2 = client.patch(f"/api/link-sections/{sec['id']}", json={"name": "Terrains"}).json()
    assert sec2["name"] == "Terrains" and [l["title"] for l in sec2["links"]] == ["A2", "B"]
    assert client.delete(f"/api/links/{link['id']}").status_code == 204
    assert client.delete(f"/api/links/{link['id']}").status_code == 404
    assert client.post("/api/link-sections/9999/links", json={"title": "x", "url": "https://x"}).status_code == 404


@pytest.mark.parametrize("url", ["javascript:alert(1)", "ftp://x", "//x.example", "  ", ""])
def test_links_and_tools_only_accept_http_urls(env, url):
    _, client, _ = env
    sec = client.get("/api/links").json()[0]
    assert client.post(f"/api/link-sections/{sec['id']}/links", json={"title": "x", "url": url}).status_code == 422
    assert client.post("/api/tools", json={"title": "x", "url": url}).status_code == 422
    assert client.patch(f"/api/links/{sec['links'][0]['id']}", json={"url": url}).status_code == 422


def test_tool_crud_and_kind(env):
    _, client, _ = env
    t = client.post("/api/tools", json={"title": "Zadig", "url": "https://zadig.akeo.ie/", "kind": "installed", "connection": "USB"}).json()
    assert t["kind"] == "installed" and t["connection"] == "USB"
    assert client.patch(f"/api/tools/{t['id']}", json={"connection": ""}).json()["connection"] == ""
    assert client.patch(f"/api/tools/{t['id']}", json={"kind": "nope"}).status_code == 422
    assert client.post("/api/tools", json={"title": "No url"}).status_code == 422
    assert client.delete(f"/api/tools/{t['id']}").status_code == 204
    assert client.patch(f"/api/tools/{t['id']}", json={"title": "x"}).status_code == 404


def test_spot_crud_and_validation(env):
    _, client, _ = env
    assert client.get("/api/spots").json() == []
    s = client.post("/api/spots", json={"name": "Champ de Bob", "lat": 47.27, "lon": -2.21, "notes": "vent d'ouest"}).json()
    assert s["lat"] == 47.27 and s["notes"] == "vent d'ouest" and s["created_at"]
    client.post("/api/spots", json={"name": "alpha", "lat": 1, "lon": 2})
    assert [x["name"] for x in client.get("/api/spots").json()] == ["alpha", "Champ de Bob"]
    r = client.patch(f"/api/spots/{s['id']}", json={"notes": "", "name": "Champ"})
    assert r.json()["notes"] == "" and r.json()["name"] == "Champ" and r.json()["lat"] == 47.27
    assert client.post("/api/spots", json={"name": "x", "lat": 91, "lon": 0}).status_code == 422
    assert client.post("/api/spots", json={"name": "x", "lat": 0, "lon": 181}).status_code == 422
    assert client.post("/api/spots", json={"name": "  ", "lat": 0, "lon": 0}).status_code == 422
    assert client.post("/api/spots", json={"lat": 0, "lon": 0}).status_code == 422
    assert client.delete(f"/api/spots/{s['id']}").status_code == 204
    assert client.delete(f"/api/spots/{s['id']}").status_code == 404
    assert client.patch("/api/spots/999", json={"name": "x"}).status_code == 404
