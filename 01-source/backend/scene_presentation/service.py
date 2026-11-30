"""Scene presentation service: environment lighting (4.7 NEW-15) and weather (NEW-17).

``scene_interactions.environment`` carries its own ``revision``. Saving checks
only that revision and never reads or bumps ``scene_interactions.revision``, so
editing a roaming route and adjusting the lighting never conflict.
"""

import copy

from .placed_lights import MAX_LIGHTS_RANGE, MAX_SHADOWED_RANGE
from .validators import (
    COLOR_SHIFT_RANGE,
    EXPOSURE_BIAS_RANGE,
    LIGHTING_PRESETS,
    WEATHER_INTENSITIES,
    WEATHER_TYPES,
    EnvironmentValidationError,
    environment_with_defaults,
    validate_environment_update,
)


class EnvironmentNotFoundError(LookupError):
    pass


class EnvironmentConflictError(RuntimeError):
    pass


def environment_projection(project):
    """The block UE receives in ``/api/v2/scene-interactions/runtime``."""
    scene = (project or {}).get("scene_interactions")
    raw = scene.get("environment") if isinstance(scene, dict) else None
    environment = environment_with_defaults(raw)
    lighting = environment["lighting"]
    # UE applies the active preset's adjustment directly (flat fields) and uses
    # ``adjustments`` only when its Tab panel temporarily switches preset.
    environment["lighting"] = {
        "preset": lighting["preset"],
        **lighting["adjustments"][lighting["preset"]],
        "adjustments": lighting["adjustments"],
    }
    return environment


def summarize_runtime_clients(statuses):
    """Aggregate per-UE heartbeats (already filtered to recently seen runs)."""
    clients = []
    for status in statuses or []:
        environment = status.get("environment")
        clients.append({
            "run_id": status.get("run_id") or "",
            "ue_project_name": status.get("ue_project_name") or "",
            "last_seen_at": status.get("last_seen_at"),
            "reports_environment": isinstance(environment, dict),
            "lighting_preset": (environment or {}).get("lighting_preset"),
            "web_preset": (environment or {}).get("web_preset"),
            "temporary": bool((environment or {}).get("temporary")),
            "baked_lighting": bool((environment or {}).get("baked_lighting")),
            "environment_revision": (environment or {}).get("environment_revision"),
            "missing_targets": list((environment or {}).get("missing_targets") or []),
            # NEW-17. None = this UE's plugin predates weather and did not say.
            "weather_available": (environment or {}).get("weather_available"),
            "weather_type": (environment or {}).get("weather_type"),
            "weather_intensity": (environment or {}).get("weather_intensity"),
            "weather_temporary": bool((environment or {}).get("weather_temporary")),
        })
    clients.sort(key=lambda item: item["run_id"])
    reporting = [item for item in clients if item["weather_available"] is not None]
    return {
        "online_count": len(clients),
        "temporary_count": sum(1 for item in clients if item["temporary"] or item["weather_temporary"]),
        "baked_lighting": any(item["baked_lighting"] for item in clients),
        "weather": weather_availability(reporting),
        "clients": clients,
    }


def weather_availability(reporting):
    """``unknown`` (no UE says), ``none`` (gray), ``some`` or ``all`` (PRD 4.3)."""
    available = sum(1 for item in reporting if item["weather_available"])
    if not reporting:
        state = "unknown"
    elif not available:
        state = "none"
    elif available < len(reporting):
        state = "some"
    else:
        state = "all"
    return {"state": state, "reporting_count": len(reporting), "available_count": available}


class EnvironmentService:
    def __init__(self, store, list_runtime_statuses):
        self.store = store
        self.list_runtime_statuses = list_runtime_statuses

    def _active_project(self):
        project = self.store.get_active_copy()
        if not project:
            raise EnvironmentNotFoundError("当前没有打开的数据集")
        return project

    def get_environment(self):
        project = self._active_project()
        scene = project.get("scene_interactions")
        environment = environment_with_defaults(
            scene.get("environment") if isinstance(scene, dict) else None)
        return {
            "project_id": project.get("id"),
            "revision": environment["revision"],
            "lighting": environment["lighting"],
            "placed_light_limits": environment["placed_light_limits"],
            "weather": environment["weather"],
            "options": {
                "max_lights": list(MAX_LIGHTS_RANGE),
                "max_shadowed": list(MAX_SHADOWED_RANGE),
                "presets": [{"id": key, "label": label} for key, label in LIGHTING_PRESETS],
                "weather_types": [{"id": key, "label": label} for key, label in WEATHER_TYPES],
                "weather_intensities": [{"id": key, "label": label} for key, label in WEATHER_INTENSITIES],
                "exposure_bias": list(EXPOSURE_BIAS_RANGE),
                "color_shift": list(COLOR_SHIFT_RANGE),
            },
            "runtime": summarize_runtime_clients(self.list_runtime_statuses(project.get("id"))),
        }

    def save_environment(self, payload, expected_revision, expected_project_id=None):
        if isinstance(expected_revision, bool) or not isinstance(expected_revision, int):
            raise EnvironmentValidationError([{"path": "expected_revision", "message": "必须是整数"}])
        normalized = validate_environment_update(payload)
        project_id = self._active_project().get("id")
        result = {}

        def update(working):
            if working.get("id") != project_id:
                raise EnvironmentConflictError("保存期间打开的数据集已切换")
            scene = working.get("scene_interactions")
            if not isinstance(scene, dict):
                scene = {}
                working["scene_interactions"] = scene
            environment = scene.get("environment")
            if not isinstance(environment, dict):
                environment = {}
                scene["environment"] = environment
            current = environment_with_defaults(environment)["revision"]
            if current != expected_revision:
                raise EnvironmentConflictError(
                    f"environment revision conflict: expected {expected_revision}, current {current}"
                )
            for key, value in normalized.items():
                environment[key] = copy.deepcopy(value)
            environment["revision"] = current + 1
            result.update(environment_with_defaults(environment))

        self.store.transact_expected_active(expected_project_id, update)
        return {"status": "ok", "project_id": project_id, **result}
