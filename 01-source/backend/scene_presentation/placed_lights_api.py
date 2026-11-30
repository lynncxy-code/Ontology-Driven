"""Routes for placed lights (4.7 NEW-16).

Web (session, current dataset):
  GET  /api/v2/scene-interactions/placed-lights          lights grouped data, usage, limits
  POST /api/v2/scene-interactions/placed-lights          {expected_project_id, updates:[...]}
UE (level identity, same guard as F10 placement):
  POST /api/v2/runtime-editor/placed-lights              create one light
  POST /api/v2/runtime-editor/placed-lights/update       {expected_project_id, updates:[...]}

There is deliberately no web endpoint that creates or deletes a light (D27).
"""

from uuid import UUID

from flask import jsonify, request

from project_store import ProjectMismatch
from tenant_api import ApiError

from .placed_lights import (
    PlacedLightValidationError,
    apply_updates,
    check_restore_limits,
    create_light,
    is_placed_light,
    lights_overview,
    usage,
)


def _error(exc):
    if isinstance(exc, ApiError):
        return jsonify(error=exc.code, message=exc.message, **exc.extra), exc.status
    if isinstance(exc, PlacedLightValidationError):
        return jsonify(error="placed_light_validation_failed", message=str(exc), fields=exc.errors), 422
    if isinstance(exc, ProjectMismatch):
        return jsonify(error="project changed", expected=exc.expected, actual=exc.actual), 409
    raise exc


def check_trash_restore(project_store, trash_id):
    """Error response when a web trash restore would exceed the light limits, else None.

    Checked just before the store restores; the store's own restore is plain SQL,
    so this is a pre-check rather than part of the same transaction.
    """
    base = getattr(project_store, "base", project_store)
    reader = getattr(base, "trash_restore_records", None)
    if reader is None:
        return None
    pid, records = reader(trash_id)
    if not pid or not any(is_placed_light(rec) for rec in records):
        return None
    project = base.read_project(pid)
    if not project:
        return None
    try:
        check_restore_limits(project, records)
    except ApiError as exc:
        return _error(exc)
    return None


def register_placed_light_web_routes(blueprint, project_store):
    @blueprint.get("/api/v2/scene-interactions/placed-lights")
    def list_placed_lights():
        project = project_store.get_active_copy()
        if not project:
            return jsonify(error="active_project_not_found", message="当前没有打开的数据集"), 404
        return jsonify(lights_overview(project))

    @blueprint.post("/api/v2/scene-interactions/placed-lights")
    def update_placed_lights():
        data = request.get_json(silent=True)
        if not isinstance(data, dict):
            return jsonify(error="invalid_payload"), 400
        expected = data.get("expected_project_id")
        if not isinstance(expected, str) or not expected:
            return jsonify(error="expected_project_id_required", message="缺少当前数据集编号"), 400
        result = {}
        try:
            def update(project):
                result["changed"] = apply_updates(project, data.get("updates"))
                result["overview"] = lights_overview(project)

            project_store.transact_expected_active(expected, update)
        except (ApiError, PlacedLightValidationError, ProjectMismatch) as exc:
            return _error(exc)
        return jsonify(status="ok", changed=result["changed"], **result["overview"])


def register_placed_light_ue_routes(app, scene_store, snapshot):
    @app.post("/api/v2/runtime-editor/placed-lights")
    def create_placed_light():
        data = request.get_json(silent=True)
        if not isinstance(data, dict):
            return jsonify(error="invalid_payload"), 400
        try:
            pid, target = scene_store(data)
            try:
                operation_id = UUID(str(data.get("placement_id", "")))
            except ValueError:
                raise ApiError(400, "放置编号无效", "invalid_placement")

            def update(project, deleted):
                iid, created = create_light(project, deleted, operation_id, data.get("light_type"),
                                            data.get("position"), data.get("rotation"), data.get("zone_id"))
                return iid, snapshot(iid, project), created, usage(project.get("instances"))

            iid, snap, created, used = target.transact_project(pid, update, include_trash=True)
        except (ApiError, PlacedLightValidationError, ProjectMismatch) as exc:
            return _error(exc)
        return jsonify(instance_id=iid, snapshot=snap, usage=used), 201 if created else 200

    @app.post("/api/v2/runtime-editor/placed-lights/update")
    def update_placed_light_from_ue():
        data = request.get_json(silent=True)
        if not isinstance(data, dict):
            return jsonify(error="invalid_payload"), 400
        try:
            pid, target = scene_store(data)

            def update(project, deleted):
                changed = apply_updates(project, data.get("updates"))
                return changed, [snapshot(iid, project) for iid in changed], usage(project.get("instances"))

            changed, snaps, used = target.transact_project(pid, update, include_trash=True)
        except (ApiError, PlacedLightValidationError, ProjectMismatch) as exc:
            return _error(exc)
        return jsonify(status="ok", changed=changed, snapshots=snaps, usage=used)
