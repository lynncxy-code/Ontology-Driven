"""Placed lights (4.7 NEW-16).

Lights are instances of the system type ``ontotwin.placed_light``. They live in
the instance table like any other F10 placement, but carry no model: their
parameters are stored in ``render_config.light`` and sent to UE as the
``I3D_Light`` interface of the snapshot. The per-level limits are stored in
``scene_interactions.environment.placed_light_limits``.

Limits are checked on every path that adds a light or a shadow: create, F10
restore (also used by redo), web trash restore and switching shadows on.
Lowering a limit never removes existing lights (D32); it only blocks adding.
"""

import copy
import math
import time

from tenant_api import ApiError


TYPE_RID = "ontotwin.placed_light"
TYPE_NAME = "摆放的灯"
# No I3D_Representable: a light has no model, so it never loads a placeholder
# box and is never offered as a business type for number binding.
CAPABILITIES = ["I3D_Spatial"]

LIGHT_TYPES = (("point", "点光源"), ("spot", "射灯"), ("rect", "面光源"))
LIGHT_TYPE_IDS = tuple(key for key, _ in LIGHT_TYPES)
LIGHT_TYPE_LABELS = dict(LIGHT_TYPES)

COLOR_PRESETS = (
    ("warm_white", "暖白"), ("white", "白"), ("cool_white", "冷白"),
    ("red", "红"), ("green", "绿"), ("blue", "蓝"), ("yellow", "黄"),
)
COLOR_PRESET_IDS = tuple(key for key, _ in COLOR_PRESETS)

DEFAULT_INTENSITY_LM = {"point": 800.0, "spot": 1200.0, "rect": 1000.0}
INTENSITY_RANGE = (0.0, 100000.0)
RADIUS_RANGE = (50.0, 3000.0)
CONE_RANGE = (1.0, 89.0)
RECT_SIZE_RANGE = (10.0, 1000.0)

COMMON_FIELDS = ("enabled", "intensity_lm", "color", "radius_cm", "cast_shadows")
TYPE_FIELDS = {"point": (), "spot": ("cone_deg",), "rect": ("width_cm", "height_cm")}

MAX_LIGHTS_RANGE = (0, 128)
MAX_SHADOWED_RANGE = (0, 16)
DEFAULT_LIMITS = {"max_lights": 64, "max_shadowed": 16}
LIMIT_FIELDS = ("max_lights", "max_shadowed")

MAX_BATCH = 500


class PlacedLightValidationError(ValueError):
    def __init__(self, errors):
        self.errors = errors
        super().__init__("; ".join(f"{item['path']}: {item['message']}" for item in errors))


# ── parameters ──────────────────────────────────────────────────────────────

def default_light(light_type):
    light = {
        "light_type": light_type,
        "enabled": True,
        "intensity_lm": DEFAULT_INTENSITY_LM[light_type],
        "color": "warm_white",
        "radius_cm": 1000.0,
        "cast_shadows": False,
    }
    if light_type == "spot":
        light["cone_deg"] = 30.0
    if light_type == "rect":
        light.update(width_cm=100.0, height_cm=20.0)
    return light


def light_with_defaults(stored):
    """Complete parameter set of a stored light; tolerant of partial data."""
    stored = stored if isinstance(stored, dict) else {}
    light_type = stored.get("light_type")
    if light_type not in LIGHT_TYPE_IDS:
        light_type = "point"
    light = default_light(light_type)
    for key in COMMON_FIELDS + TYPE_FIELDS[light_type]:
        if key in stored:
            light[key] = copy.deepcopy(stored[key])
    return light


def _number(value, path, low, high, errors):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        errors.append({"path": path, "message": "必须是数字"})
        return None
    number = float(value)
    if not math.isfinite(number):
        errors.append({"path": path, "message": "必须是有限数字"})
        return None
    if number < low or number > high:
        errors.append({"path": path, "message": f"必须在 {low:g} 到 {high:g} 之间"})
        return None
    return round(number, 2)


def validate_light_patch(light_type, value, path="light"):
    """Validate a partial parameter change for a light of ``light_type``."""
    errors = []
    if not isinstance(value, dict):
        raise PlacedLightValidationError([{"path": path, "message": "必须是对象"}])
    allowed = set(COMMON_FIELDS + TYPE_FIELDS[light_type])
    result = {}
    for key in sorted(value):
        if key == "light_type":
            if value[key] != light_type:
                errors.append({"path": f"{path}.light_type", "message": "灯的种类摆放后不能修改"})
            continue
        if key not in allowed:
            errors.append({"path": f"{path}.{key}", "message": "未知字段或不适用于这种灯"})
            continue
        item = value[key]
        if key in ("enabled", "cast_shadows"):
            if not isinstance(item, bool):
                errors.append({"path": f"{path}.{key}", "message": "必须是布尔值"})
            else:
                result[key] = item
        elif key == "color":
            if not isinstance(item, str) or item not in COLOR_PRESET_IDS:
                errors.append({"path": f"{path}.color", "message": "不在可选的颜色里"})
            else:
                result[key] = item
        else:
            low, high = {
                "intensity_lm": INTENSITY_RANGE, "radius_cm": RADIUS_RANGE, "cone_deg": CONE_RANGE,
                "width_cm": RECT_SIZE_RANGE, "height_cm": RECT_SIZE_RANGE,
            }[key]
            number = _number(item, f"{path}.{key}", low, high, errors)
            if number is not None:
                result[key] = number
    if errors:
        raise PlacedLightValidationError(errors)
    return result


# ── limits ──────────────────────────────────────────────────────────────────

def limits_with_defaults(stored):
    limits = dict(DEFAULT_LIMITS)
    if isinstance(stored, dict):
        for key, (low, high) in (("max_lights", MAX_LIGHTS_RANGE), ("max_shadowed", MAX_SHADOWED_RANGE)):
            item = stored.get(key)
            if not isinstance(item, bool) and isinstance(item, int) and low <= item <= high:
                limits[key] = item
    return limits


def validate_limits(value, path="environment.placed_light_limits"):
    if not isinstance(value, dict):
        raise PlacedLightValidationError([{"path": path, "message": "必须是对象"}])
    errors = []
    for key in sorted(set(value) - set(LIMIT_FIELDS)):
        errors.append({"path": f"{path}.{key}", "message": "未知字段"})
    result = {}
    for key, (low, high) in (("max_lights", MAX_LIGHTS_RANGE), ("max_shadowed", MAX_SHADOWED_RANGE)):
        if key not in value:
            errors.append({"path": f"{path}.{key}", "message": "缺少字段"})
            continue
        item = value[key]
        if isinstance(item, bool) or not isinstance(item, int):
            errors.append({"path": f"{path}.{key}", "message": "必须是整数"})
        elif not low <= item <= high:
            errors.append({"path": f"{path}.{key}", "message": f"必须在 {low} 到 {high} 之间"})
        else:
            result[key] = item
    if errors:
        raise PlacedLightValidationError(errors)
    return result


def project_limits(project):
    scene = (project or {}).get("scene_interactions")
    environment = scene.get("environment") if isinstance(scene, dict) else None
    stored = environment.get("placed_light_limits") if isinstance(environment, dict) else None
    return limits_with_defaults(stored)


def is_placed_light(record):
    return isinstance(record, dict) and record.get("object_type_rid") == TYPE_RID


def _casts_shadows(record):
    return bool(light_with_defaults((record.get("render_config") or {}).get("light")).get("cast_shadows"))


def usage(instances):
    lights = [rec for rec in (instances or {}).values() if is_placed_light(rec)]
    return {"lights": len(lights), "shadowed": sum(1 for rec in lights if _casts_shadows(rec))}


def _limit_error(kind, used, limit):
    if kind == "lights":
        return ApiError(409, f"灯已达上限（{used} / {limit}），不能再新增", "placed_light_limit",
                        used=used, limit=limit)
    return ApiError(409, f"打开阴影的灯已达上限（{used} / {limit}）", "placed_light_shadow_limit",
                    used=used, limit=limit)


def check_restore_limits(project, records):
    """Raise when bringing ``records`` back would add lights beyond the limits."""
    adding = [rec for rec in records if is_placed_light(rec)]
    if not adding:
        return
    limits = project_limits(project)
    current = usage(project.get("instances"))
    if current["lights"] + len(adding) > limits["max_lights"]:
        raise _limit_error("lights", current["lights"], limits["max_lights"])
    shadowed = sum(1 for rec in adding if _casts_shadows(rec))
    if shadowed and current["shadowed"] + shadowed > limits["max_shadowed"]:
        raise _limit_error("shadowed", current["shadowed"], limits["max_shadowed"])


# ── zones ───────────────────────────────────────────────────────────────────

def leaf_zones(project):
    """Leaf zones with a readable path such as ``2楼 / 会议室``."""
    from web_interaction.validators import zone_catalog

    catalog = zone_catalog(project)
    parents = {zone.get("parent_zone_id") for zone in catalog.values()}
    result = []
    for zone_id, zone in catalog.items():
        if zone_id in parents:
            continue
        names, seen, cursor = [], set(), zone
        while cursor and cursor["zone_id"] not in seen:
            seen.add(cursor["zone_id"])
            names.append(cursor.get("name") or cursor["zone_id"])
            cursor = catalog.get(cursor.get("parent_zone_id") or "")
        result.append({"zone_id": zone_id, "path": " / ".join(reversed(names))})
    result.sort(key=lambda item: item["path"])
    return result


def _checked_zone(project, value, path):
    if value is None or value == "":
        return None
    if not isinstance(value, str) or len(value) > 255:
        raise PlacedLightValidationError([{"path": path, "message": "必须是区域编号或留空"}])
    if value not in {zone["zone_id"] for zone in leaf_zones(project)}:
        raise PlacedLightValidationError([{"path": path, "message": "只能归到已有的最底层区域"}])
    return value


# ── create and update ───────────────────────────────────────────────────────

def _light_type_entry(types):
    entry = types.setdefault(TYPE_RID, {})
    entry.update(rid=TYPE_RID, name=TYPE_NAME, category="Core", system=True,
                 injected_interfaces=list(CAPABILITIES))
    return entry


def _next_name(records, light_type):
    prefix = LIGHT_TYPE_LABELS[light_type] + " "
    highest = 0
    for record in records:
        if not is_placed_light(record):
            continue
        name = record.get("display_name", "")
        if name.startswith(prefix):
            suffix = name[len(prefix):]
            if suffix.isascii() and suffix.isdecimal():
                highest = max(highest, int(suffix))
    return f"{prefix}{highest + 1:02d}"


def _vector(value, path, keys, bound):
    if not isinstance(value, dict) or any(
            isinstance(value.get(k), bool) or not isinstance(value.get(k), (int, float))
            or not math.isfinite(value[k]) or abs(value[k]) > bound for k in keys):
        raise PlacedLightValidationError([{"path": path, "message": "必须包含有限数字 " + "/".join(keys)}])
    return {k: float(value[k]) for k in keys}


def create_light(project, deleted, operation_id, light_type, position, rotation, zone_id):
    """Create one light in the caller's transaction. Returns (instance_id, created)."""
    from project_store import _default_raw_state, apply_instance_metadata

    if light_type not in LIGHT_TYPE_IDS:
        raise PlacedLightValidationError([{"path": "light_type", "message": "只能是点光源、射灯或面光源"}])
    position = _vector(position, "position", ("x", "y", "z"), 1e10)
    rotation = _vector(rotation if rotation is not None else {"x": 0, "y": 0, "z": 0},
                       "rotation", ("x", "y", "z"), 1e6)
    instances = project.setdefault("instances", {})
    for existing_id, record in instances.items():
        if record.get("source") == "runtime_editor" and record.get("ext_guid") == str(operation_id):
            if not is_placed_light(record) or light_type_of(record) != light_type:
                raise ApiError(409, "同一次放置不能改成别的东西", "placement_conflict")
            return existing_id, False
    iid = "light-" + operation_id.hex
    if iid in deleted:
        raise ApiError(409, "这盏灯在回收站里，请先恢复", "in_trash")
    zone_id = _checked_zone(project, zone_id, "zone_id")
    limits = project_limits(project)
    current = usage(instances)
    if current["lights"] + 1 > limits["max_lights"]:
        raise _limit_error("lights", current["lights"], limits["max_lights"])
    typ = _light_type_entry(project.setdefault("object_types", {}))
    now = time.time()
    raw = _default_raw_state(TYPE_RID, TYPE_NAME, position)
    raw.update(rotation_x=rotation["x"], rotation_y=rotation["y"], rotation_z=rotation["z"])
    record = {
        "id": iid, "object_type_rid": TYPE_RID, "object_type_name": TYPE_NAME,
        "source": "runtime_editor", "ext_guid": str(operation_id),
        "raw_state": raw, "created_at": now, "last_seen": now, "status": "online",
        "zone_id": zone_id,
        "render_config": {"injected_interfaces": list(typ["injected_interfaces"]),
                          "object_type_name": TYPE_NAME, "light": default_light(light_type)},
    }
    apply_instance_metadata(record, {"display_name": _next_name((*instances.values(), *deleted.values()), light_type)})
    instances[iid] = record
    return iid, True


def light_type_of(record):
    return light_with_defaults((record.get("render_config") or {}).get("light"))["light_type"]


def _checked_updates(value):
    if not isinstance(value, list) or not 1 <= len(value) <= MAX_BATCH:
        raise PlacedLightValidationError([{"path": "updates", "message": f"必须是 1 到 {MAX_BATCH} 项的数组"}])
    seen = set()
    for index, item in enumerate(value):
        path = f"updates[{index}]"
        if not isinstance(item, dict):
            raise PlacedLightValidationError([{"path": path, "message": "必须是对象"}])
        unknown = sorted(set(item) - {"id", "light", "zone_id", "display_name"})
        if unknown:
            raise PlacedLightValidationError([{"path": f"{path}.{key}", "message": "未知字段"} for key in unknown])
        iid = item.get("id")
        if not isinstance(iid, str) or not iid or len(iid) > 255:
            raise PlacedLightValidationError([{"path": f"{path}.id", "message": "灯的编号无效"}])
        if iid in seen:
            raise PlacedLightValidationError([{"path": f"{path}.id", "message": "同一盏灯只能出现一次"}])
        seen.add(iid)
    return value


def apply_updates(project, updates):
    """Apply parameter, room and name changes in the caller's transaction."""
    updates = _checked_updates(updates)
    instances = project.get("instances") or {}
    before = usage(instances)
    changed = []
    for index, item in enumerate(updates):
        path = f"updates[{index}]"
        record = instances.get(item["id"])
        if not is_placed_light(record):
            raise ApiError(404, "这盏灯已删除，请刷新", "not_found", id=item["id"])
        config = record.setdefault("render_config", {})
        light = light_with_defaults(config.get("light"))
        if "light" in item:
            light.update(validate_light_patch(light["light_type"], item["light"], f"{path}.light"))
        if "zone_id" in item:
            record["zone_id"] = _checked_zone(project, item["zone_id"], f"{path}.zone_id")
        if "display_name" in item:
            name = item["display_name"]
            if not isinstance(name, str) or not 0 < len(name.strip()) <= 255 or any(ord(c) < 32 for c in name):
                raise PlacedLightValidationError([{"path": f"{path}.display_name", "message": "名称不能为空，最长 255 个字"}])
            record["display_name"] = name.strip()
        # Replace the mapping so the snapshot feed sees a new render_config.
        record["render_config"] = {**config, "light": light}
        changed.append(item["id"])
    after = usage(instances)
    limits = project_limits(project)
    if after["shadowed"] > before["shadowed"] and after["shadowed"] > limits["max_shadowed"]:
        raise _limit_error("shadowed", before["shadowed"], limits["max_shadowed"])
    return changed


# ── views ───────────────────────────────────────────────────────────────────

def light_view(record, zone_paths):
    zone_id = record.get("zone_id") or None
    return {
        "id": record.get("id"),
        "display_name": record.get("display_name") or record.get("id"),
        "light": light_with_defaults((record.get("render_config") or {}).get("light")),
        "zone_id": zone_id,
        "zone_path": zone_paths.get(zone_id, zone_id) if zone_id else None,
    }


def lights_overview(project):
    zones = leaf_zones(project)
    zone_paths = {zone["zone_id"]: zone["path"] for zone in zones}
    lights = [light_view(rec, zone_paths) for rec in (project.get("instances") or {}).values()
              if is_placed_light(rec)]
    lights.sort(key=lambda item: (item["zone_path"] or "￿", item["display_name"], item["id"]))
    return {
        "project_id": project.get("id"),
        "lights": lights,
        "zones": zones,
        "usage": usage(project.get("instances")),
        "limits": project_limits(project),
        "options": options(),
    }


def options():
    return {
        "light_types": [{"id": key, "label": label} for key, label in LIGHT_TYPES],
        "colors": [{"id": key, "label": label} for key, label in COLOR_PRESETS],
        "intensity_lm": list(INTENSITY_RANGE),
        "radius_cm": list(RADIUS_RANGE),
        "cone_deg": list(CONE_RANGE),
        "rect_size_cm": list(RECT_SIZE_RANGE),
        "max_lights": list(MAX_LIGHTS_RANGE),
        "max_shadowed": list(MAX_SHADOWED_RANGE),
        "default_intensity_lm": dict(DEFAULT_INTENSITY_LM),
    }


def snapshot_interfaces(object_type_rid, render_config, zone_id):
    """Extra snapshot interfaces for a placed light (empty for anything else)."""
    if object_type_rid != TYPE_RID:
        return {}
    light = light_with_defaults((render_config or {}).get("light"))
    light["zone_id"] = zone_id or ""
    return {"I3D_Light": light}
