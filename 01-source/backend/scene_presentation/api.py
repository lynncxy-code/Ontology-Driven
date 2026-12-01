import os

from flask import Blueprint, g, jsonify, request

from project_store import ProjectMismatch

from .level_switch import LevelSwitchRequestError, LevelSwitchService, PgLevelDirectory
from .service import EnvironmentConflictError, EnvironmentNotFoundError, EnvironmentService
from .validators import EnvironmentValidationError
from .placed_lights_api import register_placed_light_web_routes

LEVEL_STATUSES_PATH = "/api/v2/scene-presentation/level-statuses"
LEVEL_SWITCH_PATH = "/api/v2/scene-presentation/level-switch"
LEVELS_PATH = "/api/v2/scene-presentation/levels"
MAP_PATH_HEADER = "X-OntoTwin-Map-Path"


class NullLevelDirectory:
    """JSON compatibility store: there are no 4.8 scene-level bindings."""

    def scene_bindings(self, ue_key, scene_keys):
        return []

    def project_binding(self, project_id):
        return None

    def program_levels(self, ue_internal_id):
        return []

    def ue_levels(self, ue_key):
        return []

    def fill_level_path(self, ue_key, scene_key, map_path):
        return None

    def permissions(self, project_ids):
        return {pid: "none" for pid in project_ids}

    def transact_project(self, project_id, updater):
        raise ValueError(project_id)

    def transact_projects(self, project_ids, updater):
        raise ValueError(project_ids)


def default_level_directory(project_store):
    if os.environ.get("ONTOTWIN_STORE", "pg").strip().lower() == "pg":
        return PgLevelDirectory(project_store)
    return NullLevelDirectory()


def register_scene_presentation_routes(app, project_store, list_runtime_statuses, level_directory=None):
    blueprint = Blueprint("scene_presentation_api", __name__)
    service = EnvironmentService(project_store, list_runtime_statuses)
    levels = LevelSwitchService(project_store, level_directory or default_level_directory(project_store))

    def execute(action):
        try:
            return jsonify(action()), 200
        except ProjectMismatch as exc:
            return jsonify({"error": "project changed", "expected": exc.expected, "actual": exc.actual}), 409
        except EnvironmentValidationError as exc:
            return jsonify({"error": "environment_validation_failed", "fields": exc.errors}), 422
        except EnvironmentConflictError as exc:
            return jsonify({
                "error": "environment_revision_conflict",
                "message": "环境设置已被别人修改，请刷新后再保存",
                "detail": str(exc),
            }), 409
        except EnvironmentNotFoundError as exc:
            return jsonify({"error": "active_project_not_found", "message": str(exc)}), 404

    register_placed_light_web_routes(blueprint, project_store)

    @blueprint.get("/api/v2/scene-interactions/environment")
    def get_environment():
        return execute(service.get_environment)

    @blueprint.put("/api/v2/scene-interactions/environment")
    def save_environment():
        data = request.get_json(silent=True) or {}
        return execute(lambda: service.save_environment(
            data.get("environment"),
            data.get("expected_revision"),
            data.get("expected_project_id"),
        ))

    def level_execute(action):
        try:
            return jsonify(action()), 200
        except LevelSwitchRequestError as exc:
            return jsonify({"error": exc.code, "message": str(exc)}), exc.status
        except Exception:
            app.logger.exception("[OT-LevelSwitch] request failed")
            return jsonify({"error": "storage_unavailable", "message": "暂时无法读取关卡绑定"}), 503

    def current_project_id():
        explicit = getattr(g, "ontotwin_project_id", "") or request.headers.get("X-OntoTwin-Project-Id")             or request.args.get("project_id") or (request.get_json(silent=True) or {}).get("project_id") or ""
        return str(explicit).strip()

    @blueprint.post(LEVEL_STATUSES_PATH)
    def level_statuses():
        # Read-only: the UE identity headers describe where UE really is now;
        # the body lists the candidate levels. Never records a UE observation.
        data = request.get_json(silent=True) or {}
        return level_execute(lambda: levels.level_statuses(
            request.headers.get("X-OntoTwin-UE-Project-Id"), data.get("scene_ids")))

    @blueprint.post(LEVELS_PATH)
    def level_list():
        # OPT-16: the dropdown list UE shows. Read-only apart from filling in
        # ue_scene.level_path from the real map path UE reports (D44); never
        # records a UE observation.
        data = request.get_json(silent=True) or {}
        return level_execute(lambda: levels.program_levels_for_ue(
            request.headers.get("X-OntoTwin-UE-Project-Id"),
            request.headers.get("X-OntoTwin-UE-Scene-Id") or data.get("scene_id"),
            request.headers.get(MAP_PATH_HEADER) or data.get("map_path")))

    @blueprint.get(LEVEL_SWITCH_PATH)
    def get_level_switch():
        return level_execute(lambda: levels.get_config(current_project_id()))

    @blueprint.put(LEVEL_SWITCH_PATH)
    def save_level_switch():
        data = request.get_json(silent=True) or {}
        return level_execute(lambda: levels.save_rows(current_project_id(), data.get("rows"), data.get("default")))

    app.register_blueprint(blueprint)
    app.extensions["ontotwin_level_switch"] = levels
    return service
