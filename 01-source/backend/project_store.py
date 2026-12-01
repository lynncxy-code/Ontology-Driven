"""
ProjectStore (v2.9.4 数据模型重构)
============================================================
统一数据模型:一个 Project = 一个工厂/楼层场景的全部自洽数据。

    Project {
        id            稳定唯一 id（创建时生成，永不变）
        name          显示名（如 "我的工厂SCC 5F"）
        created_at
        object_types  该项目的类型注册表（原 _object_types 的内容）
        instances     该项目的实例 { instance_id: {...} }
        calibration   坐标标定（变换矩阵+锚点），可空
    }

存储:一项目一文件 data/projects/{id}.json + data/active.json（激活态）。
内存:只保留"当前激活项目"一份；非激活项目不进内存、不参与任何过滤。
取代原 InstanceStore + 散落的 _datasets / _active_dataset_id 全局。

唯一可见性规则:一切只认"当前激活项目"。
"""

import json
import os
import re
import time
import threading
import copy

_DATA_DIR = os.path.join(os.path.dirname(__file__), "data")
_PROJECTS_DIR = os.path.join(_DATA_DIR, "projects")
_ACTIVE_FILE = os.path.join(_DATA_DIR, "active.json")

CURRENT_SCHEMA_VERSION = 7

_PROJECT_ID_LOCK = threading.Lock()
_LAST_PROJECT_ID_NS = 0


def _next_project_id():
    """Return a process-unique numeric project id without changing its wire format."""
    global _LAST_PROJECT_ID_NS
    with _PROJECT_ID_LOCK:
        candidate = max(time.time_ns(), _LAST_PROJECT_ID_NS + 1)
        _LAST_PROJECT_ID_NS = candidate
        return f"p_{candidate}"


def _default_media_policy():
    """Project media policy inherits the deployment allowlist until explicitly restricted."""
    return {
        "revision": 0,
        "mode": "inherit_platform",
        "allowed_hosts": [],
        "http_exceptions": [],
    }


def _empty_web_config(base_revision=None):
    value = {
        "pages": [],
        "business_views": [],
        "bindings": [],
        "web_policy": {"allowed_hosts": []},
    }
    if base_revision is not None:
        value["base_revision"] = int(base_revision)
    return value


def _default_web_interactions():
    """Project-level Web interaction draft/publish container (OntoTwin 3.8)."""
    return {
        "schema_version": 1,
        "revision": 0,
        "published": _empty_web_config(),
        "draft": _empty_web_config(0),
        "previous_published": None,
    }


def _default_narration_settings():
    """Project narration defaults; deployment credentials never live here."""
    return {
        "language": "zh-CN",
        "provider_id": "alibaba.isi.standard",
        "voice_id": "xiaoyun",
        "speech_rate": 0,
        "pitch_rate": 0,
        "volume": 50,
        "trigger_radius_cm": 100.0,
    }


def _as_graph_dataset(project_id, project_name, project_created_at, dataset):
    """Return a detached graph dataset catalog entry, or None for project-only metadata."""
    if not isinstance(dataset, dict) or not isinstance(dataset.get("graph_data"), dict):
        return None

    normalized = copy.deepcopy(dataset)
    normalized["id"] = normalized.get("id") or project_id
    if not normalized["id"]:
        return None
    normalized["name"] = normalized.get("name") or project_name or normalized["id"]
    normalized["created_at"] = (
        normalized.get("created_at")
        or (str(project_created_at) if project_created_at is not None else "")
    )

    graph = normalized["graph_data"]
    nodes = graph.get("nodes")
    links = graph.get("links")
    if normalized.get("node_count") is None:
        normalized["node_count"] = len(nodes) if isinstance(nodes, list) else 0
    if normalized.get("link_count") is None:
        normalized["link_count"] = len(links) if isinstance(links, list) else 0
    return normalized


def _copy_project_without_render_parts(project):
    """Deep-copy a project while projecting away per-instance assembly part lists.

    只有 instances[*].render_config.render_parts 被剔除，其余字段（含 raw_state、
    interface_configs、model_override）一律原样深拷贝，调用方拿到的仍是可以随意
    改动的独立副本。被剔掉的位置补 part_count，让装配判定和"多少个部件"的展示
    不必回读明细。
    """
    out = {}
    for key, value in project.items():
        if key != "instances":
            out[key] = copy.deepcopy(value)

    instances = project.get("instances")
    if not isinstance(instances, dict):
        out["instances"] = copy.deepcopy(instances) if "instances" in project else {}
        return out

    slim_instances = {}
    for instance_id, record in instances.items():
        if not isinstance(record, dict):
            slim_instances[instance_id] = copy.deepcopy(record)
            continue
        slim = {k: copy.deepcopy(v) for k, v in record.items() if k != "render_config"}
        config = record.get("render_config")
        if isinstance(config, dict):
            slim_config = {
                k: copy.deepcopy(v) for k, v in config.items() if k != "render_parts"
            }
            if "render_parts" in config:
                parts = config.get("render_parts")
                slim_config["part_count"] = len(parts) if isinstance(parts, list) else 0
            slim["render_config"] = slim_config
        elif "render_config" in record:
            slim["render_config"] = copy.deepcopy(config)
        slim_instances[instance_id] = slim
    out["instances"] = slim_instances
    return out


class UnsupportedProjectSchemaError(RuntimeError):
    pass


def migrate_project_schema(proj):
    """Upgrade an in-memory project to the current schema. Returns True when changed."""
    if not isinstance(proj, dict):
        raise ValueError("project must be an object")

    raw_version = proj.get("schema_version", 1)
    if isinstance(raw_version, bool):
        raise ValueError("schema_version must be an integer")
    try:
        version = int(raw_version)
    except (TypeError, ValueError) as exc:
        raise ValueError("schema_version must be an integer") from exc

    if version > CURRENT_SCHEMA_VERSION:
        raise UnsupportedProjectSchemaError(
            f"project schema v{version} is newer than supported v{CURRENT_SCHEMA_VERSION}"
        )
    if version < 1:
        raise ValueError(f"unsupported project schema version: {version}")

    changed = False
    if version == 1:
        # v2 formally versions the project and adds optional interface config containers.
        # Existing types and instances remain untouched until a capability is configured.
        proj["schema_version"] = 2
        version = 2
        changed = True

    if version == 2:
        # v3 introduces project-level scene interaction configuration. Migration never
        # enables roaming or invents project asset ids.
        proj.setdefault("scene_interactions", _default_scene_interactions())
        proj["schema_version"] = 3
        version = 3
        changed = True

    if version == 3:
        # v4 persists project-scoped image frames and authored roaming routes.
        # Migration only adds disabled/empty containers. It never invents an image,
        # UE ground reference or route point for an existing project.
        scene = proj.get("scene_interactions")
        if not isinstance(scene, dict):
            scene = _default_scene_interactions()
            proj["scene_interactions"] = scene
        scene.setdefault("routes", [])
        profile = proj.get("spatial_profile")
        if not isinstance(profile, dict):
            profile = _default_spatial_profile()
            proj["spatial_profile"] = profile
        floors = profile.get("floor_table")
        if not isinstance(floors, list) or not floors:
            floors = _default_spatial_profile()["floor_table"]
            profile["floor_table"] = floors
        for floor in floors:
            if not isinstance(floor, dict):
                continue
            floor_number = floor.get("floor", 1)
            floor.setdefault("floor_id", f"floor-{floor_number}")
            floor.setdefault("ue_ground_z_cm", None)
        proj.setdefault("frames", [])
        proj["schema_version"] = 4
        version = 4
        changed = True

    if version == 4:
        # v5 adds project-scoped media restrictions. Existing projects inherit the
        # deployment policy and remain unable to play media until an Overlay video
        # template is explicitly configured.
        proj.setdefault("media_policy", _default_media_policy())
        proj["schema_version"] = 5
        version = 5
        changed = True

    if version == 5:
        # v6 adds explicit Zone definitions and the independently versioned Web
        # interaction container. Existing instance zone_id values stay untouched.
        proj.setdefault("zones", {})
        proj.setdefault("web_interactions", _default_web_interactions())
        proj["schema_version"] = 6
        version = 6
        changed = True

    if version == 6:
        # v7 adds authored waypoint narration and project-scoped generated
        # audio metadata. Migration stays inert: no old point is enabled and
        # no cloud request is made while loading a project.
        scene = proj.get("scene_interactions")
        if not isinstance(scene, dict):
            scene = _default_scene_interactions()
            proj["scene_interactions"] = scene
        scene.setdefault("narration_defaults", _default_narration_settings())
        scene.setdefault("narration_assets", {})
        scene.setdefault("narration_audit", [])
        proj["schema_version"] = 7
        version = 7
        changed = True

    if proj.get("schema_version") != CURRENT_SCHEMA_VERSION:
        proj["schema_version"] = CURRENT_SCHEMA_VERSION
        changed = True
    return changed


def _safe_id(pid):
    """项目 id → 安全的 ASCII 文件名。"""
    s = str(pid)
    keep = "".join(c for c in s if c.isascii() and (c.isalnum() or c in ("-", "_")))
    return keep or "project"


def _default_raw_state(object_type_rid, object_type_name, initial_position):
    """实例初始 raw_state（沿用原 InstanceStore 的默认值约定）。"""
    pos = initial_position or {}
    raw = {
        "translation_x": float(pos.get("x", 0)),
        "translation_y": float(pos.get("y", 0)),
        "translation_z": float(pos.get("z", 0)),
        "rotation_x": 0.0, "rotation_y": 0.0, "rotation_z": 0.0,
        "scale_x": 1.0, "scale_y": 1.0, "scale_z": 1.0,
        "material_variant": "normal",
        "animation_state": "idle",
        "fx_trigger": "",
        "ui_label_content": object_type_name or object_type_rid,
        "status": "normal",
    }
    if "airplane" in object_type_rid:
        raw.update({"altitude": 1000.0, "speed": 850.0, "heading": 0.0})
    elif "agv" in object_type_rid:
        raw.update({"battery_level": 85.0, "speed": 1.2})
    elif "tooling" in object_type_rid:
        raw.update({"temperature": 22.0, "pressure": 101.3})
    return raw


def _clean_hierarchy_path(value, fallback):
    """Normalize instance hierarchy path to a non-empty list of display segments."""
    if isinstance(value, str):
        parts = value.replace("\\", "/").split("/")
    elif isinstance(value, (list, tuple)):
        parts = value
    else:
        parts = fallback
    cleaned = []
    for part in parts or []:
        text = str(part or "").strip()
        if text:
            cleaned.append(text)
    return cleaned or [str(fallback[0] if fallback else "未分类")]


def apply_instance_metadata(rec, metadata=None):
    """Attach display/tree metadata shared by OntoTwin UI and UE Outliner folders."""
    metadata = metadata or {}
    type_name = rec.get("object_type_name") or rec.get("object_type_rid") or "未分类"
    rec["display_name"] = (metadata.get("display_name") or rec.get("display_name") or rec.get("id") or "").strip()
    rec["hierarchy_path"] = _clean_hierarchy_path(
        metadata.get("hierarchy_path", rec.get("hierarchy_path")),
        [type_name],
    )
    rec["source_folder_path"] = (metadata.get("source_folder_path") or rec.get("source_folder_path") or "").strip()
    rec["source_asset_path"] = (metadata.get("source_asset_path") or rec.get("source_asset_path") or "").strip()
    rec["classification_status"] = (
        metadata.get("classification_status") or rec.get("classification_status") or "confirmed"
    ).strip()
    rec["classification_key"] = (metadata.get("classification_key") or rec.get("classification_key") or "").strip()
    return rec


def _default_spatial_profile():
    """3.1 空间剖面默认值。规范系=mm；规范→UE 默认恒等（matrix=None 表示未标定，
    回退到 calibration 旧矩阵），保证旧项目/未标定项目行为不变。"""
    return {
        "unit": "mm",
        "canonical_origin": [0.0, 0.0],
        "ue_transform": {
            "display": {"axis_map": {"x": "+x", "y": "+y"}, "flip": False, "rotation_deg": 0},
            "matrix": None,              # 规范→UE 精确仿射（锚点拟合）；None=未标定
            "ue_origin_cm": [0.0, 0.0],
            "scale_to_cm": 0.1,
        },
        "floor_table": [
            {
                "floor": 1,
                "floor_id": "floor-1",
                "z_base_mm": 0.0,
                "ue_ground_z_cm": None,
                "map_codes": [],
            }
        ],
    }


def _default_scene_interactions():
    """Project-level scene interaction container; disabled after migration."""
    return {
        "revision": 0,
        "roaming": {
            "enabled": False,
            "auto_enter": False,
        },
        "routes": [],
        "narration_defaults": _default_narration_settings(),
        "narration_assets": {},
        "narration_audit": [],
    }


class ProjectMismatch(Exception):
    def __init__(self, expected, actual):
        super().__init__(f"active project changed: expected={expected} actual={actual}")
        self.expected = expected
        self.actual = actual


class ProjectStore:
    def __init__(self, projects_dir=None, active_file=None, trash_store=None):
        self._lock = threading.RLock()
        self._projects_dir = projects_dir or _PROJECTS_DIR
        self._active_file = active_file or _ACTIVE_FILE
        os.makedirs(self._projects_dir, exist_ok=True)
        self._active_id = None
        self._current = None   # 当前激活项目的完整内存对象（dict）
        self._dirty = False    # 当前项目实例是否有未落盘的高频改动
        if trash_store is None:
            from trash_store import get_default_store as _get_trash
            trash_store = _get_trash()
        self._trash = trash_store
        self._load_active()

    # ── 回收站钩子（PG 子类不设置 _trash，getattr 兜底 None 即跳过） ──
    def _trash_put(self, kind, payload, **meta):
        trash = getattr(self, "_trash", None)
        if trash is None:
            return
        try:
            trash.put(kind, payload, **meta)
        except Exception as e:
            # 回收站失败不能阻塞删除
            print(f"[project_store] trash put({kind}) 失败: {e}")

    # ── 底层 IO ──────────────────────────────────────────────
    def _path(self, pid):
        return os.path.join(self._projects_dir, _safe_id(pid) + ".json")

    def _write_json(self, path, obj):
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(obj, f, ensure_ascii=False, indent=2, default=str)
        os.replace(tmp, path)   # 原子替换

    @staticmethod
    def _ensure_collections(proj):
        """向后兼容：旧项目无 components/instance_roster 时补空，不影响现有数据。"""
        if proj is not None:
            proj.setdefault("components", {})
            proj.setdefault("instance_roster", [])
            proj.setdefault("scene_interactions", _default_scene_interactions())
            proj.setdefault("media_policy", _default_media_policy())
            proj.setdefault("zones", {})
            proj.setdefault("web_interactions", _default_web_interactions())
        return proj

    def _read_project(self, pid):
        path = self._path(pid)
        if not os.path.exists(path):
            return None
        try:
            with open(path, "r", encoding="utf-8") as f:
                proj = json.load(f)
            migrate_project_schema(proj)
            proj = self._ensure_collections(proj)
            return proj
        except UnsupportedProjectSchemaError:
            raise
        except Exception:
            return None

    def _save_current(self):
        if self._current:
            self._write_json(self._path(self._current["id"]), self._current)
            self._dirty = False

    def _load_active(self):
        if os.path.exists(self._active_file):
            try:
                with open(self._active_file, "r", encoding="utf-8") as f:
                    self._active_id = json.load(f).get("active_project_id")
            except Exception:
                self._active_id = None
        if self._active_id:
            self._current = self._read_project(self._active_id)
            if self._current is None:
                self._active_id = None

    def _save_active(self):
        if getattr(self, "_request_scoped", False):
            return
        self._write_json(self._active_file, {"active_project_id": self._active_id})

    def _runtime_settings_path(self):
        return os.path.join(
            os.path.dirname(os.path.abspath(self._active_file)),
            "runtime_settings.json",
        )

    def get_runtime_setting(self, key):
        """Read one low-frequency service setting without changing project data."""
        with self._lock:
            path = self._runtime_settings_path()
            if not os.path.exists(path):
                return None
            try:
                with open(path, "r", encoding="utf-8") as handle:
                    values = json.load(handle)
            except (OSError, ValueError):
                return None
            return copy.deepcopy(values.get(str(key))) if isinstance(values, dict) else None

    def set_runtime_setting(self, key, value):
        """Persist one low-frequency service setting in the JSON deployment."""
        with self._lock:
            path = self._runtime_settings_path()
            values = {}
            if os.path.exists(path):
                try:
                    with open(path, "r", encoding="utf-8") as handle:
                        loaded = json.load(handle)
                    if isinstance(loaded, dict):
                        values = loaded
                except (OSError, ValueError):
                    values = {}
            values[str(key)] = copy.deepcopy(value)
            self._write_json(path, values)

    # ── 项目级 ───────────────────────────────────────────────
    def list_projects(self):
        out = []
        if not os.path.isdir(self._projects_dir):
            return out
        for fn in os.listdir(self._projects_dir):
            if not fn.endswith(".json"):
                continue
            try:
                with open(os.path.join(self._projects_dir, fn), "r", encoding="utf-8") as f:
                    p = json.load(f)
                ds = p.get("dataset") or {}
                insts = {iid: rec for iid, rec in (p.get("instances") or {}).items()
                         if rec.get("object_type_rid") not in ("ontotwin.scene_object", "ontotwin.placed_light")}
                zones = {r.get("zone_id") for r in insts.values() if isinstance(r, dict) and r.get("zone_id")}
                unzoned = sum(1 for r in insts.values() if isinstance(r, dict) and not r.get("zone_id"))
                out.append({
                    "id": p.get("id"),
                    "name": p.get("name"),
                    "created_at": p.get("created_at"),
                    "schema_version": p.get("schema_version", 1),
                    "type_count": sum(1 for rid in (p.get("object_types") or {}) if rid != "ontotwin.placed_light"),
                    "instance_count": len(insts),
                    "zone_count": len(zones),
                    "unzoned_instance_count": unzoned,
                    "bound_ue_project_id": ds.get("bound_ue_project_id", ""),
                    "bound_ue_project_name": ds.get("bound_ue_project_name", ""),
                    "active": p.get("id") == self._active_id,
                })
            except Exception:
                pass
        return out

    def create_project(self, name, object_types=None, calibration=None,
                       project_id=None, dataset=None):
        """新建项目并设为激活。project_id 不传则自动生成稳定 id。
        dataset = 原数据集字典(含 graph_data),供前端语义图谱用。"""
        with self._lock:
            pid = project_id or _next_project_id()
            proj = {
                "schema_version": CURRENT_SCHEMA_VERSION,
                "id": pid,
                "name": name,
                "created_at": time.strftime("%Y-%m-%d %H:%M:%S"),
                "dataset": dataset,
                "object_types": object_types or {},
                "instances": {},
                "components": {},          # 3.0：坐标标定产出的匿名构件
                "instance_roster": [],     # 3.0：业务实例清单（身份证号目录）
                "calibration": calibration,
                "spatial_profile": _default_spatial_profile(),  # 3.1：空间剖面
                "frames": [],              # 3.1：通用帧注册表（CAD 帧标定后写入）
                "scene_interactions": _default_scene_interactions(),  # 4.0：场景交互能力
                "media_policy": _default_media_policy(),  # 3.7.x：视频来源安全策略
                "zones": {},              # 3.8：显式 Zone 层级定义
                "web_interactions": _default_web_interactions(),  # 3.8：Web 交互
            }
            self._write_json(self._path(pid), proj)
            self._current = proj
            self._active_id = pid
            self._save_active()
            return proj

    def get_active_dataset(self):
        with self._lock:
            return self._current.get("dataset") if self._current else None

    def set_dataset(self, dataset):
        with self._lock:
            if self._current:
                self._current["dataset"] = dataset
                self._save_current()

    def all_datasets(self):
        """所有项目里存的数据集字典(用于重建 _datasets 全局)。"""
        out = []
        for fn in os.listdir(self._projects_dir):
            if not fn.endswith(".json"):
                continue
            try:
                with open(os.path.join(self._projects_dir, fn), "r", encoding="utf-8") as f:
                    p = json.load(f)
                dataset = _as_graph_dataset(
                    p.get("id"), p.get("name"), p.get("created_at"), p.get("dataset")
                )
                if dataset:
                    out.append(dataset)
            except Exception:
                pass
        return out

    def activate(self, pid):
        with self._lock:
            if self._dirty:
                self._save_current()
            proj = self._read_project(pid)
            if proj is None:
                return False
            self._current = proj
            self._active_id = pid
            self._save_active()
            return True

    def deactivate(self):
        """无激活项目（如切到内置 demo）→ 不服务任何实例。"""
        with self._lock:
            if self._dirty:
                self._save_current()
            self._current = None
            self._active_id = None
            self._save_active()

    def delete_project(self, pid):
        with self._lock:
            path = self._path(pid)
            existed = os.path.exists(path)
            if existed:
                snapshot = None
                try:
                    with open(path, "r", encoding="utf-8") as f:
                        snapshot = json.load(f)
                except Exception:
                    snapshot = None
                if snapshot is not None:
                    insts = snapshot.get("instances") if isinstance(snapshot, dict) else None
                    self._trash_put(
                        "project",
                        snapshot,
                        project_id=pid,
                        name=(snapshot.get("name") if isinstance(snapshot, dict) else None),
                        instance_count=(len(insts) if isinstance(insts, dict) else None),
                    )
                os.remove(path)
            if self._active_id == pid:
                self._active_id = None
                self._current = None
                self._save_active()
            return existed

    # ── 回收站统一入口（PG 子类可覆盖以走 DB deleted_at） ──
    def list_trash(self):
        trash = getattr(self, "_trash", None)
        return trash.list_items() if trash is not None else []

    def restore_trash(self, tid):
        """返回 (kind, restored_id)。找不到 / 载荷缺失 / 参数错抛 ValueError。"""
        trash = getattr(self, "_trash", None)
        if trash is None:
            raise ValueError("no_trash_source")
        entry, payload = trash.get_snapshot(tid)
        if entry is None:
            raise ValueError("not_found")
        if payload is None:
            raise ValueError("snapshot_missing")
        kind = entry.get("kind")
        if kind == "project":
            pid = self.restore_project(payload)
        elif kind == "scene":
            pid = self.restore_scene(payload)
        elif kind == "instance":
            pid = self.restore_instance(payload)
        else:
            raise ValueError(f"unknown_kind:{kind}")
        trash.delete(tid)
        return kind, pid

    def trash_restore_records(self, tid):
        """Instance records a restore of ``tid`` would bring back (none for a whole project)."""
        trash = getattr(self, "_trash", None)
        entry, payload = trash.get_snapshot(tid) if trash is not None else (None, None)
        if not entry or not isinstance(payload, dict):
            return None, []
        if entry.get("kind") == "instance":
            return entry.get("project_id"), [payload.get("record") or {}]
        if entry.get("kind") == "scene":
            return entry.get("project_id"), list((payload.get("instances") or {}).values())
        return entry.get("project_id"), []

    def delete_trash(self, tid):
        trash = getattr(self, "_trash", None)
        return bool(trash.delete(tid)) if trash is not None else False

    def purge_trash(self):
        trash = getattr(self, "_trash", None)
        return trash.purge_all() if trash is not None else 0

    # ── 按 pid 只读/只写（3.5：UE 请求按 UE-ID 路由到它绑的项目） ──
    def read_project(self, pid):
        """读一份指定项目 dict；不改 _current/_active_id。找不到返回 None。"""
        with self._lock:
            return self._read_project(pid)

    def write_project(self, pid, proj):
        """整份写回一个项目（PG/文件由子类多态处理）；不改激活态。
        若 pid 恰是当前激活项目，则同步刷新 _current。"""
        if not isinstance(proj, dict) or proj.get("id") != pid:
            raise ValueError("payload must be a project dict with matching id")
        with self._lock:
            saved = self._current
            try:
                self._current = proj
                self._save_current()   # 子类覆盖 _save_current 走 PG 或文件写
            finally:
                if self._active_id != pid:
                    # 不是激活项目 → 还原 _current，避免污染激活态
                    self._current = saved

    def _trashed_instances(self, pid):
        records = {}
        for entry in self.list_trash():
            if entry.get("project_id") != pid or entry["kind"] not in ("instance", "scene"):
                continue
            _, payload = self._trash.get_snapshot(entry["id"])
            if payload and entry["kind"] == "instance":
                records[payload["instance_id"]] = payload["record"]
            elif payload:
                records.update(payload.get("instances", {}))
        return records

    def edit_runtime_objects(self, pid, action, ids, destination, update):
        with self._lock:
            created, restored = [], []
            def mutate(project, deleted):
                result = update(project, deleted)
                records = project["instances"]
                if action == "delete":
                    for iid in ids:
                        if iid not in records:
                            continue
                        record = records.pop(iid)
                        payload = {"project_id": pid, "instance_id": iid, "record": record}
                        entry = self._trash.put("instance", payload, project_id=pid, instance_id=iid,
                                                name=record.get("display_name", iid))
                        created.append(entry["id"])
                elif action == "restore":
                    by_id = {e["instance_id"]: e["id"] for e in self.list_trash()
                             if e["kind"] == "instance" and e["project_id"] == pid}
                    for iid in ids:
                        if iid not in records:
                            if iid not in by_id:
                                raise ValueError("请在网页回收站恢复此批次")
                            records[iid] = deleted[iid]
                            restored.append(by_id[iid])
                return result
            try:
                result = self.transact_project(pid, mutate, include_trash=True)
            except Exception:
                for tid in created:
                    self._trash.delete(tid)
                raise
            for tid in restored:
                self._trash.delete(tid)
            return result

    def transact_project(self, pid, updater, *, include_trash=False):
        """Atomically read, update and persist a project by id.

        The updater receives a detached copy. Failed writes therefore cannot
        leave a cross-project merge in the in-memory active dataset.
        """
        with self._lock:
            project = self._current if self._active_id == pid else self._read_project(pid)
            if project is None:
                raise ValueError(f"project not found: {pid}")
            working = copy.deepcopy(project)
            result = updater(working, self._trashed_instances(pid)) if include_trash else updater(working)
            previous = self._current
            dirty_before = self._dirty
            try:
                self._current = working
                self._save_current()
            except Exception:
                self._current = previous
                self._dirty = dirty_before
                raise
            finally:
                if self._active_id != pid:
                    self._current = previous
                    self._dirty = dirty_before
            return result

    def snapshot_dataset_to_trash(self, ds_id, dataset_meta):
        """把「只在内存里的数据集」（从未激活成项目文件）也快照进回收站。
        构造一份最小 project shell 以便 restore_project 能通过标准路径写回。"""
        if getattr(self, "_trash", None) is None:
            return None
        name = None
        created_at = None
        if isinstance(dataset_meta, dict):
            name = dataset_meta.get("name")
            created_at = dataset_meta.get("created_at")
        shell = {
            "schema_version": CURRENT_SCHEMA_VERSION,
            "id": ds_id,
            "name": name or ds_id,
            "created_at": created_at or time.strftime("%Y-%m-%d %H:%M:%S"),
            "dataset": dataset_meta if isinstance(dataset_meta, dict) else None,
            "object_types": {},
            "instances": {},
            "components": {},
            "instance_roster": [],
            "calibration": None,
            "spatial_profile": _default_spatial_profile(),
            "frames": [],
            "scene_interactions": _default_scene_interactions(),
            "media_policy": _default_media_policy(),
        }
        return self._trash_put(
            "project", shell,
            project_id=ds_id, name=shell["name"], instance_count=0,
        )

    # ── 回收站恢复入口 ──────────────────────────────────────
    def restore_project(self, payload):
        """从整份项目快照恢复；覆盖同 id 已存在的文件。返回项目 id。"""
        if not isinstance(payload, dict) or not payload.get("id"):
            raise ValueError("invalid project payload")
        pid = payload["id"]
        with self._lock:
            self._write_json(self._path(pid), payload)
            if self._active_id == pid:
                self._current = self._read_project(pid)
            return pid

    def restore_scene(self, payload):
        """整份 instances 覆盖回原项目：{project_id, instances}。返回项目 id。"""
        payload = payload or {}
        pid = payload.get("project_id")
        insts = payload.get("instances")
        if not pid or not isinstance(insts, dict):
            raise ValueError("invalid scene payload")
        with self._lock:
            proj = self._read_project(pid)
            if proj is None:
                raise ValueError(f"project not found: {pid}")
            proj["instances"] = insts
            self._write_json(self._path(pid), proj)
            if self._active_id == pid:
                self._current = proj
            return pid

    def restore_instance(self, payload):
        """单实例回填：{project_id, instance_id, record}。返回 instance_id。"""
        payload = payload or {}
        pid = payload.get("project_id")
        iid = payload.get("instance_id")
        rec = payload.get("record")
        if not pid or not iid or not isinstance(rec, dict):
            raise ValueError("invalid instance payload")
        with self._lock:
            proj = self._read_project(pid)
            if proj is None:
                raise ValueError(f"project not found: {pid}")
            proj.setdefault("instances", {})[iid] = rec
            self._write_json(self._path(pid), proj)
            if self._active_id == pid:
                self._current = proj
            return iid

    def get_active(self):
        with self._lock:
            return self._current

    def get_active_copy(self, with_render_parts=False):
        """Return a detached project snapshot for feature services and API responses.

        默认剔除每个实例 render_config 里的 render_parts（assembly_v1 的部件明细）。
        现场项目 507 个实例平均带 25KB 部件、单实例最多 1013 个，这一个字段就是
        14MB 工程里的绝大部分体积，全量 deepcopy 单次约 300ms；而本方法的调用点
        （zone / scene / web / overlay / spatial / floor 等）没有一个真正读部件明细，
        只有装配判定和数量展示要用，所以补 render_config["part_count"] 顶替。

        真正要改写部件的路径（customer_edit_changes 的整包备份与回写）显式传
        with_render_parts=True 拿全量。UE 快照下发走 get_active() / _current，
        不经过这里，不受影响。
        """
        with self._lock:
            if not self._current:
                return None
            if with_render_parts:
                return copy.deepcopy(self._current)
            return _copy_project_without_render_parts(self._current)

    def transact_active(self, updater):
        """Apply one low-frequency project update atomically and persist it once."""
        with self._lock:
            if not self._current:
                raise RuntimeError("no active project")
            previous = self._current
            working = copy.deepcopy(previous)
            result = updater(working)
            self._current = working
            try:
                self._save_current()
            except Exception:
                self._current = previous
                raise
            return result

    def transact_expected_active(self, expected_id, updater):
        """Atomic write with optional active-project guard, all under one lock."""
        with self._lock:
            if not self._current:
                raise RuntimeError("no active project")
            if expected_id is not None and self._active_id != expected_id:
                raise ProjectMismatch(expected_id, self._active_id)
            previous = self._current
            working = copy.deepcopy(previous)
            result = updater(working)
            self._current = working
            try:
                self._save_current()
            except Exception:
                self._current = previous
                raise
            return result

    def get_active_id(self):
        with self._lock:
            return self._active_id

    # ── 类型注册表（当前项目） ──────────────────────────────
    def get_object_types(self):
        with self._lock:
            return self._current["object_types"] if self._current else {}

    def set_object_types(self, object_types):
        with self._lock:
            if self._current:
                self._current["object_types"] = object_types
                self._save_current()

    # ── 标定（当前项目） ────────────────────────────────────
    def get_calibration(self):
        with self._lock:
            return self._current.get("calibration") if self._current else None

    def set_calibration(self, calibration):
        with self._lock:
            if self._current:
                self._current["calibration"] = calibration
                self._save_current()

    # ── 场景交互（4.0：项目级低频配置） ────────────────────────
    def get_scene_interactions(self):
        with self._lock:
            if not self._current:
                return _default_scene_interactions()
            value = self._current.get("scene_interactions")
            if not isinstance(value, dict):
                value = _default_scene_interactions()
                self._current["scene_interactions"] = value
                self._save_current()
            return copy.deepcopy(value)

    def set_scene_interactions(self, scene_interactions):
        with self._lock:
            if self._current:
                self._current["scene_interactions"] = copy.deepcopy(
                    scene_interactions or _default_scene_interactions()
                )
                self._save_current()

    # ── Web 交互（3.8：独立草稿/发布版本） ──────────────────────
    def get_web_interactions(self):
        with self._lock:
            if not self._current:
                return _default_web_interactions()
            value = self._current.get("web_interactions")
            if not isinstance(value, dict):
                value = _default_web_interactions()
                self._current["web_interactions"] = value
                self._save_current()
            return copy.deepcopy(value)

    def set_web_interactions(self, web_interactions):
        with self._lock:
            if self._current:
                self._current["web_interactions"] = copy.deepcopy(
                    web_interactions or _default_web_interactions()
                )
                self._save_current()

    # ── 媒体策略（3.7.x：项目级低频安全配置） ───────────────────
    def get_media_policy(self):
        with self._lock:
            if not self._current:
                return _default_media_policy()
            value = self._current.get("media_policy")
            if not isinstance(value, dict):
                value = _default_media_policy()
                self._current["media_policy"] = value
                self._save_current()
            return copy.deepcopy(value)

    def set_media_policy(self, media_policy):
        with self._lock:
            if self._current:
                self._current["media_policy"] = copy.deepcopy(
                    media_policy or _default_media_policy()
                )
                self._save_current()

    # ── 实例（当前项目） ────────────────────────────────────
    def _inst(self):
        return self._current["instances"] if self._current else {}

    @property
    def _instances(self):
        """兼容旧 InstanceStore：暴露当前项目实例 dict（app.py 有直接访问处）。"""
        return self._current["instances"] if self._current else {}

    def spawn(self, instance_id, object_type_rid, initial_position=None, render_config=None, metadata=None,
              expected_project_id=None):
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            if not self._current:
                return None
            ot = (self._current["object_types"] or {}).get(object_type_rid, {})
            rec = {
                "id": instance_id,
                "object_type_rid": object_type_rid,
                "object_type_name": ot.get("name", object_type_rid),
                "render_config": render_config or {},
                "created_at": time.time(),
                "last_seen": time.time(),
                "status": "online",
                "raw_state": _default_raw_state(object_type_rid, ot.get("name"), initial_position),
            }
            apply_instance_metadata(rec, metadata)
            self._current["instances"][instance_id] = rec
            self._save_current()
            return rec

    def remove(self, instance_id, expected_project_id=None):
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            inst = self._inst().pop(instance_id, None)
            if inst is not None:
                self._trash_put(
                    "instance",
                    {
                        "project_id": self._current["id"],
                        "instance_id": instance_id,
                        "record": copy.deepcopy(inst),
                    },
                    project_id=self._current["id"],
                    name=(inst.get("name") if isinstance(inst, dict) else None) or instance_id,
                    instance_id=instance_id,
                )
                self._save_current()
            return inst

    def get_raw_state(self, instance_id):
        with self._lock:
            inst = self._inst().get(instance_id)
            return dict(inst["raw_state"]) if inst else None

    def get_render_config(self, instance_id):
        with self._lock:
            inst = self._inst().get(instance_id)
            return dict(inst.get("render_config") or {}) if inst else None

    def get_render_configs(self, instance_ids):
        """一次抢锁取多个实例的 render_config，返回 {id: config}（不存在的跳过）。

        为什么要有这个：写路径的 _save_current() 是全量重写整个项目，而且全程握着
        同一把 self._lock——14MB 的项目一次就要一秒多。调用方如果逐个实例调
        get_render_config，抢锁次数等于实例数，每一次都可能排在一次全量写后面，
        507 个实例就被放大成好几秒。批量取只抢一次锁，最坏只等一次写。
        """
        with self._lock:
            insts = self._inst()
            out = {}
            for iid in instance_ids:
                inst = insts.get(iid)
                if inst is not None:
                    out[iid] = dict(inst.get("render_config") or {})
            return out

    @staticmethod
    def _instance_metadata(instance_id, inst, now):
        # last_seen 允许为 None：UE 反向收编（source=ue_migrated）的实例入库时
        # 从未上报过心跳，PG 里该列就是 NULL。语义上「从未上报」= 离线，
        # 不能拿它做减法（float - None 抛 TypeError，整个列表接口 500）。
        last_seen = inst.get("last_seen")
        online = last_seen is not None and (now - last_seen) < 3.0
        return {
            "id": instance_id,
            "object_type_rid": inst["object_type_rid"],
            "object_type_name": inst["object_type_name"],
            "zone_id": inst.get("zone_id") or None,
            "display_name": inst.get("display_name") or instance_id,
            "hierarchy_path": _clean_hierarchy_path(
                inst.get("hierarchy_path"),
                [inst.get("object_type_name") or inst.get("object_type_rid") or "未分类"],
            ),
            "source_folder_path": inst.get("source_folder_path", ""),
            "source_asset_path": inst.get("source_asset_path", ""),
            "classification_status": inst.get("classification_status", "confirmed"),
            "classification_key": inst.get("classification_key", ""),
            "status": "online" if online else "offline",
            "last_seen": last_seen,
            "created_at": inst.get("created_at"),
        }

    def get_instance_metadata(self, instance_id):
        """Return one instance's detached metadata without scanning the project."""
        with self._lock:
            inst = self._inst().get(instance_id)
            if not inst:
                return None
            return self._instance_metadata(instance_id, inst, time.time())

    def update_raw_state(self, instance_id, patch, persist=False, expected_project_id=None):
        """persist=True 才落盘（模拟器高频波动传 False，避免狂写磁盘）。"""
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            inst = self._inst().get(instance_id)
            if not inst:
                return False
            if not isinstance(patch, dict) or not patch:
                return True
            previous = inst.get("raw_state") or {}
            changed = any(key not in previous or previous.get(key) != value
                          for key, value in patch.items())
            if changed:
                updated = dict(previous)
                updated.update(patch)
                # Snapshot-delta change tokens use object identity. Replacing the
                # mapping makes a real state change visible without treating every
                # heartbeat timestamp as a full instance update.
                inst["raw_state"] = updated
            inst["last_seen"] = time.time()
            if persist and changed:
                self._save_current()
            elif changed:
                self._dirty = True
            return True

    def run_atomic_update(self, updater):
        """Run one in-memory mutation and persist it once, rolling back on failure."""
        with self._lock:
            if not self._current:
                return False, {"error": "no active project"}

            before = copy.deepcopy(self._current)
            dirty_before = self._dirty
            try:
                ok, result = updater()
                if not ok:
                    self._current = before
                    self._dirty = dirty_before
                    return False, result
                self._save_current()
                return True, result
            except Exception:
                self._current = before
                self._dirty = dirty_before
                raise

    def touch(self, instance_id):
        with self._lock:
            inst = self._inst().get(instance_id)
            if inst:
                inst["last_seen"] = time.time()

    def get_all_ids(self, zone_id=None):
        """当前项目实例 id 列表；zone_id 非空则只返回该分区（FR-3 分区过滤）。"""
        with self._lock:
            insts = self._inst()
            if zone_id is None:
                return list(insts.keys())
            return [iid for iid, r in insts.items() if r.get("zone_id") == zone_id]

    def assign_zone(self, instance_ids, zone_id, expected_project_id=None):
        """批量设置实例分区；zone_id=None 表示解除分区，一次持久化全部变更。

        expected_project_id 非 None 时在锁内、写之前校验激活项目，不符抛
        ProjectMismatch（防激活项目在锁外切换导致的 TOCTOU 写错项目）。"""
        with self._lock:
            if not self._current:
                return {
                    "project_id": None,
                    "zone_id": zone_id,
                    "updated": [],
                    "unchanged": [],
                    "missing": list(instance_ids or []),
                }
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)

            updated = []
            unchanged = []
            missing = []
            instances = self._inst()
            for instance_id in instance_ids or []:
                instance = instances.get(instance_id)
                if instance is None:
                    missing.append(instance_id)
                    continue
                current_zone = instance.get("zone_id") or None
                if current_zone == zone_id:
                    unchanged.append(instance_id)
                    continue
                if zone_id is None:
                    instance.pop("zone_id", None)
                else:
                    instance["zone_id"] = zone_id
                updated.append(instance_id)

            if updated:
                self._save_current()
            return {
                "project_id": self._active_id,
                "zone_id": zone_id,
                "updated": updated,
                "unchanged": unchanged,
                "missing": missing,
            }

    def list_all(self):
        """实例元信息列表（含在线状态），仅当前项目。"""
        with self._lock:
            now = time.time()
            return [
                self._instance_metadata(iid, inst, now)
                for iid, inst in self._inst().items()
            ]

    def clear_instances(self):
        """清空当前项目的全部实例（保留项目与类型表）。"""
        with self._lock:
            if self._current:
                insts = self._current.get("instances") or {}
                if insts:
                    self._trash_put(
                        "scene",
                        {
                            "project_id": self._current["id"],
                            "instances": copy.deepcopy(insts),
                        },
                        project_id=self._current["id"],
                        name=self._current.get("name"),
                        instance_count=len(insts),
                    )
                self._current["instances"] = {}
                self._save_current()

    def flush(self):
        """把高频改动落盘（可由后台定时调用）。"""
        with self._lock:
            if self._dirty:
                self._save_current()

    # ── 构件（3.0：坐标标定产物） ──────────────────────────────
    def _comps(self):
        return self._current["components"] if self._current else {}

    def get_components(self):
        with self._lock:
            return self._comps()

    def set_components(self, components):
        """整体替换当前项目的构件集（坐标标定"保存构件"调用）。"""
        with self._lock:
            if self._current:
                self._current["components"] = components or {}
                self._save_current()

    def clear_components(self):
        with self._lock:
            if self._current:
                self._current["components"] = {}
                self._save_current()

    def save_component_bundle(self, expected_project_id, profile_patch,
                              frame_patch, component_plan, mode="publish"):
        """坐标标定"保存构件"的组合事务：一次持锁内依次应用
        spatial_profile / frame / components，末尾只 `_save_current()` 一次。

        合并规则与三个独立 setter **逐字一致**，只是搬到工作副本上：
          - profile（对齐 set_spatial_profile）：整体替换。profile_patch 为待写入的
            完整 spatial_profile；None 表示本次不动 profile（例如图片源）。
          - frame（对齐 upsert_frame）：按 id upsert——命中即整条替换、否则追加。
            frame_patch 为 None 表示不动 frames。
          - components（对齐 set_components）：component_plan={"mode","components"}。
            mode=="publish" → 整体替换（清空后写入）；其余 → 并入现有集合。

        expected_project_id 非 None 时在锁内校验激活项目，不符抛 ProjectMismatch。
        """
        component_plan = component_plan or {}
        plan_mode = component_plan.get("mode") or mode
        new_comps = component_plan.get("components") or {}

        def _apply(w):
            if profile_patch is not None:
                w["spatial_profile"] = profile_patch or _default_spatial_profile()
            if frame_patch:
                frames = w.setdefault("frames", [])
                fid = frame_patch.get("id")
                for i, f in enumerate(frames):
                    if f.get("id") == fid:
                        frames[i] = frame_patch
                        break
                else:
                    frames.append(frame_patch)
            comps = w.setdefault("components", {})
            if plan_mode == "publish":
                comps.clear()
            comps.update(new_comps)
            return {"ok": True, "saved": len(comps), "component_count": len(comps)}

        return self.transact_expected_active(expected_project_id, _apply)

    def get_component_by_instance(self, instance_id):
        """按已绑定身份证号反查构件（FR-7 单实例微调用）。"""
        with self._lock:
            for c in self._comps().values():
                if c.get("bound_instance_id") == instance_id:
                    return c
            return None

    def update_component(self, component_id, patch, persist=True, expected_project_id=None):
        """局部更新单个构件字段；支持项目一致性校验和延迟落盘。"""
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            comp = self._comps().get(component_id)
            if not comp:
                return False
            comp.update(patch or {})
            if persist:
                self._save_current()
            else:
                self._dirty = True
            return True

    def remove_component(self, component_id):
        """删除单个构件及其绑定关系，不级联删除已经铸造的实例。"""
        with self._lock:
            removed = self._comps().pop(component_id, None)
            if removed is None:
                return None
            self._save_current()
            return removed

    # ── 空间剖面 / 帧（3.1） ──────────────────────────────────
    def get_spatial_profile(self):
        with self._lock:
            if not self._current:
                return _default_spatial_profile()
            sp = self._current.get("spatial_profile")
            if not sp:                       # 旧项目无此字段 → 注入默认
                sp = _default_spatial_profile()
                self._current["spatial_profile"] = sp
                self._save_current()
            return sp

    def set_spatial_profile(self, profile, expected_project_id=None):
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            if self._current:
                self._current["spatial_profile"] = profile or _default_spatial_profile()
                self._save_current()

    def list_frames(self):
        with self._lock:
            return list(self._current.get("frames") or []) if self._current else []

    def get_frame(self, frame_id):
        with self._lock:
            for f in (self._current.get("frames") or []) if self._current else []:
                if f.get("id") == frame_id:
                    return f
            return None

    def upsert_frame(self, frame, expected_project_id=None):
        """按 id 新增/更新一帧。"""
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            if not self._current:
                return
            self._current.setdefault("frames", [])
            frames = self._current["frames"]
            fid = frame.get("id")
            for i, f in enumerate(frames):
                if f.get("id") == fid:
                    frames[i] = frame
                    break
            else:
                frames.append(frame)
            self._save_current()

    # ── 实例清单（3.0：身份证号目录） ─────────────────────────
    def get_roster(self):
        with self._lock:
            return list(self._current["instance_roster"]) if self._current else []

    def set_roster(self, roster):
        with self._lock:
            if self._current:
                self._current["instance_roster"] = roster or []
                self._save_current()

    def add_roster_entries(self, entries, expected_project_id=None):
        """追加清单行，按 instance_id 去重（已存在则覆盖）。

        expected_project_id 非 None 时在锁内、写之前校验激活项目，不符抛
        ProjectMismatch（消除 handler 级 check-then-act 的 TOCTOU）；缺省 None
        跳过校验，旧行为不变。
        """
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            if not self._current:
                return
            roster = self._current["instance_roster"]
            by_id = {e.get("instance_id"): e for e in roster if e.get("instance_id")}
            for e in entries or []:
                iid = e.get("instance_id")
                if iid:
                    by_id[iid] = e
            self._current["instance_roster"] = list(by_id.values())
            self._save_current()

    @staticmethod
    def _auto_number_sort_key(component):
        """Return a deterministic, human-oriented ordering key for auto numbering."""
        source_xy = component.get("source_xy") or component.get("cad_xy") or [0, 0]
        try:
            source_x = float(source_xy[0])
        except (TypeError, ValueError, IndexError):
            source_x = 0.0
        try:
            source_y = float(source_xy[1])
        except (TypeError, ValueError, IndexError):
            source_y = 0.0
        try:
            floor = int(component.get("floor") or 1)
        except (TypeError, ValueError):
            floor = 1
        return (
            str(component.get("source_label") or ""),
            floor,
            str(component.get("type_name") or component.get("object_type_rid") or ""),
            source_y,
            source_x,
            str(component.get("id") or ""),
        )

    def _plan_auto_number(self, snapshot, prefix="AUTO", width=4, component_ids=None):
        """Plan project-scoped instance IDs without mutating ``snapshot``."""
        normalized_prefix = str(prefix or "AUTO").strip().upper()
        if not re.fullmatch(r"[A-Z0-9][A-Z0-9_-]{0,23}", normalized_prefix):
            raise ValueError("编号前缀须为 1–24 位英文字母、数字、短横线或下划线")
        if isinstance(width, bool) or not isinstance(width, int) or width < 2 or width > 8:
            raise ValueError("序号位数须为 2–8 的整数")

        comps = (snapshot or {}).get("components") or {}
        requested_ids = None
        if component_ids is not None:
            if not isinstance(component_ids, list):
                raise ValueError("component_ids must be a JSON array")
            if len(component_ids) > 10000:
                raise ValueError("单次自动编号最多处理 10000 个构件")
            requested_ids = []
            seen_component_ids = set()
            for raw_id in component_ids:
                cid = str(raw_id or "").strip()
                if not cid:
                    raise ValueError("component_ids 不能包含空值")
                if cid in seen_component_ids:
                    raise ValueError(f"component_ids 包含重复构件：{cid}")
                seen_component_ids.add(cid)
                requested_ids.append(cid)

            missing = [cid for cid in requested_ids if cid not in comps]
            if missing:
                raise ValueError(f"构件不存在或已删除：{missing[0]}")
            already_bound = [cid for cid in requested_ids if comps[cid].get("bound_instance_id")]
            if already_bound:
                raise ValueError(f"构件状态已变化，请刷新后重试：{already_bound[0]} 已绑定")
            targets = [comps[cid] for cid in requested_ids]
        else:
            targets = [c for c in comps.values() if not c.get("bound_instance_id")]

        targets = sorted(targets, key=self._auto_number_sort_key)
        occupied = set()
        for entry in (snapshot or {}).get("instance_roster") or []:
            iid = str((entry or {}).get("instance_id") or "").strip()
            if iid:
                occupied.add(iid.upper())
        for iid, instance in ((snapshot or {}).get("instances") or {}).items():
            for value in (iid, (instance or {}).get("id")):
                normalized = str(value or "").strip().upper()
                if normalized:
                    occupied.add(normalized)
        for component in comps.values():
            iid = str(component.get("bound_instance_id") or "").strip()
            if iid:
                occupied.add(iid.upper())

        suffix_pattern = re.compile(rf"^{re.escape(normalized_prefix)}-(\d+)$", re.IGNORECASE)
        used_serials = []
        for iid in occupied:
            match = suffix_pattern.fullmatch(iid)
            if match:
                used_serials.append(int(match.group(1)))
        serial = (max(used_serials) + 1) if used_serials else 1
        first_serial = serial
        pairs = []
        for component in targets:
            candidate = f"{normalized_prefix}-{serial:0{width}d}"
            while candidate.upper() in occupied:
                serial += 1
                candidate = f"{normalized_prefix}-{serial:0{width}d}"
            pairs.append({
                "component_id": component.get("id"),
                "instance_id": candidate,
                "type_name": component.get("type_name") or component.get("object_type_rid") or "未命名类型",
            })
            occupied.add(candidate.upper())
            serial += 1

        return {
            "project_id": (snapshot or {}).get("id"),
            "count": len(pairs),
            "prefix": normalized_prefix,
            "width": width,
            "start": first_serial,
            "end": (serial - 1) if pairs else None,
            "pairs": pairs,
        }

    def auto_number_bind(self, prefix="AUTO", width=4, component_ids=None,
                         dry_run=True, expected_project_id=None):
        """Preview or atomically generate roster entries and bind unbound components."""
        with self._lock:
            if not self._current:
                raise RuntimeError("no active project")
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)

            working = copy.deepcopy(self._current)
            plan = self._plan_auto_number(
                working,
                prefix=prefix,
                width=width,
                component_ids=component_ids,
            )
            if dry_run or not plan["pairs"]:
                return plan

            roster = working.setdefault("instance_roster", [])
            comps = working.setdefault("components", {})
            for pair in plan["pairs"]:
                component = comps[pair["component_id"]]
                ok, reason = self._bind_into(
                    working,
                    pair["component_id"],
                    pair["instance_id"],
                )
                if not ok:
                    raise ValueError(reason or f"绑定失败：{pair['component_id']}")
                roster.append({
                    "instance_id": pair["instance_id"],
                    "type": component.get("type_name") or component.get("object_type_rid") or "",
                    "name": component.get("type_name") or component.get("object_type_rid") or "",
                    "source": "auto",
                })

            previous = self._current
            self._current = working
            try:
                self._save_current()
            except Exception:
                self._current = previous
                raise
            return plan

    # ── 绑定（构件 ↔ 身份证号，1:1） ──────────────────────────
    def _bind_into(self, working, component_id, instance_id):
        """在工作副本上做「构件存在 + 目标身份证号 1:1 未占用」校验并写入。

        不落盘、不加锁——由调用方（bind / bind_batch）在锁内决定何时保存。
        成功时改写 working["components"][component_id]["bound_instance_id"]，返回 (True, None)；
        失败时不改动 working，返回 (False, reason)。
        """
        comps = (working.get("components") if working else None) or {}
        comp = comps.get(component_id)
        if not comp:
            return False, "构件不存在"
        # 1:1：该身份证号不能已被别的构件占用
        for cid, c in comps.items():
            if cid != component_id and c.get("bound_instance_id") == instance_id:
                return False, f"身份证号 {instance_id} 已绑定其他构件"
        comp["bound_instance_id"] = instance_id
        return True, None

    def bind(self, component_id, instance_id, expected_project_id=None):
        """把构件绑到身份证号；1:1 占用校验。返回 (ok, err)。"""
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            ok, reason = self._bind_into(self._current, component_id, instance_id)
            if ok:
                self._save_current()
            return ok, reason

    def bind_batch(self, pairs, expected_project_id=None):
        """单锁批事务：逐对在工作副本上校验+写，末尾只保存一次；无成功项则不保存。

        返回 {"bound": n, "failed": [{"component_id", "instance_id", "reason"}]}。
        绝不跨项目、绝不每条各自落盘。
        """
        with self._lock:
            if not self._current:
                raise RuntimeError("no active project")
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            working = copy.deepcopy(self._current)
            bound, failed = 0, []
            for p in pairs or []:
                cid = p.get("component_id")
                iid = (p.get("instance_id") or "").strip()
                ok, reason = self._bind_into(working, cid, iid)
                if ok:
                    bound += 1
                else:
                    failed.append({"component_id": cid, "instance_id": iid, "reason": reason})
            if bound:
                self._current = working
                self._save_current()
            return {"bound": bound, "failed": failed}

    def unbind(self, component_id, expected_project_id=None):
        with self._lock:
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            comp = self._comps().get(component_id)
            if not comp:
                return False
            comp["bound_instance_id"] = None
            self._save_current()
            return True

    # ── 铸造（已绑定构件 → 实例） ──────────────────────────────
    # will_update 只比这些"业务字段"，排除 last_seen/created_at 等时间字段，
    # 否则每次铸造都会因 last_seen 刷新而全量误报 update。
    _MINT_BUSINESS_FIELDS = ("object_type_rid", "object_type_name", "component_id", "render_config")

    def _plan_mint(self, snapshot, now):
        """纯规划函数：只读 snapshot、不改 snapshot、不落库、不取时钟。

        逐条深拷贝旧实例后再改，构造与 snapshot 完全分离的 result_instances。
        `now`（时间戳）由调用方传入，planner 内不再调 time.time()，保证同一次
        铸造里所有新增/刷新的时间戳一致且可预测。

        语义与原 mint_instances 完全一致（3.4.3）：不与"已绑定构件集"强对齐——
        result 先携带旧实例全集（保留 UE 历史/其他来源自由实例），再对已绑定
        构件 upsert；已存在实例保留其 raw_state 且不重置在线状态。
        """
        comps = snapshot.get("components", {}) or {}
        old = snapshot.get("instances", {}) or {}
        # 3.1：楼层 → Z 基准(cm) 查表（沿用原实现）
        sp = snapshot.get("spatial_profile") or _default_spatial_profile()
        scale = (sp.get("ue_transform") or {}).get("scale_to_cm", 0.1)
        floor_z_cm = {}
        for ft in sp.get("floor_table") or []:
            floor_z_cm[ft.get("floor")] = float(ft.get("z_base_mm", 0)) * scale

        # 先深拷贝旧实例全集（原实现的 new_instances = dict(old)：保留自由实例），
        # 深拷贝确保对入参零改动。
        result = copy.deepcopy(old)
        to_create, to_update = [], []
        for comp in comps.values():
            iid = comp.get("bound_instance_id")
            if not iid:
                continue
            ot_rid = comp.get("object_type_rid", "")
            if iid in old:
                rec = copy.deepcopy(old[iid])          # 逐条深拷贝，勿改入参
                new_render = comp.get("render_config") or rec.get("render_config") or {}
                new_name = comp.get("type_name", ot_rid)
                # will_update 判定唯一遍历 _MINT_BUSINESS_FIELDS，消除魔法字面量、
                # 避免与常量双真源漂移；仍排除 last_seen/created_at（不在该元组内）。
                new_vals = {
                    "object_type_rid": ot_rid,
                    "object_type_name": new_name,
                    "component_id": comp.get("id"),
                    "render_config": new_render,
                }
                changed = any(rec.get(f) != new_vals[f] for f in self._MINT_BUSINESS_FIELDS)
                rec["component_id"] = comp.get("id")
                rec["object_type_rid"] = ot_rid
                rec["object_type_name"] = new_name
                rec["render_config"] = new_render
                rec["last_seen"] = now
                if changed:
                    to_update.append(iid)
            else:
                component_ue_z = comp.get("ue_z")
                if component_ue_z is None:
                    canonical_z = comp.get("canonical_z")
                    try:
                        component_ue_z = float(canonical_z) * scale if canonical_z is not None else None
                    except (TypeError, ValueError):
                        component_ue_z = None
                if component_ue_z is None:
                    component_ue_z = floor_z_cm.get(comp.get("floor", 1), 0.0)
                pos = {"x": (comp.get("ue_xy") or [0, 0])[0],
                       "y": (comp.get("ue_xy") or [0, 0])[1],
                       "z": component_ue_z}
                rec = {
                    "id": iid,
                    "component_id": comp.get("id"),
                    "object_type_rid": ot_rid,
                    "object_type_name": comp.get("type_name", ot_rid),
                    "render_config": comp.get("render_config") or {},
                    "created_at": now,
                    "last_seen": now,
                    "status": "online",
                    "raw_state": _default_raw_state(ot_rid, comp.get("type_name"), pos),
                }
                to_create.append(iid)
            apply_instance_metadata(rec)
            result[iid] = rec
        return {"to_create": to_create, "to_update": to_update, "result_instances": result}

    def mint_instances(self, dry_run=False, expected_project_id=None):
        """把所有已绑定构件同步为实例；dry_run 与真写共用同一段规划逻辑。

        返回 dict：{"minted": n, "to_create": [...], "to_update": [...]}。
        （历史签名返回 int 计数，本任务起改为 dict——调用方 app.py 由 Task 6 适配。）
        dry_run=True 只出规划、minted=0、不落库；dry_run=False 落库并计已绑定构件数。
        expected_project_id 非空且与当前激活项目不符时抛 ProjectMismatch（全程持锁）。
        """
        now = time.time()
        with self._lock:
            if not self._current:
                return {"minted": 0, "to_create": [], "to_update": []}
            if expected_project_id is not None and self._active_id != expected_project_id:
                raise ProjectMismatch(expected_project_id, self._active_id)
            snapshot = copy.deepcopy(self._current)
            plan = self._plan_mint(snapshot, now)
            if dry_run:
                return {"minted": 0, "to_create": plan["to_create"], "to_update": plan["to_update"]}
            self._current["instances"] = plan["result_instances"]
            self._save_current()
            # minted 沿用原语义：已绑定构件数（非 result 全集，后者含保留的自由实例）。
            minted = len([c for c in (snapshot.get("components") or {}).values()
                          if c.get("bound_instance_id")])
            return {"minted": minted, "to_create": plan["to_create"], "to_update": plan["to_update"]}


# ── 存储后端开关（3.4）─────────────────────────────────────────
# 默认 PostgreSQL；JSON 仅作为测试夹具，通过显式 ONTOTWIN_STORE=json 使用。
# 通过重绑本模块的 ProjectStore 名，app.py 的 `from project_store import ProjectStore`
# 自动拿到对应实现，无需改 app.py。
# 显式要求 pg 却加载失败时直接报错：静默回退会读到 data/projects/*.json 里的
# 旧数据（激活项目、UE 绑定整体"回到过去"），比服务起不来更难排查。
import os as _os
ProjectStoreJSON = ProjectStore

if _os.environ.get("ONTOTWIN_STORE", "pg").lower() == "pg":
    import sys as _sys
    try:
        if "project_store_pg" not in _sys.modules or hasattr(_sys.modules["project_store_pg"], "ProjectStorePG"):
            import project_store_pg
            ProjectStore = project_store_pg.ProjectStorePG  # noqa: F811
    except Exception as _e:
        import sys as _sys
        raise RuntimeError(
            f"ONTOTWIN_STORE=pg 但 PostgreSQL 后端加载失败：{_e}。"
            "请检查 psycopg 依赖与 DATABASE_URL；测试夹具请显式设置 ONTOTWIN_STORE=json。"
        ) from _e
