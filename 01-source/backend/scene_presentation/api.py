from flask import Blueprint, jsonify, request

from project_store import ProjectMismatch

from .service import EnvironmentConflictError, EnvironmentNotFoundError, EnvironmentService
from .validators import EnvironmentValidationError
from .placed_lights_api import register_placed_light_web_routes


def register_scene_presentation_routes(app, project_store, list_runtime_statuses):
    blueprint = Blueprint("scene_presentation_api", __name__)
    service = EnvironmentService(project_store, list_runtime_statuses)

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

    app.register_blueprint(blueprint)
    return service
