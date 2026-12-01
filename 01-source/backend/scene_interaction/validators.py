import copy
import math

from scene_presentation.validators import EnvironmentValidationError, validate_environment_status


class SceneInteractionValidationError(ValueError):
    def __init__(self, errors):
        if isinstance(errors, str):
            errors = [{"path": "config", "message": errors}]
        self.errors = errors
        super().__init__("; ".join(item.get("message", "invalid") for item in errors))


def default_roaming_config():
    return {
        "enabled": False,
        "auto_enter": False,
        "minimap": {"enabled": False},
    }


def roaming_config_with_defaults(config):
    """Return a read-only compatible shape for configs saved by older clients."""
    result = copy.deepcopy(config) if isinstance(config, dict) else default_roaming_config()
    minimap = result.get("minimap")
    if not isinstance(minimap, dict):
        minimap = {}
    result["minimap"] = {"enabled": minimap.get("enabled") is True}
    return result


def _error(errors, path, message):
    errors.append({"path": path, "message": message})


def _bool(value, path, errors, default=False):
    if value is None:
        return default
    if not isinstance(value, bool):
        _error(errors, path, "必须是布尔值")
        return default
    return value


def _number(value, path, errors, minimum=None, maximum=None, required=True, default=None):
    if value is None:
        if required:
            _error(errors, path, "不能为空")
        return default
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(float(value)):
        _error(errors, path, "必须是有限数值")
        return default
    number = float(value)
    if minimum is not None and number < minimum:
        _error(errors, path, f"不能小于 {minimum}")
    if maximum is not None and number > maximum:
        _error(errors, path, f"不能大于 {maximum}")
    return number


def _resource(catalog, kind, resource_id, path, errors, required=True):
    resource_id = str(resource_id or "").strip()
    if not resource_id:
        if required:
            _error(errors, path, "必须选择资源")
        return None, None
    resource = catalog.get(kind, resource_id)
    if resource is None:
        _error(errors, path, "资源不在当前受控目录中")
    return resource_id, resource


def project_route_provides_spawn(config, project_routes=None):
    if not isinstance(config, dict) or not config.get("enabled"):
        return False
    route = config.get("route")
    if not isinstance(route, dict) or route.get("enabled", True) is False:
        return False
    route_id = str(route.get("route_id") or "").strip()
    project_route = next(
        (item for item in (project_routes or []) if item.get("id") == route_id),
        None,
    )
    return bool(
        project_route
        and project_route.get("review_state") == "ready"
        and project_route.get("enabled", True)
    )


def validate_roaming_config(config, catalog, project_routes=None, *, allow_anchor_spawn=False):
    if not isinstance(config, dict):
        raise SceneInteractionValidationError("人物漫游配置必须是对象")

    if isinstance(config.get("spawn"), dict) and config["spawn"].get("_allow_without_frame"):
        allow_anchor_spawn = True

    errors = []
    result = copy.deepcopy(config)
    result["enabled"] = _bool(config.get("enabled"), "enabled", errors, False)
    result["auto_enter"] = _bool(config.get("auto_enter"), "auto_enter", errors, False)

    minimap = config.get("minimap")
    if minimap is None:
        minimap = {}
    elif not isinstance(minimap, dict):
        _error(errors, "minimap", "必须是对象")
        minimap = {}
    result["minimap"] = {
        "enabled": _bool(minimap.get("enabled"), "minimap.enabled", errors, False),
    }

    character_id, character = _resource(
        catalog, "characters", config.get("character_id"), "character_id", errors,
        required=result["enabled"],
    )
    if character_id:
        result["character_id"] = character_id

    allowed = config.get("allowed_skin_ids", [])
    if not isinstance(allowed, list):
        _error(errors, "allowed_skin_ids", "必须是皮肤 ID 数组")
        allowed = []
    normalized_allowed = []
    for index, value in enumerate(allowed):
        skin_id, skin = _resource(catalog, "skins", value, f"allowed_skin_ids[{index}]", errors)
        if not skin_id or skin_id in normalized_allowed:
            continue
        normalized_allowed.append(skin_id)
        if character and skin:
            if skin.get("character_id") != character_id:
                _error(errors, f"allowed_skin_ids[{index}]", "皮肤不属于当前基础人物")
            if skin.get("skeleton_id") != character.get("skeleton_id"):
                _error(errors, f"allowed_skin_ids[{index}]", "皮肤 Skeleton 与基础人物不一致")
    result["allowed_skin_ids"] = normalized_allowed

    default_skin_id, default_skin = _resource(
        catalog, "skins", config.get("default_skin_id"), "default_skin_id", errors,
        required=result["enabled"],
    )
    if default_skin_id:
        result["default_skin_id"] = default_skin_id
        if default_skin_id not in normalized_allowed:
            _error(errors, "default_skin_id", "默认皮肤必须包含在允许皮肤中")
        if character and default_skin:
            if default_skin.get("character_id") != character_id:
                _error(errors, "default_skin_id", "默认皮肤不属于当前基础人物")
            if default_skin.get("skeleton_id") != character.get("skeleton_id"):
                _error(errors, "default_skin_id", "默认皮肤 Skeleton 与基础人物不一致")

    # A ready, enabled project route owns the runtime spawn position.  Catalog
    # routes are retained for compatibility, but they cannot replace the
    # project-space image spawn because they have no canonical route points.
    route_provides_spawn = project_route_provides_spawn(config, project_routes)

    spawn = config.get("spawn")
    if result["enabled"] and not isinstance(spawn, dict) and not route_provides_spawn:
        _error(errors, "spawn", "未启用有效项目路线时，必须在空间底图上配置人物出生点")
    elif route_provides_spawn and not isinstance(spawn, dict):
        # Route mode accepts an absent or unfinished optional fallback, but an
        # invalid draft must not become persisted configuration.
        result.pop("spawn", None)
    elif isinstance(spawn, dict):
        spawn_errors = [] if route_provides_spawn else errors
        inferred_mode = "image" if spawn.get("frame_id") else ""
        mode = str(spawn.get("mode") or inferred_mode).strip()
        if mode == "ue_anchor":
            anchor_id, _ = _resource(
                catalog, "spawn_anchors", spawn.get("anchor_id"),
                "spawn.anchor_id", spawn_errors, required=result["enabled"],
            )
            result["spawn"] = {
                "mode": "ue_anchor",
                "anchor_id": anchor_id or "",
            }
            if result["enabled"] and not route_provides_spawn and not allow_anchor_spawn:
                _error(
                    spawn_errors,
                    "spawn.mode",
                    "UE 出生锚点仅用于旧项目兼容；未启用有效项目路线时必须配置空间底图出生点",
                )
        elif mode == "image":
            normalized_spawn = copy.deepcopy(spawn)
            normalized_spawn["mode"] = "image"
            normalized_spawn["frame_id"] = str(spawn.get("frame_id") or "").strip()
            if not normalized_spawn["frame_id"]:
                _error(spawn_errors, "spawn.frame_id", "必须引用一个已标定图片 Frame")
            position = spawn.get("canonical_position_mm")
            if not isinstance(position, dict):
                _error(spawn_errors, "spawn.canonical_position_mm", "缺少规范坐标")
            else:
                normalized_spawn["canonical_position_mm"] = {
                    "x": _number(position.get("x"), "spawn.canonical_position_mm.x", spawn_errors),
                    "y": _number(position.get("y"), "spawn.canonical_position_mm.y", spawn_errors),
                }
            source_px = spawn.get("source_px")
            if not isinstance(source_px, dict):
                _error(spawn_errors, "spawn.source_px", "缺少图片像素坐标")
            else:
                normalized_spawn["source_px"] = {
                    "x": _number(source_px.get("x"), "spawn.source_px.x", spawn_errors),
                    "y": _number(source_px.get("y"), "spawn.source_px.y", spawn_errors),
                }
            normalized_spawn["yaw_deg"] = _number(
                spawn.get("yaw_deg"), "spawn.yaw_deg", spawn_errors,
                minimum=-360.0, maximum=360.0, required=False, default=0.0,
            )
            normalized_spawn["z_hint_mm"] = _number(
                spawn.get("z_hint_mm"), "spawn.z_hint_mm", spawn_errors,
                minimum=-1000000.0, maximum=1000000.0, required=False, default=None,
            )
            fingerprint = str(spawn.get("calibration_fingerprint") or "").strip()
            if not fingerprint:
                _error(spawn_errors, "spawn.calibration_fingerprint", "缺少标定指纹")
            normalized_spawn["calibration_fingerprint"] = fingerprint
            result["spawn"] = normalized_spawn
        else:
            _error(spawn_errors, "spawn.mode", "只支持 ue_anchor 或 image")
        if route_provides_spawn and spawn_errors:
            result.pop("spawn", None)

    camera = config.get("camera")
    if result["enabled"] and not isinstance(camera, dict):
        _error(errors, "camera", "启用人物漫游前必须配置视角")
    elif isinstance(camera, dict):
        normalized_camera = copy.deepcopy(camera)
        default_mode = str(camera.get("default_mode") or "god")
        if default_mode not in ("near_follow", "first_person", "god"):
            _error(errors, "camera.default_mode", "只支持 near_follow、first_person 或 god")
            default_mode = "god"
        normalized_camera["default_mode"] = default_mode

        first_person = camera.get("first_person") or {}
        if not isinstance(first_person, dict):
            _error(errors, "camera.first_person", "必须是对象")
            first_person = {}
        normalized_camera["first_person"] = {
            "eye_height_cm": _number(first_person.get("eye_height_cm", 165), "camera.first_person.eye_height_cm", errors, 120, 210, default=165),
            "fov_deg": _number(first_person.get("fov_deg", 85), "camera.first_person.fov_deg", errors, 60, 110, default=85),
            "look_sensitivity": _number(first_person.get("look_sensitivity", 1), "camera.first_person.look_sensitivity", errors, 0.1, 5, default=1),
        }

        near = camera.get("near_follow") or {}
        if not isinstance(near, dict):
            _error(errors, "camera.near_follow", "必须是对象")
            near = {}
        normalized_camera["near_follow"] = {
            "distance_cm": _number(near.get("distance_cm"), "camera.near_follow.distance_cm", errors, 20, 500, default=120),
            "height_cm": _number(near.get("height_cm"), "camera.near_follow.height_cm", errors, -50, 250, default=35),
            "look_sensitivity": _number(near.get("look_sensitivity"), "camera.near_follow.look_sensitivity", errors, 0.1, 5, default=1),
        }

        god = camera.get("god") or {}
        if not isinstance(god, dict):
            _error(errors, "camera.god", "必须是对象")
            god = {}
        camera_id, _ = _resource(catalog, "god_cameras", god.get("camera_id"), "camera.god.camera_id", errors)
        normalized_camera["god"] = {
            "camera_id": camera_id or "",
            "move_speed_cm_s": _number(god.get("move_speed_cm_s"), "camera.god.move_speed_cm_s", errors, 100, 10000, default=1800),
            "look_sensitivity": _number(god.get("look_sensitivity"), "camera.god.look_sensitivity", errors, 0.1, 5, default=1),
        }
        result["camera"] = normalized_camera

    movement = config.get("movement")
    if result["enabled"] and not isinstance(movement, dict):
        _error(errors, "movement", "启用人物漫游前必须配置移动参数")
    elif isinstance(movement, dict):
        walk = _number(movement.get("walk_speed_cm_s"), "movement.walk_speed_cm_s", errors, 50, 800, default=250)
        sprint = _number(movement.get("sprint_speed_cm_s"), "movement.sprint_speed_cm_s", errors, 100, 1500, default=500)
        if walk is not None and sprint is not None and sprint < walk:
            _error(errors, "movement.sprint_speed_cm_s", "奔跑速度不能小于行走速度")
        result["movement"] = {
            "walk_speed_cm_s": walk,
            "sprint_speed_cm_s": sprint,
            "auto_route_speed_cm_s": _number(movement.get("auto_route_speed_cm_s"), "movement.auto_route_speed_cm_s", errors, 20, 800, default=180),
            "jump_height_cm": _number(movement.get("jump_height_cm"), "movement.jump_height_cm", errors, 0, 300, default=80),
        }

    route = config.get("route")
    if result["enabled"] and not isinstance(route, dict):
        _error(errors, "route", "启用人物漫游前必须配置默认路线规则")
    elif isinstance(route, dict):
        route_enabled = _bool(route.get("enabled"), "route.enabled", errors, True)
        route_id = str(route.get("route_id") or "").strip()
        project_route = next(
            (item for item in (project_routes or []) if item.get("id") == route_id),
            None,
        )
        if route_enabled and not route_id:
            _error(errors, "route.route_id", "必须选择资源")
        elif route_id and project_route is not None:
            if project_route.get("review_state") != "ready":
                _error(errors, "route.route_id", "项目路线尚未就绪或需要复核")
            if not project_route.get("enabled", True):
                _error(errors, "route.route_id", "项目路线当前未启用")
        elif route_id and catalog.get("routes", route_id) is None:
            _error(errors, "route.route_id", "路线不在当前项目或受控资源目录中")
        completion = str(route.get("completion_mode") or "stop")
        if completion not in ("stop", "loop"):
            _error(errors, "route.completion_mode", "只支持 stop 或 loop")
            completion = "stop"
        result["route"] = {
            "enabled": route_enabled,
            "route_id": route_id or "",
            "auto_start": _bool(route.get("auto_start"), "route.auto_start", errors, True),
            "completion_mode": completion,
            "takeover_enabled": _bool(route.get("takeover_enabled"), "route.takeover_enabled", errors, True),
        }

    if errors:
        raise SceneInteractionValidationError(errors)
    return result


ALLOWED_RUNTIME_STATES = {
    "disabled", "available", "starting", "auto_route", "manual", "god_view",
    "ui_interaction", "reload_required", "degraded", "blocked", "offline",
}

ALLOWED_REALTIME_CONNECTION_STATES = {
    "disabled", "connecting", "connected", "reconnecting", "disconnected", "error",
}
ALLOWED_REALTIME_ACTIVE_SOURCES = {"none", "http_snapshot", "websocket"}
ALLOWED_REALTIME_EXECUTION_STATES = {
    "not_registered", "waiting", "ready", "partial", "none_applied", "failed", "unknown",
}
ALLOWED_MINIMAP_STATES = {
    "disabled", "waiting", "capturing", "ready",
    "anchor_missing", "anchor_ambiguous", "capture_failed",
}


def _validate_optional_realtime_text(value, path, errors, maximum):
    if value is None:
        return None
    if not isinstance(value, str):
        _error(errors, path, "必须是字符串或 null")
        return None
    return value[:maximum]


def _validate_realtime_reasons(value, path, errors):
    """Validate provider reason metadata without restricting future codes."""
    if value is None:
        return None
    if isinstance(value, dict):
        for code, count in value.items():
            if not isinstance(code, str) or not code.strip():
                _error(errors, f"{path}.{code}", "原因代码必须是非空字符串")
            if count is not None and (
                isinstance(count, bool)
                or not isinstance(count, (int, float))
                or not math.isfinite(float(count))
                or count < 0
                or int(count) != count
            ):
                _error(errors, f"{path}.{code}", "原因数量必须是非负整数或 null")
        return copy.deepcopy(value)
    if not isinstance(value, list):
        _error(errors, path, "必须是数组、对象或 null")
        return []
    result = []
    for index, reason in enumerate(value):
        reason_path = f"{path}[{index}]"
        if isinstance(reason, str):
            result.append(reason[:500])
            continue
        if not isinstance(reason, dict):
            _error(errors, reason_path, "必须是对象或字符串")
            continue
        normalized = copy.deepcopy(reason)
        for field in ("code", "message"):
            if field in reason and not isinstance(reason[field], str):
                _error(errors, f"{reason_path}.{field}", "必须是字符串")
                normalized[field] = ""
            elif isinstance(reason.get(field), str):
                normalized[field] = reason[field][:500]
        if "count" in reason:
            count = reason.get("count")
            if count is not None and (
                isinstance(count, bool)
                or not isinstance(count, (int, float))
                or not math.isfinite(float(count))
                or count < 0
                or int(count) != count
            ):
                _error(errors, f"{reason_path}.count", "必须是非负整数或 null")
                normalized["count"] = None
            elif isinstance(count, float):
                normalized["count"] = int(count)
        result.append(normalized)
    return result


def _validate_realtime_categories(value, path, errors):
    if value is None:
        return None
    if not isinstance(value, list):
        _error(errors, path, "必须是数组或 null")
        return []
    result = []
    for index, category in enumerate(value):
        category_path = f"{path}[{index}]"
        if not isinstance(category, dict):
            _error(errors, category_path, "必须是对象")
            continue
        normalized = copy.deepcopy(category)
        for field in ("category_id", "id", "clazz", "label", "lifecycle", "handler_id"):
            if field in category and not isinstance(category[field], str):
                _error(errors, f"{category_path}.{field}", "必须是字符串")
                normalized[field] = ""
            elif isinstance(category.get(field), str):
                normalized[field] = category[field][:256]
        for field in ("target_count", "count", "applied_count", "applied_target_count", "unapplied_count"):
            if field not in category:
                continue
            count = category.get(field)
            if (
                isinstance(count, bool)
                or not isinstance(count, (int, float))
                or not math.isfinite(float(count))
                or count < 0
                or int(count) != count
            ):
                _error(errors, f"{category_path}.{field}", "必须是非负整数")
                normalized[field] = None
            elif isinstance(count, float):
                normalized[field] = int(count)
        if "reasons" in category:
            normalized["reasons"] = _validate_realtime_reasons(
                category.get("reasons"), f"{category_path}.reasons", errors
            )
        result.append(normalized)
    return result


def _validate_realtime_diagnostics(value, path, errors):
    if value is None:
        return None
    if not isinstance(value, (dict, list)):
        _error(errors, path, "必须是对象、数组或 null")
        return None
    # Request JSON is already JSON-safe; deepcopy preserves provider extension
    # fields for the external-data projection without inventing a schema.
    return copy.deepcopy(value)


def _validate_realtime_channel(value, errors, path_prefix="realtime_channel"):
    if value is None:
        return None
    if not isinstance(value, dict):
        _error(errors, path_prefix, "必须是对象或 null")
        return None

    enabled = value.get("enabled")
    if not isinstance(enabled, bool):
        _error(errors, f"{path_prefix}.enabled", "必须是布尔值")
        enabled = False

    connection_state = str(value.get("connection_state") or "").strip().lower()
    if connection_state not in ALLOWED_REALTIME_CONNECTION_STATES:
        _error(errors, f"{path_prefix}.connection_state", "未知连接状态")

    active_source = str(value.get("active_source") or "").strip().lower()
    if active_source not in ALLOWED_REALTIME_ACTIVE_SOURCES:
        _error(errors, f"{path_prefix}.active_source", "未知活动数据源")

    last_frame_age_ms = value.get("last_frame_age_ms")
    if (
        last_frame_age_ms is not None
        and (
            isinstance(last_frame_age_ms, bool)
            or not isinstance(last_frame_age_ms, (int, float))
            or last_frame_age_ms < 0
        )
    ):
        _error(errors, f"{path_prefix}.last_frame_age_ms", "必须是非负数或 null")
        last_frame_age_ms = None

    integer_fields = {}
    for field in ("frame_count", "source_timestamp_ms", "target_count", "applied_target_count"):
        field_value = value.get(field, 0)
        if (
            isinstance(field_value, bool)
            or not isinstance(field_value, (int, float))
            or field_value < 0
            or int(field_value) != field_value
        ):
            _error(errors, f"{path_prefix}.{field}", "必须是非负整数")
            field_value = 0
        integer_fields[field] = int(field_value)

    raw_targets = value.get("targets") or []
    targets = []
    if not isinstance(raw_targets, list):
        _error(errors, f"{path_prefix}.targets", "必须是数组")
        raw_targets = []
    for index, target in enumerate(raw_targets):
        path = f"{path_prefix}.targets[{index}]"
        if not isinstance(target, dict):
            _error(errors, path, "必须是对象")
            continue
        forbidden = {"position", "world_position", "location", "x", "y", "z"}.intersection(target)
        if forbidden:
            _error(errors, f"{path}.{sorted(forbidden)[0]}", "实时心跳禁止上传目标坐标")
        instance_id = str(target.get("instance_id") or "").strip()
        if not instance_id:
            _error(errors, f"{path}.instance_id", "不能为空")
        state = str(target.get("state") or "unknown").strip().lower()[:64]
        applied = target.get("applied")
        if not isinstance(applied, bool):
            _error(errors, f"{path}.applied", "必须是布尔值")
            applied = False
        targets.append({
            "instance_id": instance_id[:256],
            "state": state,
            "applied": applied,
        })

    error = value.get("error") or ""
    if not isinstance(error, str):
        _error(errors, f"{path_prefix}.error", "必须是字符串")
        error = ""

    url = value.get("url") or ""
    if not isinstance(url, str):
        _error(errors, f"{path_prefix}.url", "必须是字符串")
        url = ""

    stream_id = value.get("stream_id") or ""
    if not isinstance(stream_id, str):
        _error(errors, f"{path_prefix}.stream_id", "必须是字符串")
        stream_id = ""

    owner = value.get("owner") or ""
    if not isinstance(owner, str):
        _error(errors, f"{path_prefix}.owner", "必须是字符串")
        owner = ""

    last_frame_at = _validate_optional_realtime_text(
        value.get("last_frame_at"), f"{path_prefix}.last_frame_at", errors, 128
    )
    execution_state = _validate_optional_realtime_text(
        value.get("execution_state"), f"{path_prefix}.execution_state", errors, 64
    )
    if execution_state is not None:
        execution_state = execution_state.strip().lower()
        if execution_state not in ALLOWED_REALTIME_EXECUTION_STATES:
            _error(errors, f"{path_prefix}.execution_state", "未知执行状态")
            execution_state = None
    owner_state = _validate_optional_realtime_text(
        value.get("owner_state"), f"{path_prefix}.owner_state", errors, 64
    )
    display_name = _validate_optional_realtime_text(
        value.get("display_name"), f"{path_prefix}.display_name", errors, 256
    )
    categories = _validate_realtime_categories(
        value.get("categories"), f"{path_prefix}.categories", errors
    )
    unapplied_reasons = _validate_realtime_reasons(
        value.get("unapplied_reasons"), f"{path_prefix}.unapplied_reasons", errors
    )
    reasons = _validate_realtime_reasons(
        value.get("reasons"), f"{path_prefix}.reasons", errors
    )
    diagnostics = _validate_realtime_diagnostics(
        value.get("diagnostics"), f"{path_prefix}.diagnostics", errors
    )
    frame_fresh = value.get("frame_fresh")
    if frame_fresh is not None and not isinstance(frame_fresh, bool):
        _error(errors, f"{path_prefix}.frame_fresh", "必须是布尔值或 null")
        frame_fresh = None
    freshness_threshold_ms = value.get("freshness_threshold_ms")
    if freshness_threshold_ms is not None and (
        isinstance(freshness_threshold_ms, bool)
        or not isinstance(freshness_threshold_ms, (int, float))
        or not math.isfinite(float(freshness_threshold_ms))
        or freshness_threshold_ms < 0
        or int(freshness_threshold_ms) != freshness_threshold_ms
    ):
        _error(errors, f"{path_prefix}.freshness_threshold_ms", "必须是非负整数或 null")
        freshness_threshold_ms = None
    elif isinstance(freshness_threshold_ms, float):
        freshness_threshold_ms = int(freshness_threshold_ms)

    result = {
        "enabled": enabled,
        "url": url[:2048],
        "stream_id": stream_id[:256],
        "owner": owner[:128],
        "connection_state": connection_state,
        "active_source": active_source,
        "last_frame_age_ms": last_frame_age_ms,
        **integer_fields,
        "targets": targets,
        "error": error[:500],
    }
    # Additive provider fields are returned only when present, preserving old
    # heartbeat payload shape for callers that compare the legacy object.
    optional = {
        "last_frame_at": last_frame_at,
        "execution_state": execution_state,
        "owner_state": owner_state,
        "display_name": display_name,
        "categories": categories,
        "unapplied_reasons": unapplied_reasons,
        "reasons": reasons,
        "diagnostics": diagnostics,
        "frame_fresh": frame_fresh,
        "freshness_threshold_ms": freshness_threshold_ms,
    }
    for key, normalized in optional.items():
        if key in value:
            result[key] = normalized
    return result


def validate_runtime_status(payload):
    if not isinstance(payload, dict):
        raise SceneInteractionValidationError("运行状态必须是对象")
    forbidden = {"position", "world_position", "character_position", "location"}.intersection(payload)
    if forbidden:
        raise SceneInteractionValidationError([{
            "path": sorted(forbidden)[0],
            "message": "运行心跳禁止上传人物位置",
        }])
    errors = []
    state = str(payload.get("runtime_state") or "").strip()
    if state not in ALLOWED_RUNTIME_STATES:
        _error(errors, "runtime_state", "未知运行状态")
    applied = payload.get("applied_revision")
    pending = payload.get("pending_revision")
    for value, path in ((applied, "applied_revision"), (pending, "pending_revision")):
        if value is not None and (isinstance(value, bool) or not isinstance(value, int) or value < 0):
            _error(errors, path, "必须是非负整数或 null")
    degraded = payload.get("degraded_features") or []
    if not isinstance(degraded, list) or any(not isinstance(item, str) for item in degraded):
        _error(errors, "degraded_features", "必须是字符串数组")
        degraded = []
    error = payload.get("error")
    if error is not None and not isinstance(error, dict):
        _error(errors, "error", "必须是对象或 null")
        error = None
    realtime_channel = _validate_realtime_channel(payload.get("realtime_channel"), errors)
    realtime_channels = None
    if "realtime_channels" in payload:
        raw_channels = payload.get("realtime_channels")
        if raw_channels is None:
            realtime_channels = None
        elif not isinstance(raw_channels, list):
            _error(errors, "realtime_channels", "必须是数组或 null")
        else:
            realtime_channels = []
            for index, channel in enumerate(raw_channels):
                normalized_channel = _validate_realtime_channel(
                    channel, errors, f"realtime_channels[{index}]"
                )
                if normalized_channel is not None:
                    realtime_channels.append(normalized_channel)
    minimap_state = str(payload.get("minimap_state") or "disabled").strip().lower()
    if minimap_state not in ALLOWED_MINIMAP_STATES:
        _error(errors, "minimap_state", "未知小地图运行状态")
    environment = None
    try:
        environment = validate_environment_status(payload.get("environment"))
    except EnvironmentValidationError as exc:
        errors.extend(exc.errors)
    if errors:
        raise SceneInteractionValidationError(errors)
    return {
        "applied_revision": applied,
        "pending_revision": pending,
        "catalog_version": str(payload.get("catalog_version") or ""),
        "runtime_state": state,
        "camera_mode": str(payload.get("camera_mode") or ""),
        "route_state": str(payload.get("route_state") or ""),
        "active_skin_id": str(payload.get("active_skin_id") or ""),
        "degraded_features": list(dict.fromkeys(degraded)),
        "error": copy.deepcopy(error),
        "realtime_channel": realtime_channel,
        "realtime_channels": realtime_channels,
        "minimap_state": minimap_state,
        "environment": environment,
    }
