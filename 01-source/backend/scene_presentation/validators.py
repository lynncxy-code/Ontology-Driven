"""Validation for scene presentation settings (4.7 NEW-15 lighting, NEW-17 weather).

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

WEATHER_TYPES = (
    ("clear", "晴"),
    ("overcast", "阴"),
    ("fog", "雾"),
    ("rain", "雨"),
    ("snow", "雪"),
)
WEATHER_TYPE_IDS = tuple(item[0] for item in WEATHER_TYPES)
WEATHER_INTENSITIES = (
    ("light", "小"),
    ("medium", "中"),
    ("heavy", "大"),
)
WEATHER_INTENSITY_IDS = tuple(item[0] for item in WEATHER_INTENSITIES)
WEATHER_FIELDS = ("type", "intensity")

ENVIRONMENT_SECTIONS = ("lighting", "placed_light_limits", "weather")
# Every lighting preset keeps its own adjustments (product decision 2026-11-29):
# switching preset on the web shows that preset's values, and UE applies the
# values of whichever preset is active, including a temporary switch.
ADJUSTMENT_FIELDS = ("exposure_bias", "color_shift", "shadows")
LIGHTING_FIELDS = ("preset", "adjustments")

# Level objects the UE environment component may report as absent.
ENVIRONMENT_TARGETS = ("sun", "sky_light", "sky_atmosphere", "fog", "sky_sphere")


class EnvironmentValidationError(ValueError):
    def __init__(self, errors):
        self.errors = errors
        super().__init__("; ".join(f"{item['path']}: {item['message']}" for item in errors))


def default_adjustment():
    # shadows=True means "keep the level/preset shadow setting"; False forces
    # the main sun to stop casting shadows. Defaults reproduce the preset as-is.
    return {"exposure_bias": 0.0, "color_shift": 0.0, "shadows": True}


def default_lighting():
    return {
        "preset": "level_default",
        "adjustments": {key: default_adjustment() for key in LIGHTING_PRESET_IDS},
    }


def lighting_with_defaults(stored):
    """Complete lighting view with one adjustment per preset.

    Older drafts stored a single ``exposure_bias / color_shift / shadows`` set
    next to ``preset``; it is read as the adjustment of that stored preset.
    """
    lighting = default_lighting()
    if not isinstance(stored, dict):
        return lighting
    preset = stored.get("preset")
    if isinstance(preset, str) and preset in LIGHTING_PRESET_IDS:
        lighting["preset"] = preset
    legacy = {key: stored[key] for key in ADJUSTMENT_FIELDS if key in stored}
    if legacy:
        lighting["adjustments"][lighting["preset"]].update(copy.deepcopy(legacy))
    adjustments = stored.get("adjustments")
    if isinstance(adjustments, dict):
        for key, value in adjustments.items():
            if key in LIGHTING_PRESET_IDS and isinstance(value, dict):
                for field in ADJUSTMENT_FIELDS:
                    if field in value:
                        lighting["adjustments"][key][field] = copy.deepcopy(value[field])
    return lighting


def default_weather():
    # "clear" reproduces the level as-is; the intensity is kept for when the
    # user switches to a weather type again.
    return {"type": "clear", "intensity": "medium"}


def weather_with_defaults(stored):
    weather = default_weather()
    if isinstance(stored, dict):
        if stored.get("type") in WEATHER_TYPE_IDS:
            weather["type"] = stored["type"]
        if stored.get("intensity") in WEATHER_INTENSITY_IDS:
            weather["intensity"] = stored["intensity"]
    return weather


def environment_with_defaults(raw):
    """Return a complete environment view; never mutates stored data."""
    raw = raw if isinstance(raw, dict) else {}
    lighting = lighting_with_defaults(raw.get("lighting"))
    weather = weather_with_defaults(raw.get("weather"))
    revision = raw.get("revision")
    if isinstance(revision, bool) or not isinstance(revision, int) or revision < 0:
        revision = 0
    from .placed_lights import limits_with_defaults

    return {
        "revision": revision,
        "lighting": lighting,
        "placed_light_limits": limits_with_defaults(raw.get("placed_light_limits")),
        "weather": weather,
    }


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


def _validate_adjustment(value, path, errors):
    if not isinstance(value, dict):
        errors.append({"path": path, "message": "必须是对象"})
        return None
    for key in sorted(set(value) - set(ADJUSTMENT_FIELDS)):
        errors.append({"path": f"{path}.{key}", "message": "未知字段"})
    for key in ADJUSTMENT_FIELDS:
        if key not in value:
            errors.append({"path": f"{path}.{key}", "message": "缺少字段"})
    result = {}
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
    return result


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
    if "adjustments" in value:
        adjustments = value["adjustments"]
        if not isinstance(adjustments, dict):
            errors.append({"path": f"{path}.adjustments", "message": "必须是对象"})
        else:
            for key in sorted(set(adjustments) - set(LIGHTING_PRESET_IDS)):
                errors.append({"path": f"{path}.adjustments.{key}", "message": "不在可选的灯光方案里"})
            result["adjustments"] = {}
            for key in LIGHTING_PRESET_IDS:
                if key not in adjustments:
                    errors.append({"path": f"{path}.adjustments.{key}", "message": "缺少字段"})
                    continue
                result["adjustments"][key] = _validate_adjustment(
                    adjustments[key], f"{path}.adjustments.{key}", errors)
    if errors:
        raise EnvironmentValidationError(errors)
    return result


def validate_weather(value, path="environment.weather"):
    errors = []
    if not isinstance(value, dict):
        raise EnvironmentValidationError([{"path": path, "message": "必须是对象"}])
    for key in sorted(set(value) - set(WEATHER_FIELDS)):
        errors.append({"path": f"{path}.{key}", "message": "未知字段"})
    for key in WEATHER_FIELDS:
        if key not in value:
            errors.append({"path": f"{path}.{key}", "message": "缺少字段"})
    result = {}
    if "type" in value:
        if not isinstance(value["type"], str) or value["type"] not in WEATHER_TYPE_IDS:
            errors.append({"path": f"{path}.type", "message": "不在可选的天气里"})
        else:
            result["type"] = value["type"]
    if "intensity" in value:
        if not isinstance(value["intensity"], str) or value["intensity"] not in WEATHER_INTENSITY_IDS:
            errors.append({"path": f"{path}.intensity", "message": "不在可选的强度里"})
        else:
            result["intensity"] = value["intensity"]
    if errors:
        raise EnvironmentValidationError(errors)
    return result


def _validate_placed_light_limits(value):
    from .placed_lights import PlacedLightValidationError, validate_limits

    try:
        return validate_limits(value)
    except PlacedLightValidationError as exc:
        raise EnvironmentValidationError(exc.errors)


SECTION_VALIDATORS = {
    "lighting": validate_lighting,
    "placed_light_limits": _validate_placed_light_limits,
    "weather": validate_weather,
}


def validate_environment_update(value):
    """Validate the sections supplied in one save; unknown sections are rejected.

    A save may carry any subset of the sections; sections left out keep their
    stored value.
    """
    if not isinstance(value, dict) or not value:
        raise EnvironmentValidationError([{"path": "environment", "message": "必须是非空对象"}])
    unknown = sorted(set(value) - set(ENVIRONMENT_SECTIONS))
    if unknown:
        raise EnvironmentValidationError([
            {"path": f"environment.{key}", "message": "未知字段"} for key in unknown
        ])
    errors = []
    result = {}
    for key in ENVIRONMENT_SECTIONS:
        if key not in value:
            continue
        try:
            result[key] = SECTION_VALIDATORS[key](value[key])
        except EnvironmentValidationError as exc:
            errors.extend(exc.errors)
    if errors:
        raise EnvironmentValidationError(errors)
    return result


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
    for key in ("temporary", "baked_lighting", "weather_temporary"):
        flag = value.get(key, False)
        if not isinstance(flag, bool):
            errors.append({"path": f"environment.{key}", "message": "必须是布尔值"})
        else:
            result[key] = flag
    # NEW-17: absent means the UE plugin predates weather (unknown), not "no plugin".
    if value.get("weather_available") is not None:
        if not isinstance(value["weather_available"], bool):
            errors.append({"path": "environment.weather_available", "message": "必须是布尔值或 null"})
        else:
            result["weather_available"] = value["weather_available"]
    for key, allowed in (("weather_type", WEATHER_TYPE_IDS), ("weather_intensity", WEATHER_INTENSITY_IDS)):
        item = value.get(key)
        if item is None:
            continue
        if not isinstance(item, str) or item not in allowed:
            errors.append({"path": f"environment.{key}", "message": "未知天气取值"})
        else:
            result[key] = item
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
