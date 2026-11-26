"""Validation for scene presentation settings (4.7 NEW-15 environment lighting).

Stored under ``project.scene_interactions.environment`` with its own revision.
The web stores only *requested* values; UE reports what it actually applied in
its heartbeat, which is never written back into the configuration.
"""

import copy
import math


LIGHTING_PRESETS = (
    ("level_default", "关卡原样"),
    ("day", "白天"),
    ("dusk", "黄昏"),
    ("night", "夜晚"),
    ("showcase", "展示"),
)
LIGHTING_PRESET_IDS = tuple(item[0] for item in LIGHTING_PRESETS)

EXPOSURE_BIAS_RANGE = (-2.0, 2.0)
COLOR_SHIFT_RANGE = (-1.0, 1.0)

# Sections NEW-16 (placed_light_limits) and NEW-17 (weather) will add later.
ENVIRONMENT_SECTIONS = ("lighting",)
LIGHTING_FIELDS = ("preset", "exposure_bias", "color_shift", "shadows")

# Level objects the UE environment component may report as absent.
ENVIRONMENT_TARGETS = ("sun", "sky_light", "sky_atmosphere", "fog", "sky_sphere")


class EnvironmentValidationError(ValueError):
    def __init__(self, errors):
        self.errors = errors
        super().__init__("; ".join(f"{item['path']}: {item['message']}" for item in errors))


def default_lighting():
    # shadows=True means "keep the level/preset shadow setting"; False forces
    # the main sun to stop casting shadows. Defaults reproduce the level as-is.
    return {"preset": "level_default", "exposure_bias": 0.0, "color_shift": 0.0, "shadows": True}


def environment_with_defaults(raw):
    """Return a complete environment view; never mutates stored data."""
    raw = raw if isinstance(raw, dict) else {}
    lighting = default_lighting()
    stored = raw.get("lighting")
    if isinstance(stored, dict):
        for key in LIGHTING_FIELDS:
            if key in stored:
                lighting[key] = copy.deepcopy(stored[key])
    revision = raw.get("revision")
    if isinstance(revision, bool) or not isinstance(revision, int) or revision < 0:
        revision = 0
    return {"revision": revision, "lighting": lighting}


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


def validate_lighting(value, path="environment.lighting"):
    errors = []
    if not isinstance(value, dict):
        raise EnvironmentValidationError([{"path": path, "message": "必须是对象"}])
    for key in sorted(set(value) - set(LIGHTING_FIELDS)):
        errors.append({"path": f"{path}.{key}", "message": "未知字段"})
    for key in LIGHTING_FIELDS:
        if key not in value:
            errors.append({"path": f"{path}.{key}", "message": "缺少字段"})
    result = {}
    if "preset" in value:
        preset = value["preset"]
        if not isinstance(preset, str) or preset not in LIGHTING_PRESET_IDS:
            errors.append({"path": f"{path}.preset", "message": "不在可选的灯光方案里"})
        else:
            result["preset"] = preset
    if "exposure_bias" in value:
        result["exposure_bias"] = _number(
            value["exposure_bias"], f"{path}.exposure_bias", *EXPOSURE_BIAS_RANGE, errors)
    if "color_shift" in value:
        result["color_shift"] = _number(
            value["color_shift"], f"{path}.color_shift", *COLOR_SHIFT_RANGE, errors)
    if "shadows" in value:
        if not isinstance(value["shadows"], bool):
            errors.append({"path": f"{path}.shadows", "message": "必须是布尔值"})
        else:
            result["shadows"] = value["shadows"]
    if errors:
        raise EnvironmentValidationError(errors)
    return result


def validate_environment_update(value):
    """Validate the sections supplied in one save; unknown sections are rejected."""
    if not isinstance(value, dict) or not value:
        raise EnvironmentValidationError([{"path": "environment", "message": "必须是非空对象"}])
    unknown = sorted(set(value) - set(ENVIRONMENT_SECTIONS))
    if unknown:
        raise EnvironmentValidationError([
            {"path": f"environment.{key}", "message": "未知字段"} for key in unknown
        ])
    return {"lighting": validate_lighting(value["lighting"])}


def validate_environment_status(value):
    """Normalize the ``environment`` block of a UE heartbeat.

    Unknown fields are ignored so that a newer UE (NEW-16/17) can still talk to
    this backend; known fields are type-checked.
    """
    if value is None:
        return None
    if not isinstance(value, dict):
        raise EnvironmentValidationError([{"path": "environment", "message": "必须是对象或 null"}])
    errors = []
    result = {}
    for key in ("lighting_preset", "web_preset"):
        preset = value.get(key)
        if preset is None:
            continue
        if not isinstance(preset, str) or preset not in LIGHTING_PRESET_IDS:
            errors.append({"path": f"environment.{key}", "message": "未知灯光方案"})
        else:
            result[key] = preset
    for key in ("temporary", "baked_lighting"):
        flag = value.get(key, False)
        if not isinstance(flag, bool):
            errors.append({"path": f"environment.{key}", "message": "必须是布尔值"})
        else:
            result[key] = flag
    revision = value.get("environment_revision")
    if revision is not None:
        if isinstance(revision, bool) or not isinstance(revision, int) or revision < 0:
            errors.append({"path": "environment.environment_revision", "message": "必须是非负整数或 null"})
        else:
            result["environment_revision"] = revision
    missing = value.get("missing_targets") or []
    if not isinstance(missing, list) or any(item not in ENVIRONMENT_TARGETS for item in missing):
        errors.append({"path": "environment.missing_targets", "message": "必须是已知对象名数组"})
    else:
        result["missing_targets"] = list(dict.fromkeys(missing))
    if errors:
        raise EnvironmentValidationError(errors)
    return result
