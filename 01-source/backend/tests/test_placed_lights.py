"""4.7 NEW-16 placed lights: type, parameters, rooms, limits and exclusions."""
from uuid import uuid4

import pytest
from flask import Flask

from scene_presentation import register_scene_presentation_routes
from scene_presentation.placed_lights import TYPE_RID
from scene_presentation.service import environment_projection
from ue_project_binding import rebuild_index

UE = "ACCEPT48_NEW16_LIGHTS"
HEADERS = {"X-OntoTwin-Project-Id": "p_test", "X-OntoTwin-UE-Project-Id": UE,
           "X-OntoTwin-UE-Scene-Id": "/Game/StandardScenes/Maps/Factory"}
CREATE = "/api/v2/runtime-editor/placed-lights"
UPDATE = "/api/v2/runtime-editor/placed-lights/update"
ZONES = {
    "b1": {"zone_id": "b1", "name": "1号楼", "level": "building"},
    "f2": {"zone_id": "f2", "name": "2楼", "parent_zone_id": "b1", "level": "floor"},
    "meeting": {"zone_id": "meeting", "name": "会议室", "parent_zone_id": "f2", "level": "room"},
}


@pytest.fixture
def bound(store):
    store.set_dataset({"bound_ue_project_id": UE})
    rebuild_index(store)
    store.transact_project("p_test", lambda p: p.update(zones=dict(ZONES)))
    return store


@pytest.fixture
def web(bound):
    """The environment blueprint captures its store, so it gets its own app."""
    app = Flask(__name__)
    register_scene_presentation_routes(app, bound, lambda pid: [])
    return app.test_client()


def create(client, light_type="point", **extra):
    body = {"expected_project_id": "p_test", "placement_id": str(uuid4()), "light_type": light_type,
            "position": {"x": 100, "y": -50, "z": 380}, "rotation": {"x": 0, "y": -90, "z": 0}, **extra}
    return client.post(CREATE, headers=HEADERS, json=body), body


def update(client, *updates):
    return client.post(UPDATE, headers=HEADERS, json={"expected_project_id": "p_test", "updates": list(updates)})


def set_limits(store, max_lights, max_shadowed):
    def change(project):
        scene = project.setdefault("scene_interactions", {})
        scene.setdefault("environment", {})["placed_light_limits"] = {
            "max_lights": max_lights, "max_shadowed": max_shadowed}
    store.transact_project("p_test", change)


def test_create_is_idempotent_and_carries_only_light_data(client, bound):
    first, body = create(client, "spot", zone_id="meeting")
    assert first.status_code == 201, first.json
    iid = first.json["instance_id"]
    snapshot = first.json["snapshot"]
    assert snapshot["objectTypeRid"] == TYPE_RID and snapshot["displayName"] == "射灯 01"
    assert "I3D_Representable" not in snapshot["interfaces"]
    light = snapshot["interfaces"]["I3D_Light"]
    assert light == {"light_type": "spot", "enabled": True, "intensity_lm": 1200.0, "color": "warm_white",
                     "radius_cm": 1000.0, "cast_shadows": False, "cone_deg": 30.0, "zone_id": "meeting"}
    assert snapshot["interfaces"]["I3D_Spatial"]["rotation_y"] == -90
    assert first.json["usage"] == {"lights": 1, "shadowed": 0}
    repeat = client.post(CREATE, headers=HEADERS, json=body)
    assert repeat.status_code == 200 and repeat.json["instance_id"] == iid
    assert client.post(CREATE, headers=HEADERS, json={**body, "light_type": "rect"}).status_code == 409
    project = bound.read_project("p_test")
    assert list(project["instances"]) == [iid]
    assert project["object_types"][TYPE_RID]["injected_interfaces"] == ["I3D_Spatial"]
    assert "model_override" not in project["instances"][iid]["render_config"]
    assert create(client, "spot")[0].json["snapshot"]["displayName"] == "射灯 02"


@pytest.mark.parametrize("patch", [{"light_type": "laser"}, {"position": {"x": 1}},
                                   {"rotation": {"x": float("nan"), "y": 0, "z": 0}},
                                   {"zone_id": "f2"}, {"zone_id": "nowhere"}])
def test_invalid_create_changes_nothing(client, bound, patch):
    response, _ = create(client, **patch)
    assert response.status_code == 422, response.json
    assert not bound.read_project("p_test")["instances"]


def test_create_requires_level_identity(client, bound):
    body = {"expected_project_id": "p_test", "placement_id": str(uuid4()), "light_type": "point",
            "position": {"x": 0, "y": 0, "z": 0}}
    no_scene = {k: v for k, v in HEADERS.items() if k != "X-OntoTwin-UE-Scene-Id"}
    assert client.post(CREATE, headers=no_scene, json=body).status_code == 403
    assert client.post(CREATE, headers=HEADERS, json={**body, "expected_project_id": "other"}).status_code == 409


def test_update_parameters_room_and_name(client, bound):
    iid = create(client, "rect")[0].json["instance_id"]
    response = update(client, {"id": iid, "light": {"intensity_lm": 30000, "color": "cool_white", "width_cm": 300},
                               "zone_id": "meeting", "display_name": " 展台灯带 "})
    assert response.status_code == 200, response.json
    light = response.json["snapshots"][0]["interfaces"]["I3D_Light"]
    assert light["intensity_lm"] == 30000 and light["color"] == "cool_white" and light["width_cm"] == 300
    assert light["zone_id"] == "meeting"
    record = bound.read_project("p_test")["instances"][iid]
    assert record["display_name"] == "展台灯带" and record["zone_id"] == "meeting"
    assert update(client, {"id": iid, "zone_id": None}).status_code == 200
    assert bound.read_project("p_test")["instances"][iid]["zone_id"] is None


@pytest.mark.parametrize("light", [{"intensity_lm": 100001}, {"radius_cm": 10}, {"cone_deg": 30},
                                   {"color": "pink"}, {"enabled": 1}, {"light_type": "point"},
                                   {"intensity_lm": True}])
def test_update_rejects_invalid_parameters(client, bound, light):
    iid = create(client, "rect")[0].json["instance_id"]
    response = update(client, {"id": iid, "light": light})
    assert response.status_code == 422, response.json
    assert bound.read_project("p_test")["instances"][iid]["render_config"]["light"]["intensity_lm"] == 1000.0


def test_update_unknown_light_is_not_found(client, bound):
    assert update(client, {"id": "light-missing", "light": {"enabled": False}}).status_code == 404


def test_light_and_shadow_limits(client, bound):
    set_limits(bound, 2, 1)
    first = create(client)[0].json["instance_id"]
    second = create(client)[0].json["instance_id"]
    blocked, _ = create(client)
    assert blocked.status_code == 409 and blocked.json["error"] == "placed_light_limit"
    assert "2 / 2" in blocked.json["message"]
    assert update(client, {"id": first, "light": {"cast_shadows": True}}).status_code == 200
    shadow = update(client, {"id": second, "light": {"cast_shadows": True}})
    assert shadow.status_code == 409 and shadow.json["error"] == "placed_light_shadow_limit"
    # Other changes to an already shadowed light are still allowed.
    assert update(client, {"id": first, "light": {"intensity_lm": 2000}}).status_code == 200


def test_lowering_limits_keeps_existing_lights(client, bound, web):
    ids = [create(client)[0].json["instance_id"] for _ in range(3)]
    set_limits(bound, 1, 0)
    overview = web.get("/api/v2/scene-interactions/placed-lights").get_json()
    assert overview["usage"] == {"lights": 3, "shadowed": 0}
    assert overview["limits"] == {"max_lights": 1, "max_shadowed": 0}
    assert sorted(item["id"] for item in overview["lights"]) == sorted(ids)
    assert create(client)[0].status_code == 409
    assert update(client, {"id": ids[0], "light": {"enabled": False}}).status_code == 200


def test_f10_delete_needs_no_confirmation_and_restore_checks_limits(client, bound):
    iid = create(client, zone_id="meeting")[0].json["instance_id"]

    def edit(action):
        return client.post("/api/v2/runtime-editor/objects/" + action, headers=HEADERS,
                           json={"expected_project_id": "p_test", "ids": [iid]})

    deleted = edit("delete")
    assert deleted.status_code == 200, deleted.json
    assert deleted.json["objects"][0]["reasons"] == []
    set_limits(bound, 1, 16)
    create(client)
    blocked = edit("restore")
    assert blocked.status_code == 409 and blocked.json["error"] == "placed_light_limit"
    assert iid not in bound.read_project("p_test")["instances"]
    set_limits(bound, 2, 16)
    assert edit("restore").status_code == 200
    assert bound.read_project("p_test")["instances"][iid]["zone_id"] == "meeting"


def test_web_trash_restore_checks_limits(client, bound):
    iid = create(client)[0].json["instance_id"]
    client.post("/api/v2/runtime-editor/objects/delete", headers=HEADERS,
                json={"expected_project_id": "p_test", "ids": [iid]})
    set_limits(bound, 0, 0)
    import app as app_module
    from scene_presentation.placed_lights_api import check_trash_restore

    trash_id = next(item["id"] for item in bound.list_trash() if item.get("instance_id") == iid)
    with app_module.app.test_request_context():
        blocked = check_trash_restore(bound, trash_id)
        assert blocked is not None and blocked[1] == 409
        set_limits(bound, 1, 0)
        assert check_trash_restore(bound, trash_id) is None


def test_web_overview_and_group_switches(client, bound, web):
    in_room = create(client, zone_id="meeting")[0].json["instance_id"]
    loose = create(client, "spot")[0].json["instance_id"]
    overview = web.get("/api/v2/scene-interactions/placed-lights").get_json()
    assert overview["zones"] == [{"zone_id": "meeting", "path": "1号楼 / 2楼 / 会议室"}]
    rows = {item["id"]: item for item in overview["lights"]}
    assert rows[in_room]["zone_path"] == "1号楼 / 2楼 / 会议室" and rows[loose]["zone_path"] is None
    assert [item["id"] for item in overview["options"]["colors"]][:3] == ["warm_white", "white", "cool_white"]
    response = web.post("/api/v2/scene-interactions/placed-lights", json={
        "expected_project_id": "p_test",
        "updates": [{"id": in_room, "light": {"enabled": False}}, {"id": loose, "light": {"enabled": False}}],
    })
    assert response.status_code == 200, response.get_json()
    assert all(not item["light"]["enabled"] for item in response.get_json()["lights"])
    stale = web.post("/api/v2/scene-interactions/placed-lights", json={
        "expected_project_id": "other", "updates": [{"id": loose, "light": {"enabled": True}}]})
    assert stale.status_code == 409
    missing = web.post("/api/v2/scene-interactions/placed-lights", json={"updates": []})
    assert missing.status_code == 400


def test_limits_saved_with_environment_and_sent_to_ue(bound, web):
    current = web.get("/api/v2/scene-interactions/environment").get_json()
    assert current["placed_light_limits"] == {"max_lights": 64, "max_shadowed": 16}
    saved = web.put("/api/v2/scene-interactions/environment", json={
        "expected_revision": current["revision"], "expected_project_id": "p_test",
        "environment": {"placed_light_limits": {"max_lights": 128, "max_shadowed": 8}}})
    assert saved.status_code == 200, saved.get_json()
    assert saved.get_json()["placed_light_limits"] == {"max_lights": 128, "max_shadowed": 8}
    project = bound.read_project("p_test")
    assert environment_projection(project)["placed_light_limits"] == {"max_lights": 128, "max_shadowed": 8}
    assert environment_projection(project)["lighting"]["preset"] == "level_default"
    for limits in ({"max_lights": 129, "max_shadowed": 8}, {"max_lights": 64, "max_shadowed": 17},
                   {"max_lights": 64}, {"max_lights": 64.0, "max_shadowed": 8},
                   {"max_lights": 64, "max_shadowed": 8, "extra": 1}):
        invalid = web.put("/api/v2/scene-interactions/environment", json={
            "expected_revision": 1, "environment": {"placed_light_limits": limits}})
        assert invalid.status_code == 422, limits


def test_lights_stay_out_of_device_lists_business_views_and_exports(client, bound):
    iid = create(client, zone_id="meeting")[0].json["instance_id"]
    assert iid not in [item["id"] for item in client.get("/api/v2/instances", headers=HEADERS).json]
    assert TYPE_RID not in [item["rid"] for item in client.get("/api/v2/ontology/types", headers=HEADERS).json]
    bound.transact_project("p_test", lambda p: p["instances"].update(
        {"dev-1": {"id": "dev-1", "object_type_rid": "PE16A", "zone_id": "meeting", "raw_state": {}}}))
    project = bound.read_project("p_test")
    from web_interaction.validators import business_view_members
    members = business_view_members(project, {"rule_groups": [{"zone_ids": ["meeting"]}]})
    assert "dev-1" in members and iid not in members
    from dataset_package.service import _resource_references
    paths = [ref.get("path", "") for ref in _resource_references(project)]
    assert not any(iid in path for path in paths)
    listed = next(item for item in bound.list_projects() if item["id"] == "p_test")
    assert listed["instance_count"] == 1  # the device, not the light
    expected_types = sum(1 for rid in project["object_types"] if rid != TYPE_RID)
    assert listed["type_count"] == expected_types  # excludes ontotwin.placed_light
    # OPT-14: zone summary also excludes placed lights (even when a room has only lights).
    bound.transact_project("p_test", lambda p: p["zones"].update(
        {"office": {"zone_id": "office", "name": "办公室", "parent_zone_id": "f2", "level": "room"}}))
    resp, _ = create(client, "spot", zone_id="office")
    assert resp.status_code == 201
    zones_summary = client.get("/api/v2/zones", headers=HEADERS).get_json()
    by_id = {z["id"]: z for z in zones_summary["zones"]}
    assert by_id["meeting"]["instance_count"] == 1
    assert by_id["office"]["instance_count"] == 0
    assert zones_summary["total_instances"] == 1


def test_dataset_export_import_keeps_lights_without_warnings(bound, tmp_path):
    from uuid import uuid4 as new_id
    from dataset_package.service import DatasetPackageService
    from project_store import ProjectStore
    from scene_presentation.placed_lights import create_light

    def seed(project):
        create_light(project, {}, new_id(), "spot", {"x": 1, "y": 2, "z": 300}, {"x": 0, "y": -90, "z": 0}, "meeting")
        project["instances"][next(iter(k for k in project["instances"] if k.startswith("light-")))][
            "render_config"]["light"]["cast_shadows"] = True
        project.setdefault("scene_interactions", {})["environment"] = {
            "revision": 1, "placed_light_limits": {"max_lights": 100, "max_shadowed": 8}}

    bound.transact_project("p_test", seed)
    from tests.test_dataset_package import graph_dataset
    bound.set_dataset({"graph_data": graph_dataset("p_test", "测试厂")["graph_data"]})
    from dataset_package.service import DatasetPackageError
    try:
        package, _, manifest = DatasetPackageService(bound, asset_root=str(tmp_path / "assets")).export_package(
            "p_test", data_only=True)
    except DatasetPackageError as exc:
        raise AssertionError(exc.details)
    assert not [ref for ref in manifest["resource_references"] if "light-" in ref.get("path", "")]
    target = ProjectStore(str(tmp_path / "target"), str(tmp_path / "target-active.json"))
    target.create_project("Other", project_id="other")
    importer = DatasetPackageService(target, dataset_names=lambda: ["Other"], asset_root=str(tmp_path / "t-assets"))
    report = importer.preflight(package)
    assert report["can_import"], report["blockers"]
    result = importer.import_package(package, "测试厂（副本）")
    imported = target.read_project(result["project_id"])
    lights = [rec for rec in imported["instances"].values() if rec.get("object_type_rid") == TYPE_RID]
    assert len(lights) == 1
    assert lights[0]["render_config"]["light"]["light_type"] == "spot"
    assert lights[0]["render_config"]["light"]["cast_shadows"] is True
    assert lights[0]["zone_id"] == "meeting"
    assert imported["object_types"][TYPE_RID]["injected_interfaces"] == ["I3D_Spatial"]
    assert imported["scene_interactions"]["environment"]["placed_light_limits"] == {"max_lights": 100, "max_shadowed": 8}


def test_web_delete_moves_only_placed_lights_to_trash(client, bound, web):
    first = create(client, "point", zone_id="meeting")[0].json["instance_id"]
    second = create(client, "spot", zone_id="meeting")[0].json["instance_id"]
    bound.transact_project("p_test", lambda p: p["instances"].update(
        {"dev-1": {"id": "dev-1", "object_type_rid": "PE16A", "zone_id": "meeting", "raw_state": {}}}))

    # Wrong project id is rejected with 409.
    mismatch = web.post("/api/v2/scene-interactions/placed-lights/delete", json={
        "expected_project_id": "p_other", "ids": [first]})
    assert mismatch.status_code == 409

    # Business devices cannot be deleted through the placed-light endpoint.
    device_try = web.post("/api/v2/scene-interactions/placed-lights/delete", json={
        "expected_project_id": "p_test", "ids": ["dev-1"]})
    assert device_try.status_code == 404
    assert "dev-1" in bound.read_project("p_test")["instances"]

    # Deleting a placed light moves it to trash and updates the overview immediately.
    deleted = web.post("/api/v2/scene-interactions/placed-lights/delete", json={
        "expected_project_id": "p_test", "ids": [first]})
    assert deleted.status_code == 200, deleted.json
    assert deleted.json["deleted"] == [first]
    assert [item["id"] for item in deleted.json["lights"]] == [second]
    assert deleted.json["usage"]["lights"] == 1
    assert first not in bound.read_project("p_test")["instances"]
    trash_entries = [e for e in bound.list_trash() if e.get("instance_id") == first]
    assert len(trash_entries) == 1

    # Deleting it a second time returns 404.
    again = web.post("/api/v2/scene-interactions/placed-lights/delete", json={
        "expected_project_id": "p_test", "ids": [first]})
    assert again.status_code == 404

    # Can be restored from trash back into the active light list.
    bound.restore_trash(trash_entries[0]["id"])
    restored_ov = web.get("/api/v2/scene-interactions/placed-lights").json
    assert sorted(item["id"] for item in restored_ov["lights"]) == sorted([first, second])
