"""4.7 NEW-15 lighting and NEW-17 weather: storage, validation, projection, multi-UE summary."""

import math
import os
import sys
import tempfile
import unittest

from flask import Flask


BACKEND_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
if BACKEND_DIR not in sys.path:
    sys.path.insert(0, BACKEND_DIR)
os.environ["ONTOTWIN_STORE"] = "json"

from project_store import ProjectMismatch, ProjectStore
from scene_interaction import service as scene_service
from scene_interaction.api import register_scene_interaction_routes
from scene_interaction.catalog import ResourceCatalog
from scene_interaction.service import RuntimeStatusRegistry, SceneInteractionService
from scene_presentation import register_scene_presentation_routes
from scene_presentation.service import EnvironmentConflictError, EnvironmentService
from scene_presentation.validators import EnvironmentValidationError, validate_environment_update


UE_HEADERS = {
    "X-OntoTwin-UE-Project-Id": "ue-project-a",
    "X-OntoTwin-UE-Project-Name": "UE Project A",
    "X-OntoTwin-UE-Context": "packaged",
}


PRESETS = ("level_default", "day", "dusk", "night", "showcase")
NEUTRAL = {"exposure_bias": 0.0, "color_shift": 0.0, "shadows": True}


def lighting(preset="night", **overrides):
    """Saved lighting: every preset has its own adjustment; ``night`` is tuned."""
    adjustments = {key: dict(NEUTRAL) for key in PRESETS}
    adjustments["night"] = {"exposure_bias": 0.5, "color_shift": -0.25, "shadows": False}
    adjustments["night"].update(overrides)
    return {"preset": preset, "adjustments": adjustments}


def projected(value):
    """What UE receives: the active preset's adjustment flattened, plus the map."""
    return {"preset": value["preset"], **value["adjustments"][value["preset"]],
            "adjustments": value["adjustments"]}


NIGHT = "environment.lighting.adjustments.night"
# NEW-16 default placed-light limits, carried in every environment view.
LIMITS = {"max_lights": 64, "max_shadowed": 16}
CLEAR = {"type": "clear", "intensity": "medium"}


def heartbeat(environment=None):
    payload = {
        "applied_revision": 0,
        "pending_revision": None,
        "catalog_version": "",
        "runtime_state": "available",
        "degraded_features": [],
        "error": None,
    }
    if environment is not None:
        payload["environment"] = environment
    return payload


class ScenePresentationTestCase(unittest.TestCase):
    def setUp(self):
        import ue_project_binding as binding
        import trash_store

        binding._ue_index.clear()
        self.temp = tempfile.TemporaryDirectory()
        previous_trash = trash_store._default_store
        trash_store._default_store = trash_store.TrashStore(os.path.join(self.temp.name, "trash"))
        self.addCleanup(setattr, trash_store, "_default_store", previous_trash)
        self.store = ProjectStore(
            os.path.join(self.temp.name, "projects"),
            os.path.join(self.temp.name, "active.json"),
        )
        self.project_id = f"presentation_{id(self)}"
        self.store.create_project(
            "Presentation",
            project_id=self.project_id,
            dataset={
                "id": self.project_id,
                "name": "Presentation",
                "bound_ue_project_id": "ue-project-a",
                "bound_ue_project_name": "UE Project A",
            },
        )
        binding.rebuild_index(self.store)
        self.registry = RuntimeStatusRegistry()
        self.service = EnvironmentService(self.store, self.registry.list_recent)

    def tearDown(self):
        self.temp.cleanup()

    def http_client(self):
        # Route the module-level heartbeat registry to this test's registry.
        original = scene_service._RUNTIME_STATUS
        scene_service._RUNTIME_STATUS = self.registry
        self.addCleanup(setattr, scene_service, "_RUNTIME_STATUS", original)
        app = Flask(__name__)
        register_scene_interaction_routes(app, self.store)
        register_scene_presentation_routes(app, self.store, self.registry.list_recent)
        return app.test_client()

    # ---- storage -------------------------------------------------------

    def test_existing_dataset_reads_level_default_without_writing(self):
        result = self.service.get_environment()
        self.assertEqual(0, result["revision"])
        self.assertEqual(
            {"preset": "level_default", "adjustments": {key: NEUTRAL for key in PRESETS}},
            result["lighting"],
        )
        self.assertEqual(0, result["runtime"]["online_count"])
        self.assertNotIn("environment", self.store.get_active_copy()["scene_interactions"])

    def test_save_bumps_only_environment_revision(self):
        before = self.store.get_active_copy()["scene_interactions"]["revision"]
        saved = self.service.save_environment({"lighting": lighting()}, 0, self.project_id)
        self.assertEqual(1, saved["revision"])
        self.assertEqual(lighting(), saved["lighting"])
        scene = self.store.get_active_copy()["scene_interactions"]
        self.assertEqual(before, scene["revision"], "scene_interactions.revision must not move")
        self.assertEqual({"revision": 1, "lighting": lighting()}, scene["environment"])

    def test_roaming_and_environment_saves_do_not_conflict(self):
        scene_interactions = SceneInteractionService(self.store, ResourceCatalog(), self.registry)
        scene_revision = self.store.get_active_copy()["scene_interactions"]["revision"]
        self.service.save_environment({"lighting": lighting()}, 0)
        # The roaming page still holds the scene revision it loaded earlier.
        scene_interactions.save_narration_defaults({}, scene_revision)
        self.service.save_environment({"lighting": lighting(preset="day")}, 1)
        self.assertEqual("day", self.service.get_environment()["lighting"]["preset"])

    def test_stale_environment_revision_is_rejected_atomically(self):
        self.service.save_environment({"lighting": lighting()}, 0)
        with self.assertRaises(EnvironmentConflictError):
            self.service.save_environment({"lighting": lighting(preset="dusk")}, 0)
        self.assertEqual("night", self.service.get_environment()["lighting"]["preset"])

    def test_each_preset_keeps_its_own_adjustment(self):
        value = lighting()
        value["adjustments"]["day"] = {"exposure_bias": -0.9, "color_shift": 0.3, "shadows": True}
        self.service.save_environment({"lighting": value}, 0)
        self.service.save_environment({"lighting": {**value, "preset": "day"}}, 1)
        saved = self.service.get_environment()["lighting"]
        self.assertEqual("day", saved["preset"])
        self.assertEqual(value["adjustments"]["night"], saved["adjustments"]["night"])
        self.assertEqual(-0.9, saved["adjustments"]["day"]["exposure_bias"])
        projection = projected(saved)
        self.assertEqual(-0.9, projection["exposure_bias"])
        self.assertEqual(0.3, projection["color_shift"])

    def test_old_single_adjustment_reads_as_that_presets_adjustment(self):
        project = self.store.get_active_copy()
        def seed(working):
            working["scene_interactions"]["environment"] = {"revision": 3, "lighting": {
                "preset": "day", "exposure_bias": -0.9, "color_shift": 0.0, "shadows": True}}
        self.store.transact_expected_active(project["id"], seed)
        read = self.service.get_environment()
        self.assertEqual(3, read["revision"])
        self.assertEqual("day", read["lighting"]["preset"])
        self.assertEqual({"exposure_bias": -0.9, "color_shift": 0.0, "shadows": True},
                         read["lighting"]["adjustments"]["day"])
        self.assertEqual(NEUTRAL, read["lighting"]["adjustments"]["night"])
        # The next save writes the new shape only.
        self.service.save_environment({"lighting": read["lighting"]}, 3)
        stored = self.store.get_active_copy()["scene_interactions"]["environment"]["lighting"]
        self.assertEqual({"preset", "adjustments"}, set(stored))

    def test_expected_project_guard(self):
        with self.assertRaises(ProjectMismatch):
            self.service.save_environment({"lighting": lighting()}, 0, "another-project")

    # ---- validation ----------------------------------------------------

    def assert_invalid(self, environment, path):
        with self.assertRaises(EnvironmentValidationError) as caught:
            validate_environment_update(environment)
        self.assertIn(path, [item["path"] for item in caught.exception.errors])

    def test_validation_rejects_bad_values(self):
        self.assert_invalid({"lighting": lighting(preset="overcast")}, "environment.lighting.preset")
        self.assert_invalid({"lighting": lighting(exposure_bias=2.5)}, f"{NIGHT}.exposure_bias")
        self.assert_invalid({"lighting": lighting(exposure_bias=math.nan)}, f"{NIGHT}.exposure_bias")
        self.assert_invalid({"lighting": lighting(exposure_bias=math.inf)}, f"{NIGHT}.exposure_bias")
        self.assert_invalid({"lighting": lighting(exposure_bias=True)}, f"{NIGHT}.exposure_bias")
        self.assert_invalid({"lighting": lighting(color_shift=-1.01)}, f"{NIGHT}.color_shift")
        self.assert_invalid({"lighting": lighting(color_shift="0.2")}, f"{NIGHT}.color_shift")
        self.assert_invalid({"lighting": lighting(shadows=1)}, f"{NIGHT}.shadows")
        self.assert_invalid({"lighting": {**lighting(), "sun_pitch": 10}}, "environment.lighting.sun_pitch")
        partial = lighting()
        del partial["adjustments"]["night"]["shadows"]
        self.assert_invalid({"lighting": partial}, f"{NIGHT}.shadows")
        missing = lighting()
        del missing["adjustments"]["dusk"]
        self.assert_invalid({"lighting": missing}, "environment.lighting.adjustments.dusk")
        extra = lighting()
        extra["adjustments"]["overcast"] = dict(NEUTRAL)
        self.assert_invalid({"lighting": extra}, "environment.lighting.adjustments.overcast")
        self.assert_invalid({"lighting": {"preset": "night", "exposure_bias": 0.5,
                                          "color_shift": 0, "shadows": True}},
                            "environment.lighting.adjustments")
        self.assert_invalid({"lighting": lighting(), "weather": {}}, "environment.weather.type")
        self.assert_invalid({"lighting": lighting(), "placed_lights": {}}, "environment.placed_lights")
        self.assert_invalid({}, "environment")

    def test_range_edges_are_accepted_and_rounded(self):
        normalized = validate_environment_update({"lighting": lighting(exposure_bias=-2, color_shift=0.123456)})
        self.assertEqual(-2.0, normalized["lighting"]["adjustments"]["night"]["exposure_bias"])
        self.assertEqual(0.12, normalized["lighting"]["adjustments"]["night"]["color_shift"])

    # ---- projection ----------------------------------------------------

    def test_runtime_projection_carries_environment_outside_runtime_token(self):
        scene_interactions = SceneInteractionService(self.store, ResourceCatalog(), self.registry)
        before = scene_interactions.runtime_projection({"mode": "matched"}, self.project_id)
        self.assertEqual({"revision": 0, "lighting": projected(self.service.get_environment()["lighting"]),
                          "placed_light_limits": LIMITS, "weather": CLEAR},
                         before["environment"])
        self.service.save_environment({"lighting": lighting()}, 0)
        after = scene_interactions.runtime_projection({"mode": "matched"}, self.project_id)
        self.assertEqual({"revision": 1, "lighting": projected(lighting()), "placed_light_limits": LIMITS,
                          "weather": CLEAR}, after["environment"])
        self.assertEqual(before["runtime_token"], after["runtime_token"])
        self.assertEqual(before["revision"], after["revision"])

    # ---- per-UE heartbeat registry -------------------------------------

    def test_two_ue_runs_are_summarized_separately(self):
        client = self.http_client()
        first = client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
            "lighting_preset": "level_default", "web_preset": "level_default",
            "temporary": False, "baked_lighting": False, "environment_revision": 0,
        }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": "run-a"})
        self.assertEqual(200, first.status_code, first.get_json())
        second = client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
            "lighting_preset": "night", "web_preset": "level_default",
            "temporary": True, "baked_lighting": True, "environment_revision": 0,
            "missing_targets": ["fog"], "future_field": "ignored",
        }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": "run-b"})
        self.assertEqual(200, second.status_code, second.get_json())
        for _ in range(3):  # repeated heartbeats must not reorder or flicker
            client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
                "lighting_preset": "level_default", "temporary": False,
            }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": "run-a"})
            summary = client.get("/api/v2/scene-interactions/environment").get_json()["runtime"]
            self.assertEqual(2, summary["online_count"])
            self.assertEqual(1, summary["temporary_count"])
            self.assertTrue(summary["baked_lighting"])
            self.assertEqual(["run-a", "run-b"], [item["run_id"] for item in summary["clients"]])
            self.assertEqual("night", summary["clients"][1]["lighting_preset"])
            self.assertEqual(["fog"], summary["clients"][1]["missing_targets"])

    def test_old_ue_without_run_id_shares_one_slot(self):
        client = self.http_client()
        for _ in range(2):
            response = client.post("/api/v2/scene-interactions/runtime", json=heartbeat(),
                                   headers=UE_HEADERS)
            self.assertEqual(200, response.status_code)
        summary = client.get("/api/v2/scene-interactions/environment").get_json()["runtime"]
        self.assertEqual(1, summary["online_count"])
        self.assertFalse(summary["clients"][0]["reports_environment"])
        self.assertEqual("", summary["clients"][0]["run_id"])

    def test_silent_run_leaves_summary_after_ten_seconds(self):
        clock = [1000.0]
        original = scene_service.time.time
        scene_service.time.time = lambda: clock[0]
        self.addCleanup(setattr, scene_service.time, "time", original)
        self.registry.report(self.project_id, heartbeat(), {"id": "ue-project-a"}, "run-a")
        clock[0] += 5
        self.registry.report(self.project_id, heartbeat(), {"id": "ue-project-a"}, "run-b")
        self.assertEqual(2, len(self.registry.list_recent(self.project_id)))
        clock[0] += 6  # run-a silent for 11 s, run-b for 6 s
        self.assertEqual(["run-b"], [item["run_id"] for item in self.registry.list_recent(self.project_id)])
        # The legacy single view still reports the latest run.
        self.assertEqual("run-b", self.registry.get(self.project_id)["run_id"])

    def test_invalid_run_id_falls_back_to_unknown_slot(self):
        status = self.registry.report(self.project_id, heartbeat(), {}, "../../etc")
        self.assertEqual("", status["run_id"])

    def test_heartbeat_rejects_malformed_environment(self):
        client = self.http_client()
        response = client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
            "lighting_preset": "sunset", "temporary": "yes",
        }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": "run-a"})
        self.assertEqual(422, response.status_code)
        paths = [item["path"] for item in response.get_json()["fields"]]
        self.assertIn("environment.lighting_preset", paths)
        self.assertIn("environment.temporary", paths)

    # ---- NEW-17 weather -----------------------------------------------

    def test_existing_dataset_reads_clear_weather_without_writing(self):
        result = self.service.get_environment()
        self.assertEqual(CLEAR, result["weather"])
        self.assertEqual(["clear", "overcast", "fog", "rain", "snow"],
                         [item["id"] for item in result["options"]["weather_types"]])
        self.assertEqual(["light", "medium", "heavy"],
                         [item["id"] for item in result["options"]["weather_intensities"]])
        self.assertEqual({"state": "unknown", "reporting_count": 0, "available_count": 0},
                         result["runtime"]["weather"])
        self.assertNotIn("environment", self.store.get_active_copy()["scene_interactions"])

    def test_weather_and_lighting_save_separately(self):
        self.service.save_environment({"lighting": lighting()}, 0)
        saved = self.service.save_environment({"weather": {"type": "rain", "intensity": "heavy"}}, 1)
        self.assertEqual(2, saved["revision"])
        self.assertEqual(lighting(), saved["lighting"], "a weather-only save keeps the lighting")
        self.assertEqual({"type": "rain", "intensity": "heavy"}, saved["weather"])
        both = self.service.save_environment(
            {"lighting": lighting(preset="day"), "weather": {"type": "snow", "intensity": "light"}}, 2)
        self.assertEqual("day", both["lighting"]["preset"])
        self.assertEqual({"type": "snow", "intensity": "light"}, both["weather"])
        stored = self.store.get_active_copy()["scene_interactions"]["environment"]
        self.assertEqual({"revision": 3, "lighting": lighting(preset="day"),
                          "weather": {"type": "snow", "intensity": "light"}}, stored)

    def test_weather_validation(self):
        self.assert_invalid({"weather": {"type": "storm", "intensity": "heavy"}}, "environment.weather.type")
        self.assert_invalid({"weather": {"type": "rain", "intensity": "extreme"}}, "environment.weather.intensity")
        self.assert_invalid({"weather": {"type": "rain", "intensity": 3}}, "environment.weather.intensity")
        self.assert_invalid({"weather": {"type": True, "intensity": "light"}}, "environment.weather.type")
        self.assert_invalid({"weather": {"type": "rain"}}, "environment.weather.intensity")
        self.assert_invalid({"weather": {"type": "rain", "intensity": "light", "wind": 1}},
                            "environment.weather.wind")
        self.assert_invalid({"weather": "rain"}, "environment.weather")
        # Errors from both sections come back together.
        with self.assertRaises(EnvironmentValidationError) as caught:
            validate_environment_update({"lighting": lighting(exposure_bias=9),
                                         "weather": {"type": "storm", "intensity": "light"}})
        paths = [item["path"] for item in caught.exception.errors]
        self.assertIn(f"{NIGHT}.exposure_bias", paths)
        self.assertIn("environment.weather.type", paths)

    def test_unknown_stored_weather_reads_as_clear(self):
        def corrupt(working):
            working.setdefault("scene_interactions", {})["environment"] = {
                "revision": 4, "weather": {"type": "hail", "intensity": "huge"}}
        self.store.transact_expected_active(self.project_id, corrupt)
        result = self.service.get_environment()
        self.assertEqual(4, result["revision"])
        self.assertEqual(CLEAR, result["weather"])

    def test_weather_change_does_not_move_runtime_token(self):
        scene_interactions = SceneInteractionService(self.store, ResourceCatalog(), self.registry)
        before = scene_interactions.runtime_projection({"mode": "matched"}, self.project_id)
        self.service.save_environment({"weather": {"type": "fog", "intensity": "medium"}}, 0)
        after = scene_interactions.runtime_projection({"mode": "matched"}, self.project_id)
        self.assertEqual({"type": "fog", "intensity": "medium"}, after["environment"]["weather"])
        self.assertEqual(before["environment"]["lighting"], after["environment"]["lighting"])
        self.assertEqual(before["runtime_token"], after["runtime_token"])

    def test_weather_availability_summary(self):
        client = self.http_client()

        def beat(run_id, **environment):
            response = client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
                "lighting_preset": "level_default", "temporary": False, **environment,
            }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": run_id})
            self.assertEqual(200, response.status_code, response.get_json())
            return client.get("/api/v2/scene-interactions/environment").get_json()["runtime"]

        # A NEW-15 plugin says nothing about weather: unknown, never gray.
        summary = beat("run-a")
        self.assertEqual("unknown", summary["weather"]["state"])
        self.assertIsNone(summary["clients"][0]["weather_available"])
        # This project has no weather plugin: gray.
        summary = beat("run-a", weather_available=False, weather_type="clear", weather_intensity="medium")
        self.assertEqual({"state": "none", "reporting_count": 1, "available_count": 0}, summary["weather"])
        # A second UE with the plugin, temporarily switched to heavy snow.
        summary = beat("run-b", weather_available=True, weather_type="snow", weather_intensity="heavy",
                       weather_temporary=True)
        self.assertEqual({"state": "some", "reporting_count": 2, "available_count": 1}, summary["weather"])
        self.assertEqual(1, summary["temporary_count"])
        second = summary["clients"][1]
        self.assertEqual(("snow", "heavy", True), (second["weather_type"], second["weather_intensity"],
                                                   second["weather_temporary"]))
        summary = beat("run-a", weather_available=True, weather_type="clear", weather_intensity="medium")
        self.assertEqual("all", summary["weather"]["state"])

    def test_heartbeat_rejects_malformed_weather(self):
        client = self.http_client()
        response = client.post("/api/v2/scene-interactions/runtime", json=heartbeat({
            "weather_available": "yes", "weather_type": "storm", "weather_intensity": 2,
            "weather_temporary": 1,
        }), headers={**UE_HEADERS, "X-OntoTwin-UE-Run-Id": "run-a"})
        self.assertEqual(422, response.status_code)
        paths = {item["path"] for item in response.get_json()["fields"]}
        self.assertEqual({"environment.weather_available", "environment.weather_type",
                          "environment.weather_intensity", "environment.weather_temporary"}, paths)

    # ---- HTTP ----------------------------------------------------------

    def test_http_save_conflict_and_validation(self):
        client = self.http_client()
        saved = client.put("/api/v2/scene-interactions/environment", json={
            "expected_revision": 0, "expected_project_id": self.project_id,
            "environment": {"lighting": lighting()},
        })
        self.assertEqual(200, saved.status_code, saved.get_json())
        self.assertEqual(1, saved.get_json()["revision"])
        stale = client.put("/api/v2/scene-interactions/environment", json={
            "expected_revision": 0, "environment": {"lighting": lighting(preset="day")},
        })
        self.assertEqual(409, stale.status_code)
        self.assertEqual("environment_revision_conflict", stale.get_json()["error"])
        invalid = client.put("/api/v2/scene-interactions/environment", json={
            "expected_revision": 1, "environment": {"lighting": lighting(exposure_bias=9)},
        })
        self.assertEqual(422, invalid.status_code)
        self.assertEqual("environment_validation_failed", invalid.get_json()["error"])
        missing_revision = client.put("/api/v2/scene-interactions/environment", json={
            "environment": {"lighting": lighting()},
        })
        self.assertEqual(422, missing_revision.status_code)
        runtime = client.get("/api/v2/scene-interactions/runtime", headers=UE_HEADERS)
        self.assertEqual(200, runtime.status_code)
        self.assertEqual({"revision": 1, "lighting": projected(lighting()), "placed_light_limits": LIMITS,
                          "weather": CLEAR},
                         runtime.get_json()["environment"])


def test_app_registers_environment_routes():
    import app as app_module

    rules = {(rule.rule, method) for rule in app_module.app.url_map.iter_rules() for method in rule.methods}
    assert ("/api/v2/scene-interactions/environment", "GET") in rules
    assert ("/api/v2/scene-interactions/environment", "PUT") in rules


if __name__ == "__main__":
    unittest.main()
