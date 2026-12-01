"""4.7 OPT-16: the level list comes from the platform (participate / display
name / default level), UE reports its real map path, and moving the default
writes both datasets together."""

import os
import sys

import pytest

BACKEND_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
for path in (BACKEND_DIR, os.path.dirname(os.path.abspath(__file__))):
    if path not in sys.path:
        sys.path.insert(0, path)

from scene_presentation.level_switch import (  # noqa: E402
    default_display_names,
    level_switch_with_defaults,
    map_path_of,
    valid_map_path,
)
from test_level_switch import COVER, UE_KEY, env, level_switch_of  # noqa: E402,F401

FADE = {"mode": "fade", "duration_s": 0.5, "show_progress": True}


def row(pid, revision=0, **extra):
    return {"project_id": pid, "expected_revision": revision, "transition": FADE, **extra}


def ue_list(client, scene="standard.factory", map_path="", project_id=None):
    headers = {"X-OntoTwin-UE-Project-Id": UE_KEY, "X-OntoTwin-UE-Scene-Id": scene}
    if map_path:
        headers["X-OntoTwin-Map-Path"] = map_path
    if project_id:
        headers["X-OntoTwin-Project-Id"] = project_id
    response = client.post("/api/v2/scene-presentation/levels", json={}, headers=headers)
    assert response.status_code == 200, response.get_json()
    return response.get_json()


# ── helpers ────────────────────────────────────────────────────────

def test_defaults_participate_and_ignore_bad_values():
    config = level_switch_with_defaults(None)
    assert config["participate"] is True and config["display_name"] == "" and not config["is_default"]
    config = level_switch_with_defaults({"participate": "no", "display_name": 5, "is_default": "yes"})
    assert config["participate"] is True and config["display_name"] == "" and not config["is_default"]
    assert level_switch_with_defaults({"participate": False})["participate"] is False


def test_display_name_uses_area_only_when_it_holds_one_map():
    rows = [
        {"project_id": "a", "project_name": "1层", "scene_key": "s1", "factory_id": "bj", "factory_name": "北京公司"},
        {"project_id": "b", "project_name": "0bay", "scene_key": "s2", "factory_id": "sh", "factory_name": "上海公司"},
        {"project_id": "c", "project_name": "2层", "scene_key": "s3", "factory_id": "sh", "factory_name": "上海公司"},
        {"project_id": "d", "project_name": "", "scene_key": "/Game/X/Maps/Y", "factory_id": "", "factory_name": ""},
    ]
    assert default_display_names(rows) == {"a": "北京公司", "b": "0bay", "c": "2层", "d": "Y"}


def test_map_path_prefers_level_path_then_scene_id():
    assert map_path_of({"level_path": "/Game/A", "scene_key": "x"}) == "/Game/A"
    assert map_path_of({"level_path": "x", "scene_key": "/Game/B"}) == "/Game/B"
    assert map_path_of({"level_path": "", "scene_key": "standard.factory"}) == ""
    assert valid_map_path("/Game/A") == "/Game/A"
    assert valid_map_path("Game/A") == "" and valid_map_path("/Game/\nA") == "" and valid_map_path(None) == ""


# ── UE list ────────────────────────────────────────────────────────

def test_ue_list_same_program_same_org_participating_only(env):
    store, directory, service, client = env
    service.save_rows("p_factory", [row("p_hall", participate=False)])
    body = ue_list(client)
    assert body["current_bound"] and body["current_participates"]
    assert [item["scene_id"] for item in body["levels"]] == ["standard.factory", "standard.blank"]
    factory = body["levels"][0]
    assert factory["map_path"] == "/Game/StandardScenes/Maps/Factory" and factory["display_name"] == "P_FACTORY"
    # standard.blank has no real path yet: UE falls back to its project settings.
    assert body["levels"][1]["map_path"] == "" and body["levels"][1]["display_name"] == "空地区域"
    assert all(item["project_id"] not in ("p_other_org", "p_other_ue") for item in body["levels"])


def test_ue_list_fills_level_path_from_reported_map(env):
    _, directory, _, client = env
    body = ue_list(client, scene="standard.blank", map_path="/Game/StandardScenes/Maps/BlankSite")
    assert directory.filled == [(UE_KEY, "standard.blank", "/Game/StandardScenes/Maps/BlankSite")]
    blank = next(item for item in body["levels"] if item["scene_id"] == "standard.blank")
    assert blank["map_path"] == "/Game/StandardScenes/Maps/BlankSite"
    # A path is never overwritten.
    ue_list(client, scene="standard.factory", map_path="/Game/Elsewhere")
    assert directory.level_paths["standard.factory"] == "/Game/StandardScenes/Maps/Factory"


def test_ue_list_on_unbound_map_uses_the_single_org_and_ignores_project_id(env):
    _, directory, _, client = env
    del directory.levels["p_other_org"]
    body = ue_list(client, scene="not.bound", project_id="p_stale_project")
    assert not body["current_bound"] and len(body["levels"]) == 3


def test_ue_list_on_unbound_map_with_two_orgs_is_empty(env):
    _, _, _, client = env
    body = ue_list(client, scene="not.bound")
    assert body["levels"] == []


def test_ue_list_requires_ue_identity(env):
    _, _, _, client = env
    response = client.post("/api/v2/scene-presentation/levels", json={})
    assert response.status_code == 400


def test_display_name_override_reaches_ue_and_page(env):
    _, _, service, client = env
    result = service.save_rows("p_factory", [row("p_factory", display_name="  北京公司 ")])
    assert result["results"][0]["display_name"] == "北京公司"
    assert ue_list(client)["current_display_name"] == "北京公司"
    page = service.get_config("p_factory")
    current = next(item for item in page["rows"] if item["is_current"])
    assert current["display_name"] == "北京公司" and current["default_name"] == "P_FACTORY"


def test_display_name_too_long_is_rejected(env):
    _, _, service, _ = env
    result = service.save_rows("p_factory", [row("p_factory", display_name="长" * 41)])
    assert result["results"][0]["status"] == "invalid"


# ── default level ──────────────────────────────────────────────────

def test_set_move_and_clear_default(env):
    store, _, service, client = env
    result = service.save_rows("p_factory", [], default={"project_id": "p_hall"})
    assert result["default"] == {"status": "ok", "project_id": "p_hall"}
    body = ue_list(client)
    assert body["levels"][0]["scene_id"] == "/Game/StandardScenes/Maps/Exhibition" and body["levels"][0]["is_default"]
    page = service.get_config("p_factory")
    assert page["default_project_id"] == "p_hall" and not page["default_locked"]

    result = service.save_rows("p_factory", [], default={"project_id": "p_factory"})
    assert result["default"]["status"] == "ok"
    assert not (level_switch_of(store, "p_hall") or {}).get("is_default")
    assert level_switch_of(store, "p_factory")["default_for"] == {"ue": UE_KEY, "scene": "standard.factory"}

    assert service.save_rows("p_factory", [], default={"project_id": "p_factory"})["default"]["status"] == "unchanged"
    assert service.save_rows("p_factory", [], default={"project_id": ""})["default"]["status"] == "ok"
    assert not any(item["is_default"] for item in ue_list(client)["levels"])


def test_default_needs_edit_on_both_rows_and_locks_column(env):
    store, _, service, _ = env
    # p_blank is view-only: it cannot become the default...
    assert service.save_rows("p_factory", [], default={"project_id": "p_blank"})["default"]["status"] == "forbidden"
    # ...and once it is the default (set by someone who can), nobody without edit can move it.
    store.transact_project("p_blank", lambda working: working.setdefault("scene_interactions", {}).update(
        level_switch={"is_default": True, "default_set_at": 1.0,
                      "default_for": {"ue": UE_KEY, "scene": "standard.blank"}}))
    page = service.get_config("p_factory")
    assert page["default_project_id"] == "p_blank" and page["default_locked"]
    result = service.save_rows("p_factory", [], default={"project_id": "p_hall"})
    assert result["default"]["status"] == "forbidden"
    assert not (level_switch_of(store, "p_hall") or {}).get("is_default")


def test_only_participating_levels_can_be_default_and_opting_out_clears_it(env):
    store, _, service, client = env
    service.save_rows("p_factory", [row("p_hall", participate=False)])
    result = service.save_rows("p_factory", [], default={"project_id": "p_hall"})
    assert result["default"]["status"] == "invalid"

    service.save_rows("p_factory", [row("p_hall", 1, participate=True)], default={"project_id": "p_hall"})
    assert level_switch_of(store, "p_hall")["is_default"] is True
    service.save_rows("p_factory", [row("p_hall", 2, participate=False)])
    assert "is_default" not in level_switch_of(store, "p_hall")
    assert ue_list(client)["levels"][0]["is_default"] is False


def test_default_expires_when_dataset_is_rebound_elsewhere(env):
    _, directory, service, client = env
    service.save_rows("p_factory", [], default={"project_id": "p_hall"})
    org, ue, _, name, access = directory.levels["p_hall"]
    directory.levels["p_hall"] = (org, ue, "standard.hall2", name, access)   # same dataset, another map
    assert not any(item["is_default"] for item in ue_list(client)["levels"])
    assert service.get_config("p_factory")["default_project_id"] == ""


def test_newest_default_wins_after_a_race(env):
    store, _, _, client = env
    for pid, scene, at in (("p_factory", "standard.factory", 1.0),
                           ("p_hall", "/Game/StandardScenes/Maps/Exhibition", 2.0)):
        store.transact_project(pid, lambda working, scene=scene, at=at: working.setdefault(
            "scene_interactions", {}).update(level_switch={
                "is_default": True, "default_set_at": at, "default_for": {"ue": UE_KEY, "scene": scene}}))
    levels = ue_list(client)["levels"]
    assert [item["is_default"] for item in levels].count(True) == 1
    assert levels[0]["project_id"] == "p_hall"


def test_default_write_is_all_or_nothing(env):
    store, directory, service, _ = env
    service.save_rows("p_factory", [], default={"project_id": "p_hall"})

    def broken(project_ids, updater):
        raise ValueError("project not found")

    directory.transact_projects = broken
    result = service.save_rows("p_factory", [], default={"project_id": "p_factory"})
    assert result["default"]["status"] == "not_found"
    assert level_switch_of(store, "p_hall")["is_default"] is True
    assert not level_switch_of(store, "p_factory")


def test_put_route_passes_default(env):
    _, _, _, client = env
    response = client.put("/api/v2/scene-presentation/level-switch",
                          json={"project_id": "p_factory", "rows": [], "default": {"project_id": "p_hall"}})
    assert response.status_code == 200 and response.get_json()["default"]["status"] == "ok"
    response = client.put("/api/v2/scene-presentation/level-switch", json={"project_id": "p_factory", "rows": []})
    assert response.status_code == 400


# ── PostgreSQL: the two-row default write really is one transaction ───────────

@pytest.fixture
def pg_store():
    import threading
    import uuid
    if not os.environ.get("ONTOTWIN_TEST_PG_URL"):
        pytest.skip("requires isolated PostgreSQL test database")
    from db import pg as pg_db
    from project_store_pg import ProjectStorePG
    pg_db.DATABASE_URL = os.environ["ONTOTWIN_TEST_PG_URL"]
    if not pg_db.ping():
        pytest.skip("PostgreSQL is unavailable")
    store = object.__new__(ProjectStorePG)
    store._lock = threading.RLock()
    store._active_id = None
    store._current = None
    store._dirty = False
    ids = [f"opt16_{name}_{uuid.uuid4().hex}" for name in ("a", "b")]
    for pid in ids:
        store.create_project(pid, project_id=pid, dataset={"id": pid, "name": pid})
    yield store, ids
    with pg_db.get_conn() as conn, conn.cursor() as cur:
        cur.execute("DELETE FROM project WHERE id = ANY(%s)", (ids,))


def test_pg_transact_projects_saves_both_or_neither(pg_store):
    store, (a, b) = pg_store

    def move(workings):
        workings[a].setdefault("scene_interactions", {})["level_switch"] = {"is_default": False}
        workings[b].setdefault("scene_interactions", {})["level_switch"] = {"is_default": True}

    store.transact_projects([b, a], move)
    assert store.read_project(a)["scene_interactions"]["level_switch"] == {"is_default": False}
    assert store.read_project(b)["scene_interactions"]["level_switch"] == {"is_default": True}

    def half_then_fail(workings):
        workings[a]["scene_interactions"]["level_switch"] = {"is_default": True}
        workings[b]["scene_interactions"]["level_switch"] = {}
        raise RuntimeError("boom")

    with pytest.raises(RuntimeError):
        store.transact_projects([a, b], half_then_fail)
    assert store.read_project(a)["scene_interactions"]["level_switch"] == {"is_default": False}
    assert store.read_project(b)["scene_interactions"]["level_switch"] == {"is_default": True}

    with pytest.raises(ValueError):
        store.transact_projects([a, "opt16_missing"], move)
