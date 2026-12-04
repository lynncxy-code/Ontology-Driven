"""4.7 NEW-14 level switch: transition storage, row-wise cross-dataset save,
permission/organisation isolation and the read-only batch status lookup."""

import os
import sys
import tempfile
from unittest.mock import MagicMock, patch

import pytest
from flask import Flask

BACKEND_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
if BACKEND_DIR not in sys.path:
    sys.path.insert(0, BACKEND_DIR)

from project_store import ProjectStore
from scene_interaction.catalog import ResourceCatalog
from scene_interaction.service import RuntimeStatusRegistry, SceneInteractionService
from scene_presentation import register_scene_presentation_routes
from scene_presentation.level_switch import (
    LevelSwitchRequestError,
    LevelSwitchService,
    LevelSwitchValidationError,
    PgLevelDirectory,
    default_transition,
    validate_transition,
)

UE_KEY = "ueproj_standard"
UE_HEADERS = {"X-OntoTwin-UE-Project-Id": UE_KEY, "X-OntoTwin-UE-Scene-Id": "standard.factory"}
COVER = {"mode": "cover", "duration_s": 1.0, "show_progress": True}
DISSOLVE = {"mode": "dissolve", "duration_s": 1.5, "show_progress": False}

# project_id -> (organization, UE program, scene key, scene name, access)
LEVELS = {
    "p_factory": ("org1", "ue1", "standard.factory", "/Game/StandardScenes/Maps/Factory", "edit"),
    "p_hall": ("org1", "ue1", "/Game/StandardScenes/Maps/Exhibition", "", "edit"),
    "p_blank": ("org1", "ue1", "standard.blank", "BlankSite", "view"),
    "p_other_org": ("org2", "ue1", "other.level", "Other", "edit"),
    "p_other_ue": ("org1", "ue2", "standard.factory", "Factory", "edit"),
}
# OPT-16: project_id -> (factory id, factory / 区域 name); level_path per scene key.
FACTORIES = {"p_factory": ("f_std", "标准工程"), "p_hall": ("f_std", "标准工程"), "p_blank": ("f_blank", "空地区域"),
             "p_other_org": ("f_other", "别的公司"), "p_other_ue": ("f_std", "标准工程")}
LEVEL_PATHS = {"standard.factory": "/Game/StandardScenes/Maps/Factory", "standard.blank": "standard.blank"}


class FakeDirectory:
    def __init__(self, store):
        self.store = store
        self.levels = dict(LEVELS)
        self.permission_calls = []
        self.level_paths = dict(LEVEL_PATHS)
        self.filled = []

    def _level_switch(self, pid):
        return (self.store.read_project(pid).get("scene_interactions") or {}).get("level_switch")

    def scene_bindings(self, ue_key, scene_keys):
        program = {"ueproj_standard": "ue1", "ueproj_other": "ue2"}.get(ue_key)
        return [{"scene_key": scene, "project_id": pid, "project_name": pid.upper(),
                 "level_switch": self._level_switch(pid)}
                for pid, (_, ue, scene, _, _) in self.levels.items() if ue == program and scene in scene_keys]

    def project_binding(self, project_id):
        if project_id not in self.levels:
            return None
        org, ue, scene, _, _ = self.levels[project_id]
        return {"ue_internal_id": ue, "ue_key": UE_KEY if ue == "ue1" else "ueproj_other", "ue_name": "Standard",
                "scene_key": scene, "organization_id": org}

    def program_levels(self, ue_internal_id):
        return [{"scene_key": scene, "scene_name": name, "project_id": pid, "project_name": pid.upper(),
                 "organization_id": org, "level_switch": self._level_switch(pid),
                 "factory_id": FACTORIES[pid][0], "factory_name": FACTORIES[pid][1],
                 "level_path": self.level_paths.get(scene, "")}
                for pid, (org, ue, scene, name, _) in self.levels.items() if ue == ue_internal_id]

    def ue_levels(self, ue_key):
        program = {"ueproj_standard": "ue1", "ueproj_other": "ue2"}.get(ue_key)
        return self.program_levels(program) if program else []

    def fill_level_path(self, ue_key, scene_key, map_path):
        self.filled.append((ue_key, scene_key, map_path))
        if not self.level_paths.get(scene_key, "").startswith("/"):
            self.level_paths[scene_key] = map_path

    def transact_projects(self, project_ids, updater):
        # All-or-nothing like the PG store: work on copies, write only on success.
        import copy as _copy
        workings = {pid: _copy.deepcopy(self.store.read_project(pid)) for pid in project_ids}
        result = updater(workings)
        for pid, working in workings.items():
            def put(target, value=working):
                target["scene_interactions"] = value.get("scene_interactions")
            self.store.transact_project(pid, put)
        return result

    def permissions(self, project_ids):
        self.permission_calls.append(list(project_ids))
        return {pid: self.levels[pid][4] for pid in project_ids}

    def transact_project(self, project_id, updater):
        return self.store.transact_project(project_id, updater)


@pytest.fixture
def env():
    temp = tempfile.TemporaryDirectory()
    store = ProjectStore(os.path.join(temp.name, "projects"), os.path.join(temp.name, "active.json"))
    for pid in LEVELS:
        store.create_project(pid.upper(), project_id=pid, dataset={"id": pid, "name": pid.upper()})
    store.activate("p_factory") if hasattr(store, "activate") else None
    directory = FakeDirectory(store)
    service = LevelSwitchService(store, directory)
    app = Flask(__name__)
    register_scene_presentation_routes(app, store, RuntimeStatusRegistry().list_recent, level_directory=directory)
    yield store, directory, service, app.test_client()
    temp.cleanup()


def level_switch_of(store, pid):
    return (store.read_project(pid).get("scene_interactions") or {}).get("level_switch")


# ── validation ─────────────────────────────────────────────────────

def test_validation_accepts_three_modes_and_range_edges():
    for mode in ("fade", "cover", "dissolve"):
        assert validate_transition({"mode": mode, "duration_s": 0.2, "show_progress": False})["mode"] == mode
    assert validate_transition({"mode": "fade", "duration_s": 3, "show_progress": True})["duration_s"] == 3.0


@pytest.mark.parametrize("payload, path", [
    ({"mode": "video", "duration_s": 1, "show_progress": True}, "transition.mode"),
    ({"mode": "camera_dive", "duration_s": 1, "show_progress": True}, "transition.mode"),
    ({"mode": "fx", "duration_s": 1, "show_progress": True}, "transition.mode"),
    ({"mode": "wipe", "duration_s": 1, "show_progress": True}, "transition.mode"),
    ({"mode": "fade", "duration_s": 0.1, "show_progress": True}, "transition.duration_s"),
    ({"mode": "fade", "duration_s": 3.5, "show_progress": True}, "transition.duration_s"),
    ({"mode": "fade", "duration_s": float("nan"), "show_progress": True}, "transition.duration_s"),
    ({"mode": "fade", "duration_s": True, "show_progress": True}, "transition.duration_s"),
    ({"mode": "fade", "duration_s": "1", "show_progress": True}, "transition.duration_s"),
    ({"mode": "fade", "duration_s": 1, "show_progress": 1}, "transition.show_progress"),
    ({"mode": "fade", "duration_s": 1, "show_progress": True, "extra": 1}, "transition.extra"),
])
def test_validation_rejects_bad_values(payload, path):
    with pytest.raises(LevelSwitchValidationError) as caught:
        validate_transition(payload)
    assert path in [item["path"] for item in caught.value.errors]


def test_reserved_modes_explain_missing_material():
    with pytest.raises(LevelSwitchValidationError) as caught:
        validate_transition({"mode": "video", "duration_s": 1, "show_progress": True})
    assert "待补充素材" in caught.value.errors[0]["message"]


# ── configuration page ─────────────────────────────────────────────

def test_page_lists_same_program_same_org_only(env):
    _, _, service, _ = env
    page = service.get_config("p_factory")
    assert page["state"] == "bound"
    # OPT-16: default first, then by display name; the current row is only marked.
    assert [row["project_id"] for row in page["rows"]] == ["p_factory", "p_hall", "p_blank"]
    first = next(row for row in page["rows"] if row["is_current"])
    assert first["is_current"] and first["level_name"] == "Factory" and first["can_edit"]
    assert first["revision"] == 0 and first["transition"] == default_transition()
    blank = next(row for row in page["rows"] if row["project_id"] == "p_blank")
    assert blank["access"] == "view" and not blank["can_edit"]
    hall = next(row for row in page["rows"] if row["project_id"] == "p_hall")
    assert hall["level_name"] == "Exhibition"
    modes = {item["id"]: item["available"] for item in page["options"]["modes"]}
    assert modes == {"fade": True, "cover": True, "dissolve": True,
                     "video": False, "camera_dive": False, "fx": False}


def test_unbound_current_dataset_returns_empty_state(env):
    _, directory, service, _ = env
    directory.levels["p_lonely"] = ("org1", None, "", "", "edit")
    directory.project_binding = lambda pid: None
    page = service.get_config("p_lonely")
    assert page["state"] == "unbound" and page["rows"] == []


def test_row_save_writes_target_dataset_only_and_bumps_own_revision(env):
    store, _, service, _ = env
    scene_before = store.read_project("p_hall")["scene_interactions"].get("revision")
    result = service.save_rows("p_factory", [{"project_id": "p_hall", "expected_revision": 0, "transition": COVER}])
    assert result["results"] == [{"project_id": "p_hall", "status": "ok", "revision": 1, "transition": COVER,
                                  "participate": True, "display_name": ""}]
    assert level_switch_of(store, "p_hall") == {"transition": COVER, "revision": 1}
    assert level_switch_of(store, "p_factory") is None
    assert store.read_project("p_hall")["scene_interactions"].get("revision") == scene_before


def test_rows_succeed_or_fail_independently(env):
    store, _, service, _ = env
    service.save_rows("p_factory", [{"project_id": "p_hall", "expected_revision": 0, "transition": COVER}])
    result = service.save_rows("p_factory", [
        {"project_id": "p_factory", "expected_revision": 0, "transition": DISSOLVE},
        {"project_id": "p_hall", "expected_revision": 0, "transition": DISSOLVE},       # stale
        {"project_id": "p_blank", "expected_revision": 0, "transition": DISSOLVE},      # view only
        {"project_id": "p_other_org", "expected_revision": 0, "transition": DISSOLVE},  # other org
        {"project_id": "p_other_ue", "expected_revision": 0, "transition": DISSOLVE},   # other program
        {"project_id": "p_factory", "expected_revision": 1, "transition": {"mode": "fx"}},
    ])
    statuses = [(item["project_id"], item["status"]) for item in result["results"]]
    assert statuses == [("p_factory", "ok"), ("p_hall", "conflict"), ("p_blank", "forbidden"),
                        ("p_other_org", "not_found"), ("p_other_ue", "not_found"), ("p_factory", "invalid")]
    conflict = result["results"][1]
    assert conflict["revision"] == 1 and conflict["transition"] == COVER and "刷新" in conflict["message"]
    assert level_switch_of(store, "p_factory")["transition"] == DISSOLVE
    assert level_switch_of(store, "p_hall")["transition"] == COVER
    assert level_switch_of(store, "p_blank") is None
    assert level_switch_of(store, "p_other_org") is None and level_switch_of(store, "p_other_ue") is None


def test_save_requires_bound_current_and_rows(env):
    _, _, service, _ = env
    with pytest.raises(LevelSwitchRequestError) as caught:
        service.save_rows("p_factory", [])
    assert caught.value.code == "rows_required"
    with pytest.raises(LevelSwitchRequestError) as caught:
        service.save_rows("missing", [{"project_id": "p_hall", "expected_revision": 0, "transition": COVER}])
    assert caught.value.code == "project_unbound" and caught.value.status == 409


def test_roaming_save_and_transition_save_do_not_conflict(env):
    store, _, service, _ = env
    if hasattr(store, "activate"):
        store.activate("p_hall")
    scenes = SceneInteractionService(store, ResourceCatalog(), RuntimeStatusRegistry())
    scene_revision = store.read_project("p_hall")["scene_interactions"]["revision"]
    service.save_rows("p_factory", [{"project_id": "p_hall", "expected_revision": 0, "transition": COVER}])
    scenes.save_narration_defaults({}, scene_revision)
    result = service.save_rows("p_factory", [{"project_id": "p_hall", "expected_revision": 1, "transition": DISSOLVE}])
    assert result["results"][0]["status"] == "ok"


def test_runtime_projection_carries_level_switch(env):
    store, _, service, _ = env
    if hasattr(store, "activate"):
        store.activate("p_factory")
    scenes = SceneInteractionService(store, ResourceCatalog(), RuntimeStatusRegistry())
    before = scenes.runtime_projection({"mode": "matched"}, "p_factory")
    assert before["level_switch"] == {"revision": 0, "transition": default_transition()}
    service.save_rows("p_factory", [{"project_id": "p_factory", "expected_revision": 0, "transition": COVER}])
    after = scenes.runtime_projection({"mode": "matched"}, "p_factory")
    assert after["level_switch"] == {"revision": 1, "transition": COVER}
    assert before["runtime_token"] == after["runtime_token"]


# ── UE batch status ────────────────────────────────────────────────

def test_level_statuses_reports_bound_unbound_and_target_transition(env):
    _, _, service, client = env
    service.save_rows("p_factory", [{"project_id": "p_hall", "expected_revision": 0, "transition": DISSOLVE}])
    with patch("ue_project_binding.observe_ue_project", side_effect=AssertionError("must not observe")):
        response = client.post("/api/v2/scene-presentation/level-statuses", headers=UE_HEADERS, json={
            "scene_ids": ["standard.factory", "/Game/StandardScenes/Maps/Exhibition", "standard.blank",
                          "standard.unbound", "other.level"]})
    assert response.status_code == 200
    statuses = {item["scene_id"]: item for item in response.get_json()["statuses"]}
    assert statuses["/Game/StandardScenes/Maps/Exhibition"]["transition"] == DISSOLVE
    assert statuses["/Game/StandardScenes/Maps/Exhibition"]["project_name"] == "P_HALL"
    assert statuses["standard.factory"]["project_id"] == "p_factory"
    assert statuses["standard.blank"]["binding_state"] == "bound"
    # Other organisation's level on the same UE program: UE sees it is bound
    # (it can switch there) but the lookup is keyed by UE program, not by user.
    assert statuses["other.level"]["binding_state"] == "bound"
    assert statuses["standard.unbound"] == {"scene_id": "standard.unbound", "binding_state": "unbound",
                                            "project_id": "", "project_name": "",
                                            "transition": default_transition()}


@pytest.mark.parametrize("headers, body, code", [
    ({}, {"scene_ids": ["a"]}, "ue_project_required"),
    (UE_HEADERS, {}, "scene_ids_required"),
    (UE_HEADERS, {"scene_ids": "a"}, "scene_ids_required"),
    (UE_HEADERS, {"scene_ids": [""]}, "invalid_scene_id"),
    (UE_HEADERS, {"scene_ids": [f"s{i}" for i in range(65)]}, "too_many_scene_ids"),
])
def test_level_statuses_rejects_bad_requests(env, headers, body, code):
    _, _, _, client = env
    response = client.post("/api/v2/scene-presentation/level-statuses", headers=headers, json=body)
    assert response.status_code == 400 and response.get_json()["error"] == code


def test_http_page_and_row_save(env):
    store, _, _, client = env
    page = client.get("/api/v2/scene-presentation/level-switch", headers={"X-OntoTwin-Project-Id": "p_factory"})
    assert page.status_code == 200 and page.get_json()["state"] == "bound"
    saved = client.put("/api/v2/scene-presentation/level-switch", headers={"X-OntoTwin-Project-Id": "p_factory"},
                       json={"rows": [{"project_id": "p_hall", "expected_revision": 0, "transition": COVER},
                                      {"project_id": "p_blank", "expected_revision": 0, "transition": COVER}]})
    assert saved.status_code == 200
    assert [item["status"] for item in saved.get_json()["results"]] == ["ok", "forbidden"]
    missing = client.get("/api/v2/scene-presentation/level-switch")
    assert missing.status_code == 400 and missing.get_json()["error"] == "project_id_required"


def test_storage_failure_is_503(env):
    _, directory, _, client = env
    directory.scene_bindings = MagicMock(side_effect=RuntimeError("db down"))
    response = client.post("/api/v2/scene-presentation/level-statuses", headers=UE_HEADERS,
                           json={"scene_ids": ["standard.factory"]})
    assert response.status_code == 503 and response.get_json()["error"] == "storage_unavailable"


# ── PostgreSQL directory: permission mapping ───────────────────────

def test_pg_permissions_map_edit_view_none():
    import tenant_api as tenant

    def allowed(_cur, _user, pid, minimum="view"):
        if pid == "p_edit":
            return {"role": "editor"}
        if pid == "p_view" and minimum == "view":
            return {"role": "viewer"}
        return None

    conn = MagicMock()
    conn.__enter__.return_value = conn
    with patch("db.pg.get_conn", return_value=conn), \
         patch.object(tenant, "_load_session", return_value={"user_id": "u1"}), \
         patch.object(tenant, "_project_allowed", side_effect=allowed):
        roles = PgLevelDirectory(None).permissions(["p_edit", "p_view", "p_none"])
    assert roles == {"p_edit": "edit", "p_view": "view", "p_none": "none"}


def test_pg_permissions_without_session_are_none():
    import tenant_api as tenant

    conn = MagicMock()
    conn.__enter__.return_value = conn
    with patch("db.pg.get_conn", return_value=conn), patch.object(tenant, "_load_session", return_value=None):
        assert PgLevelDirectory(None).permissions(["p1"]) == {"p1": "none"}


# ── app wiring and request guard ───────────────────────────────────

def test_app_registers_routes_and_guard_exemptions():
    import app as app_module
    import project_read_cache

    rules = {(rule.rule, method) for rule in app_module.app.url_map.iter_rules() for method in rule.methods}
    assert ("/api/v2/scene-presentation/level-statuses", "POST") in rules
    assert ("/api/v2/scene-presentation/level-switch", "GET") in rules
    assert ("/api/v2/scene-presentation/level-switch", "PUT") in rules
    # UE on an unbound level carries no project id but must still query.
    assert "/api/v2/scene-presentation/level-statuses" in app_module._V2_PROJECTLESS_EXACT
    # Row-wise writes check edit permission per target dataset themselves.
    assert app_module._V2_ROW_AUTHORIZED_WRITES == {"/api/v2/scene-presentation/level-switch"}
    assert ("POST", "/api/v2/scene-presentation/level-statuses") in project_read_cache.NON_MUTATING_REQUESTS


def test_guard_still_requires_view_on_current_dataset_for_row_save(monkeypatch):
    import app as app_module

    monkeypatch.setenv("ONTOTWIN_STORE", "pg")
    roles = []

    def role(pid, minimum="view"):
        roles.append(minimum)
        return "none"

    monkeypatch.setattr(app_module, "validate_legacy_browser_session", lambda **_: {"user_id": "u"})
    monkeypatch.setattr(app_module, "legacy_project_role", role)
    with app_module.app.test_request_context(
            "/api/v2/scene-presentation/level-switch", method="PUT",
            headers={"X-OntoTwin-Project-Id": "p_factory", "Cookie": "ontotwin_session=x"}, json={"rows": []}):
        response = app_module._bind_explicit_v2_project()
    assert response[1] == 403
    assert roles == ["view"], "the edit gate is skipped; view on the current dataset is still required"
