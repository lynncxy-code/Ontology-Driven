"""4.7 NEW-14 level switch: per-dataset entry transition and the read-only
batch status lookup UE uses for its level dropdown.

Storage: ``project.scene_interactions.level_switch = {revision, transition}``.
The key carries its own ``revision``; saving never reads or bumps
``scene_interactions.revision`` (roaming edits and transition edits never 409
each other).

The transition belongs to the *target* level: "when entering this level, use
this transition". Unbound levels always use the default fade.

Binding facts (which dataset sits on which UE level, organisation, permission)
live in PostgreSQL. They are read through a small ``directory`` object so the
service stays testable without a database; ``PgLevelDirectory`` is the runtime
implementation. Nothing here calls ``observe_ue_project``: looking up other
levels must not change "which map UE is on right now".
"""

import copy
import math


TRANSITION_MODES = (
    ("fade", "黑场"),
    ("cover", "封面加载页"),
    ("dissolve", "画面溶解"),
)
# Listed on the web as "待补充素材", never selectable (PRD D17).
RESERVED_TRANSITION_MODES = (
    ("video", "过场视频"),
    ("camera_dive", "镜头俯冲"),
    ("fx", "特效过渡"),
)
TRANSITION_MODE_IDS = tuple(item[0] for item in TRANSITION_MODES)
RESERVED_MODE_IDS = tuple(item[0] for item in RESERVED_TRANSITION_MODES)
DURATION_RANGE = (0.2, 3.0)
TRANSITION_FIELDS = ("mode", "duration_s", "show_progress")
MAX_SCENE_IDS = 64
MAX_SAVE_ROWS = 64


class LevelSwitchValidationError(ValueError):
    def __init__(self, errors):
        self.errors = errors
        super().__init__("; ".join(f"{item['path']}: {item['message']}" for item in errors))


class LevelSwitchRequestError(ValueError):
    """Bad request shape (not a per-row result)."""

    def __init__(self, code, message, status=400):
        self.code = code
        self.status = status
        super().__init__(message)


def default_transition():
    return {"mode": "fade", "duration_s": 0.5, "show_progress": True}


def _number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def transition_with_defaults(stored):
    transition = default_transition()
    if not isinstance(stored, dict):
        return transition
    if stored.get("mode") in TRANSITION_MODE_IDS:
        transition["mode"] = stored["mode"]
    duration = stored.get("duration_s")
    if _number(duration) and DURATION_RANGE[0] <= duration <= DURATION_RANGE[1]:
        transition["duration_s"] = float(duration)
    if isinstance(stored.get("show_progress"), bool):
        transition["show_progress"] = stored["show_progress"]
    return transition


def level_switch_with_defaults(raw):
    raw = raw if isinstance(raw, dict) else {}
    revision = raw.get("revision")
    return {
        "revision": revision if isinstance(revision, int) and not isinstance(revision, bool) and revision >= 0 else 0,
        "transition": transition_with_defaults(raw.get("transition")),
    }


def level_switch_projection(project):
    """The block UE receives in ``/api/v2/scene-interactions/runtime``."""
    scene = (project or {}).get("scene_interactions")
    return level_switch_with_defaults(scene.get("level_switch") if isinstance(scene, dict) else None)


def validate_transition(payload, path="transition"):
    errors = []
    if not isinstance(payload, dict):
        raise LevelSwitchValidationError([{"path": path, "message": "必须是对象"}])
    for key in payload:
        if key not in TRANSITION_FIELDS:
            errors.append({"path": f"{path}.{key}", "message": "不认识的字段"})
    mode = payload.get("mode")
    if mode in RESERVED_MODE_IDS:
        errors.append({"path": f"{path}.mode", "message": "这种转场还待补充素材，暂时不能选"})
    elif mode not in TRANSITION_MODE_IDS:
        errors.append({"path": f"{path}.mode", "message": "转场方式只能是黑场、封面加载页或画面溶解"})
    duration = payload.get("duration_s")
    if not _number(duration):
        errors.append({"path": f"{path}.duration_s", "message": "时长必须是数字"})
    elif not DURATION_RANGE[0] <= duration <= DURATION_RANGE[1]:
        errors.append({"path": f"{path}.duration_s",
                       "message": f"时长只能在 {DURATION_RANGE[0]}–{DURATION_RANGE[1]} 秒之间"})
    if not isinstance(payload.get("show_progress"), bool):
        errors.append({"path": f"{path}.show_progress", "message": "必须是开或关"})
    if errors:
        raise LevelSwitchValidationError(errors)
    return {"mode": mode, "duration_s": round(float(duration), 2), "show_progress": payload["show_progress"]}


def short_level_name(name):
    """/Game/StandardScenes/Maps/Factory -> Factory; other names unchanged."""
    name = (name or "").strip()
    return name.rstrip("/").rsplit("/", 1)[-1] if name.startswith("/") else name


def _options():
    return {
        "modes": [{"id": key, "label": label, "available": True} for key, label in TRANSITION_MODES]
        + [{"id": key, "label": label, "available": False} for key, label in RESERVED_TRANSITION_MODES],
        "duration_s": list(DURATION_RANGE),
        "default": default_transition(),
    }


class LevelSwitchService:
    def __init__(self, store, directory):
        self.store = store
        self.directory = directory

    # ── UE: batch status (read-only) ─────────────────────────────────
    def level_statuses(self, ue_key, scene_ids):
        ue_key = str(ue_key or "").strip()
        if not ue_key:
            raise LevelSwitchRequestError("ue_project_required", "只有 UE 程序可以查询关卡状态")
        if not isinstance(scene_ids, list) or not scene_ids:
            raise LevelSwitchRequestError("scene_ids_required", "scene_ids 必须是非空列表")
        if len(scene_ids) > MAX_SCENE_IDS:
            raise LevelSwitchRequestError("too_many_scene_ids", f"一次最多查询 {MAX_SCENE_IDS} 个关卡")
        keys = []
        for value in scene_ids:
            if not isinstance(value, str) or not value.strip() or len(value) > 512:
                raise LevelSwitchRequestError("invalid_scene_id", "场景编号必须是非空文本")
            if value.strip() not in keys:
                keys.append(value.strip())
        bound = {row["scene_key"]: row for row in self.directory.scene_bindings(ue_key, keys)}
        statuses = []
        for key in keys:
            row = bound.get(key)
            if row:
                statuses.append({
                    "scene_id": key,
                    "binding_state": "bound",
                    "project_id": row["project_id"],
                    "project_name": row.get("project_name") or "",
                    "transition": level_switch_with_defaults(row.get("level_switch"))["transition"],
                })
            else:
                statuses.append({
                    "scene_id": key,
                    "binding_state": "unbound",
                    "project_id": "",
                    "project_name": "",
                    "transition": default_transition(),
                })
        return {"ue_project_id": ue_key, "statuses": statuses}

    # ── Web: configuration page ──────────────────────────────────────
    def _context(self, project_id):
        if not project_id:
            raise LevelSwitchRequestError("project_id_required", "缺少当前数据集")
        return self.directory.project_binding(project_id)

    def get_config(self, project_id):
        context = self._context(project_id)
        if not context:
            return {"project_id": project_id, "state": "unbound", "rows": [], "options": _options()}
        rows = [row for row in self.directory.program_levels(context["ue_internal_id"])
                if row["organization_id"] == context["organization_id"]]
        roles = self.directory.permissions([row["project_id"] for row in rows])
        result = []
        for row in rows:
            role = roles.get(row["project_id"], "none")
            config = level_switch_with_defaults(row.get("level_switch"))
            result.append({
                "project_id": row["project_id"],
                "project_name": row.get("project_name") or "",
                "scene_id": row["scene_key"],
                "level_name": short_level_name(row.get("scene_name") or row["scene_key"]),
                "is_current": row["project_id"] == project_id,
                "access": role,
                "can_edit": role == "edit",
                "revision": config["revision"],
                "transition": config["transition"],
            })
        result.sort(key=lambda item: (not item["is_current"], item["level_name"].casefold(), item["project_id"]))
        return {
            "project_id": project_id,
            "state": "bound",
            "ue_project_id": context["ue_key"],
            "ue_project_name": context.get("ue_name") or context["ue_key"],
            "rows": result,
            "options": _options(),
        }

    def save_rows(self, project_id, rows):
        context = self._context(project_id)
        if not context:
            raise LevelSwitchRequestError("project_unbound", "当前数据集尚未绑定 UE 关卡", status=409)
        if not isinstance(rows, list) or not rows:
            raise LevelSwitchRequestError("rows_required", "没有要保存的行")
        if len(rows) > MAX_SAVE_ROWS:
            raise LevelSwitchRequestError("too_many_rows", f"一次最多保存 {MAX_SAVE_ROWS} 行")
        program = {row["project_id"]: row for row in self.directory.program_levels(context["ue_internal_id"])
                   if row["organization_id"] == context["organization_id"]}
        targets = [str((row or {}).get("project_id") or "").strip() if isinstance(row, dict) else "" for row in rows]
        roles = self.directory.permissions([pid for pid in targets if pid in program])
        results = []
        for target, row in zip(targets, rows):
            results.append(self._save_one(target, row, program, roles))
        return {"project_id": project_id, "results": results}

    def _save_one(self, target, row, program, roles):
        base = {"project_id": target}
        if not target or not isinstance(row, dict):
            return {**base, "status": "invalid", "message": "缺少数据集编号"}
        # Other organisations and other UE programs are invisible: same answer
        # as "not found" so their existence is not disclosed.
        if target not in program:
            return {**base, "status": "not_found", "message": "该数据集不在当前 UE 程序的关卡里"}
        if roles.get(target) != "edit":
            return {**base, "status": "forbidden", "message": "没有该数据集的编辑权限"}
        expected = row.get("expected_revision")
        if isinstance(expected, bool) or not isinstance(expected, int):
            return {**base, "status": "invalid", "message": "expected_revision 必须是整数"}
        try:
            transition = validate_transition(row.get("transition"))
        except LevelSwitchValidationError as exc:
            return {**base, "status": "invalid", "message": "；".join(item["message"] for item in exc.errors),
                    "fields": exc.errors}
        outcome = {}

        def update(working):
            scene = working.get("scene_interactions")
            if not isinstance(scene, dict):
                scene = {}
                working["scene_interactions"] = scene
            current = level_switch_with_defaults(scene.get("level_switch"))
            if current["revision"] != expected:
                outcome.update(status="conflict", revision=current["revision"], transition=current["transition"])
                raise _Conflict()
            stored = scene.get("level_switch") if isinstance(scene.get("level_switch"), dict) else {}
            stored = copy.deepcopy(stored)
            stored["transition"] = transition
            stored["revision"] = current["revision"] + 1
            scene["level_switch"] = stored
            outcome.update(status="ok", revision=stored["revision"], transition=transition)

        try:
            self.directory.transact_project(target, update)
        except _Conflict:
            return {**base, **outcome, "message": "已被他人修改，请刷新"}
        except ValueError:
            return {**base, "status": "not_found", "message": "数据集不存在或已删除"}
        return {**base, **outcome}


class _Conflict(Exception):
    pass


class PgLevelDirectory:
    """Runtime binding lookups in PostgreSQL (4.8 scene-level bindings)."""

    def __init__(self, project_store):
        self.project_store = project_store

    def _cursor(self):
        from db import pg
        return pg.get_conn()

    def scene_bindings(self, ue_key, scene_keys):
        with self._cursor() as conn, conn.cursor() as cur:
            cur.execute(
                """SELECT s.stable_key, b.project_id, p.name, p.scene_interactions->'level_switch'
                     FROM project_scene_binding b
                     JOIN ue_project u ON u.ue_project_id = b.ue_project_id
                     JOIN ue_scene s ON s.scene_id = b.scene_id
                     JOIN project p ON p.id = b.project_id
                    WHERE b.status = 'active' AND p.deleted_at IS NULL
                      AND u.stable_key = %s AND s.stable_key = ANY(%s)""",
                (ue_key, list(scene_keys)),
            )
            return [{"scene_key": key, "project_id": str(pid), "project_name": name, "level_switch": raw}
                    for key, pid, name, raw in cur.fetchall()]

    def project_binding(self, project_id):
        with self._cursor() as conn, conn.cursor() as cur:
            cur.execute(
                """SELECT u.ue_project_id, u.stable_key, u.display_name, s.stable_key, p.organization_id
                     FROM project_scene_binding b
                     JOIN ue_project u ON u.ue_project_id = b.ue_project_id
                     JOIN ue_scene s ON s.scene_id = b.scene_id
                     JOIN project p ON p.id = b.project_id
                    WHERE b.project_id = %s AND b.status = 'active' AND p.deleted_at IS NULL""",
                (project_id,),
            )
            row = cur.fetchone()
        if not row:
            return None
        internal_id, ue_key, ue_name, scene_key, org_id = row
        return {"ue_internal_id": internal_id, "ue_key": ue_key or internal_id, "ue_name": ue_name,
                "scene_key": scene_key, "organization_id": org_id}

    def program_levels(self, ue_internal_id):
        with self._cursor() as conn, conn.cursor() as cur:
            cur.execute(
                """SELECT s.stable_key,
                          COALESCE(NULLIF(s.display_name, ''), NULLIF(s.level_path, ''), s.stable_key),
                          b.project_id, p.name, p.organization_id, p.scene_interactions->'level_switch'
                     FROM project_scene_binding b
                     JOIN ue_scene s ON s.scene_id = b.scene_id
                     JOIN project p ON p.id = b.project_id
                    WHERE b.ue_project_id = %s AND b.status = 'active' AND p.deleted_at IS NULL""",
                (ue_internal_id,),
            )
            return [{"scene_key": key, "scene_name": name, "project_id": str(pid), "project_name": pname,
                     "organization_id": org, "level_switch": raw}
                    for key, name, pid, pname, org, raw in cur.fetchall()]

    def permissions(self, project_ids):
        """{project_id: "edit" | "view" | "none"} for the signed-in user."""
        import tenant_api as tenant
        with self._cursor() as conn, conn.cursor() as cur:
            session = tenant._load_session(cur, required=False, ignore_project=True)
            if not session:
                return {pid: "none" for pid in project_ids}
            result = {}
            for pid in project_ids:
                if tenant._project_allowed(cur, session["user_id"], pid, minimum="edit"):
                    result[pid] = "edit"
                elif tenant._project_allowed(cur, session["user_id"], pid):
                    result[pid] = "view"
                else:
                    result[pid] = "none"
            return result

    def transact_project(self, project_id, updater):
        store = self.project_store
        base = getattr(store, "base", store)
        return base.transact_project(project_id, updater)
