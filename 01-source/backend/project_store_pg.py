"""
ProjectStorePG —— PostgreSQL 后端（OntoTwin 3.4）
============================================================
策略：继承 JSON 版 ProjectStore，**只覆盖 IO 原语**（读/写/激活/列举/删除），
所有内存逻辑（spawn / update_raw_state / mint_instances / 构件 / 帧 …）原样复用。

对外方法签名与 ProjectStore 完全一致（app.py 83 处调用不动）。
内存模型不变：self._current 仍是「当前激活项目」的完整 dict；只是它的
落盘/装载改成向 PG 分表(project/object_type/instance/zone) 拆解与重组。

启用：环境变量 ONTOTWIN_STORE=pg（见 project_store.py 底部开关）。
生产默认使用 PG；JSON 仅需通过 ONTOTWIN_STORE=json 显式打开，用作测试夹具。

⚠️ 需要一个可连的 PostgreSQL（docker compose 的 db 服务或本地 PG）。
"""

import json
import os
import time
import threading
import copy
from contextlib import nullcontext

from psycopg.types.json import Jsonb

from project_store import (
    CURRENT_SCHEMA_VERSION,
    ProjectStoreJSON as ProjectStore,
    _clean_hierarchy_path,
    _as_graph_dataset,
    _default_media_policy,
    _default_scene_interactions,
    _default_spatial_profile,
    _default_web_interactions,
    _next_project_id,
    apply_instance_metadata,
    migrate_project_schema,
)
from db import pg


class ProjectMigrationFrozenError(RuntimeError):
    """项目处于 4.8 迁移冻结窗口时拒绝旧版写入。"""

    def __init__(self, project_id, migration_id=None):
        self.project_id = project_id
        self.migration_id = migration_id
        super().__init__(f"project is frozen by migration: {project_id}")


def _guard_project_mutation(cur, project_id):
    cur.execute("""SELECT ms.migration_id FROM migration_scope ms JOIN migration_batch mb ON mb.migration_id=ms.migration_id
                   WHERE ms.project_id=%s AND mb.status IN ('frozen','running','rolling_back') LIMIT 1""", (project_id,))
    row = cur.fetchone()
    if row:
        raise ProjectMigrationFrozenError(project_id, row[0])


def _env_float(name, default):
    try:
        return float(os.environ.get(name, default))
    except (TypeError, ValueError):
        return float(default)


def _wait_for_database():
    """等待 PG 可连。

    发布包都是 restart: unless-stopped：宿主机/Docker Desktop 重启时容器并发拉起，
    compose 的 depends_on 不生效。backend 若先于 PG 起来，过去会以"无激活项目、
    空 UE 绑定索引"的半残状态一直运行，所有 UE 请求 403。这里先等库就绪；
    超时则抛错让进程退出，由重启策略重新拉起，而不是静默带病运行。
    """
    timeout = _env_float("ONTOTWIN_DB_WAIT_SECONDS", 60)
    deadline = time.monotonic() + max(0.0, timeout)
    attempt = 0
    while True:
        attempt += 1
        if pg.ping():
            if attempt > 1:
                print(f"[project_store_pg] PostgreSQL 已就绪（第 {attempt} 次探测）")
            return True
        if time.monotonic() >= deadline:
            return False
        if attempt == 1:
            print(f"[project_store_pg] 等待 PostgreSQL 就绪（最长 {timeout:.0f}s）…")
        time.sleep(min(2.0, max(0.1, deadline - time.monotonic())))


class ProjectStorePG(ProjectStore):
    def __new__(cls, *args, **kwargs):
        # 调用方显式给了 projects_dir / active_file，或者 monkeypatch 了 _DATA_DIR / _PROJECTS_DIR，
        # 说明它要的是"隔离的文件库"（单元测试、离线工具）。在 ONTOTWIN_STORE=pg 的容器里，
        # ProjectStore 名指向本类，过去这些参数会被忽略、数据直接写进真实 PG（并改写激活项目）。
        # 这里把这类调用交还给 JSON 实现。
        import project_store as _base_ps
        default_data = os.path.join(os.path.dirname(_base_ps.__file__), "data")
        curr_data = getattr(_base_ps, "_DATA_DIR", default_data)
        curr_pdir = getattr(_base_ps, "_PROJECTS_DIR", os.path.join(default_data, "projects"))
        is_patched = (curr_data != default_data) or (curr_pdir != os.path.join(default_data, "projects"))
        is_forced_json = os.environ.get("ONTOTWIN_STORE", "json").lower() != "pg"
        if args or kwargs.get("projects_dir") or kwargs.get("active_file") or is_patched or is_forced_json:
            store = ProjectStore.__new__(ProjectStore)
            store.__init__(*args, **kwargs)
            return store
        return super().__new__(cls)

    def __init__(self, *args, **kwargs):
        # 不调用父类 __init__（那是 JSON 目录初始化）；自建最小状态。
        self._lock = threading.RLock()
        self._active_id = None
        self._current = None
        self._dirty = False
        if not _wait_for_database():
            message = (
                f"PostgreSQL 在 {_env_float('ONTOTWIN_DB_WAIT_SECONDS', 60):.0f}s 内不可达"
                f"（DATABASE_URL 主机：{pg.DATABASE_URL.rsplit('@', 1)[-1]}）"
            )
            if os.environ.get("ONTOTWIN_DB_ALLOW_START_WITHOUT_DB", "").strip().lower() in {"1", "true", "yes"}:
                print(f"[project_store_pg] {message}；按 ONTOTWIN_DB_ALLOW_START_WITHOUT_DB 继续启动（无数据）")
            else:
                raise RuntimeError(message + "；拒绝以空数据状态启动")
        try:
            pg.init_schema()          # 幂等建表（docker 首次已建；本地/补建兜底）
        except Exception as e:
            print(f"[project_store_pg] init_schema 跳过: {e}")
        self._load_active()

    def for_request(self, project_id):
        """Load one project without changing the process-wide active project.

        Legacy service methods operate on ``self._current``.  A request clone
        gives those methods the old API surface while all reads/writes target
        the explicit project selected by the request.  The clone has its own
        lock and never writes ``app_singleton.active_project_id``.
        """
        project = self._read_project(str(project_id))
        if project is None:
            raise KeyError(str(project_id))
        clone = object.__new__(type(self))
        clone._lock = threading.RLock()
        clone._active_id = str(project_id)
        clone._current = project
        clone._dirty = False
        clone._request_scoped = True
        return clone

    # ── 激活态 ───────────────────────────────────────────────
    def _load_active(self):
        self._active_id = None
        self._current = None
        try:
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    cur.execute("SELECT v FROM app_singleton WHERE k='active_project_id'")
                    row = cur.fetchone()
                    if row and row[0]:
                        self._active_id = row[0]
            if self._active_id:
                self._current = self._read_project(self._active_id)
                if self._current is None:
                    self._active_id = None
        except Exception as e:
            # PG 不可用时不崩：保持无激活，app 仍能起（只是无数据）
            print(f"[project_store_pg] _load_active 失败(PG 不可用?): {e}")
            self._active_id = None
            self._current = None

    def _save_active(self):
        if getattr(self, "_request_scoped", False):
            return
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """INSERT INTO app_singleton (k, v) VALUES ('active_project_id', %s)
                       ON CONFLICT (k) DO UPDATE SET v = EXCLUDED.v""",
                    (self._active_id,),
                )

    def get_runtime_setting(self, key):
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute("SELECT v FROM app_singleton WHERE k = %s", (str(key),))
                row = cur.fetchone()
        if not row or not row[0]:
            return None
        try:
            return json.loads(row[0])
        except (TypeError, ValueError):
            return None

    def set_runtime_setting(self, key, value):
        encoded = json.dumps(value, ensure_ascii=False, separators=(",", ":"))
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """INSERT INTO app_singleton (k, v) VALUES (%s, %s)
                       ON CONFLICT (k) DO UPDATE SET v = EXCLUDED.v""",
                    (str(key), encoded),
                )

    # ── 读单个项目：从分表重组成内存 dict ────────────────────
    def _read_project(self, pid, connection=None):
        with (nullcontext(connection) if connection is not None else pg.get_conn()) as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT id, name, created_at, dataset, calibration, spatial_profile,
                              components, instance_roster, frames, schema_version,
                              scene_interactions, media_policy, web_interactions
                       FROM project WHERE id = %s AND deleted_at IS NULL""",
                    (pid,),
                )
                row = cur.fetchone()
                if not row:
                    return None
                proj = {
                    "schema_version": row[9],
                    "id": row[0],
                    "name": row[1],
                    "created_at": row[2],
                    "dataset": row[3],
                    "calibration": row[4],
                    "spatial_profile": row[5],
                    "components": row[6] or {},
                    "instance_roster": row[7] or [],
                    "frames": row[8] or [],
                    "scene_interactions": row[10] or _default_scene_interactions(),
                    "media_policy": row[11] or _default_media_policy(),
                    "web_interactions": row[12] or _default_web_interactions(),
                    "zones": {},
                    "object_types": {},
                    "instances": {},
                }
                cur.execute(
                    "SELECT rid, data FROM object_type WHERE project_id = %s AND deleted_at IS NULL",
                    (pid,),
                )
                for rid, data in cur.fetchall():
                    proj["object_types"][rid] = data or {}

                cur.execute(
                    """SELECT zone_id, name, ue_level, streaming, parent_zone_id, level
                       FROM zone WHERE project_id = %s AND deleted_at IS NULL""",
                    (pid,),
                )
                for zone_id, name, ue_level, streaming, parent_zone_id, level in cur.fetchall():
                    proj["zones"][zone_id] = {
                        "zone_id": zone_id,
                        "name": name or zone_id,
                        "ue_level": ue_level or "",
                        "streaming": streaming or {},
                        "parent_zone_id": parent_zone_id,
                        "level": level or "custom",
                    }

                cur.execute(
                    """SELECT id, object_type_rid, object_type_name, zone_id, component_id,
                              source, ext_guid, display_name, hierarchy_path,
                              source_folder_path, source_asset_path,
                              classification_status, classification_key,
                              status, created_at, last_seen,
                              render_config, raw_state
                       FROM instance WHERE project_id = %s AND deleted_at IS NULL""",
                    (pid,),
                )
                for r in cur.fetchall():
                    rec = {
                        "id": r[0],
                        "object_type_rid": r[1],
                        "object_type_name": r[2],
                        "display_name": r[7] or r[0],
                        "hierarchy_path": _clean_hierarchy_path(r[8], [r[2] or r[1] or "未分类"]),
                        "source_folder_path": r[9] or "",
                        "source_asset_path": r[10] or "",
                        "classification_status": r[11] or "confirmed",
                        "classification_key": r[12] or "",
                        "render_config": r[16] or {},
                        "created_at": r[14],
                        "last_seen": r[15],
                        "status": r[13],
                        "raw_state": r[17] or {},
                    }
                    # 可空的新增/绑定字段，有值才写回（保持记录形状与 JSON 版一致）
                    if r[3] is not None:
                        rec["zone_id"] = r[3]
                    if r[4] is not None:
                        rec["component_id"] = r[4]
                    if r[5] is not None:
                        rec["source"] = r[5]
                    if r[6] is not None:
                        rec["ext_guid"] = r[6]
                    apply_instance_metadata(rec)
                    proj["instances"][r[0]] = rec
                migrate_project_schema(proj)
                return self._ensure_collections(proj)

    # ── 存当前项目：把内存 dict 拆解写回分表（事务原子）────────
    def _save_current(self, connection=None):
        if not self._current:
            return
        proj = self._current
        pid = proj["id"]
        ots = proj.get("object_types") or {}
        insts = proj.get("instances") or {}
        with (nullcontext(connection) if connection is not None else pg.get_conn()) as conn:
            with conn.transaction():
                with conn.cursor() as cur:
                    # 4.8 迁移冻结是数据库状态，不依赖浏览器/进程内 active。
                    # 所有旧版 ProjectStore 写入最终都经过这里，因而在迁移窗口内
                    # 不会把旧内存快照重新写回 PostgreSQL。
                    cur.execute(
                        """SELECT ms.migration_id
                             FROM migration_scope ms
                             JOIN migration_batch mb ON mb.migration_id = ms.migration_id
                            WHERE ms.project_id = %s
                              AND mb.status IN ('frozen', 'running', 'rolling_back')
                            LIMIT 1""",
                        (pid,),
                    )
                    frozen = cur.fetchone()
                    if frozen:
                        raise ProjectMigrationFrozenError(pid, frozen[0])
                    # 1) 项目行（低频嵌套块直接 JSONB）
                    cur.execute(
                        """INSERT INTO project
                             (id, name, created_at, dataset, calibration, spatial_profile,
                               schema_version, scene_interactions, media_policy, web_interactions,
                               components, instance_roster, frames, deleted_at)
                           VALUES (%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s, NULL)
                           ON CONFLICT (id) DO UPDATE SET
                             name=EXCLUDED.name, created_at=EXCLUDED.created_at,
                             dataset=EXCLUDED.dataset, calibration=EXCLUDED.calibration,
                             spatial_profile=EXCLUDED.spatial_profile,
                             schema_version=EXCLUDED.schema_version,
                             scene_interactions=EXCLUDED.scene_interactions,
                             media_policy=EXCLUDED.media_policy,
                             web_interactions=EXCLUDED.web_interactions,
                             components=EXCLUDED.components,
                             instance_roster=EXCLUDED.instance_roster,
                             frames=EXCLUDED.frames, deleted_at=NULL""",
                        (
                            pid, proj.get("name"), proj.get("created_at"),
                            Jsonb(proj.get("dataset")), Jsonb(proj.get("calibration")),
                            Jsonb(proj.get("spatial_profile")),
                            proj.get("schema_version", CURRENT_SCHEMA_VERSION),
                            Jsonb(proj.get("scene_interactions") or _default_scene_interactions()),
                            Jsonb(proj.get("media_policy") or _default_media_policy()),
                            Jsonb(proj.get("web_interactions") or _default_web_interactions()),
                            Jsonb(proj.get("components") or {}),
                            Jsonb(proj.get("instance_roster") or []),
                            Jsonb(proj.get("frames") or []),
                        ),
                    )

                    # Explicit Zone catalog. Instance zone_id remains the leaf binding.
                    cur.execute("DELETE FROM zone WHERE project_id = %s", (pid,))
                    for zone_id, zone in (proj.get("zones") or {}).items():
                        zone = zone or {}
                        cur.execute(
                            """INSERT INTO zone
                                 (project_id, zone_id, name, ue_level, streaming,
                                  parent_zone_id, level, deleted_at)
                               VALUES (%s,%s,%s,%s,%s,%s,%s,NULL)""",
                            (
                                pid, zone_id, zone.get("name") or zone_id,
                                zone.get("ue_level") or "", Jsonb(zone.get("streaming") or {}),
                                zone.get("parent_zone_id"), zone.get("level") or "custom",
                            ),
                        )

                    # 2) 本体：整表替换（set_object_types 语义即整体替换，量小）
                    cur.execute("DELETE FROM object_type WHERE project_id = %s", (pid,))
                    for rid, rec in ots.items():
                        rec = rec or {}
                        cur.execute(
                            """INSERT INTO object_type (project_id, rid, name, source, data)
                               VALUES (%s,%s,%s,%s,%s)""",
                            (pid, rid, rec.get("name"), rec.get("source"), Jsonb(rec)),
                        )

                    # 3) 实例：present upsert。
                    # 注意：普通项目保存可能只是在保存 components / frames / dataset，
                    # 不应把内存中暂时缺席的实例视为删除。明确删除语义由
                    # remove / clear_instances / mint_instances 覆盖实现。
                    for iid, rec in insts.items():
                        cur.execute(
                            """INSERT INTO instance
                                 (project_id, id, object_type_rid, object_type_name, zone_id,
                                  component_id, source, ext_guid,
                                  display_name, hierarchy_path, source_folder_path, source_asset_path,
                                  classification_status, classification_key,
                                  status, created_at, last_seen,
                                  render_config, raw_state, deleted_at)
                               VALUES (%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s, NULL)
                               ON CONFLICT (project_id, id) DO UPDATE SET
                                 object_type_rid=EXCLUDED.object_type_rid,
                                 object_type_name=EXCLUDED.object_type_name,
                                 zone_id=EXCLUDED.zone_id, component_id=EXCLUDED.component_id,
                                 source=EXCLUDED.source, ext_guid=EXCLUDED.ext_guid,
                                 display_name=EXCLUDED.display_name,
                                 hierarchy_path=EXCLUDED.hierarchy_path,
                                 source_folder_path=EXCLUDED.source_folder_path,
                                 source_asset_path=EXCLUDED.source_asset_path,
                                 classification_status=EXCLUDED.classification_status,
                                 classification_key=EXCLUDED.classification_key,
                                 status=EXCLUDED.status, created_at=EXCLUDED.created_at,
                                 last_seen=EXCLUDED.last_seen,
                                 render_config=EXCLUDED.render_config,
                                 raw_state=EXCLUDED.raw_state, deleted_at=NULL""",
                            (
                                pid, iid, rec.get("object_type_rid"), rec.get("object_type_name"),
                                rec.get("zone_id"), rec.get("component_id"),
                                rec.get("source", "ontotwin"), rec.get("ext_guid"),
                                rec.get("display_name") or iid,
                                Jsonb(_clean_hierarchy_path(
                                    rec.get("hierarchy_path"),
                                    [rec.get("object_type_name") or rec.get("object_type_rid") or "未分类"],
                                )),
                                rec.get("source_folder_path") or "",
                                rec.get("source_asset_path") or "",
                                rec.get("classification_status") or "confirmed",
                                rec.get("classification_key") or "",
                                rec.get("status", "online"), rec.get("created_at"),
                                rec.get("last_seen"),
                                Jsonb(rec.get("render_config") or {}),
                                Jsonb(rec.get("raw_state") or {}),
                            ),
                        )

                    # The in-memory project is a complete snapshot. When an
                    # offline edit removes an instance, it disappears from
                    # ``insts`` and therefore receives no upsert above. Keep
                    # the relational table in the same state by soft-deleting
                    # rows that are absent from the snapshot. Without this
                    # convergence step, a delete/replace operation appears to
                    # succeed in memory but the old model is returned again on
                    # the next project reload.
                    if insts:
                        cur.execute(
                            """UPDATE instance SET deleted_at = COALESCE(deleted_at, now())
                               WHERE project_id = %s AND deleted_at IS NULL
                                 AND id <> ALL(%s)""",
                            (pid, list(insts.keys())),
                        )
                    else:
                        cur.execute(
                            """UPDATE instance SET deleted_at = COALESCE(deleted_at, now())
                               WHERE project_id = %s AND deleted_at IS NULL""",
                            (pid,),
                        )
        self._dirty = False

    def _trashed_instances(self, pid, connection=None):
        with (nullcontext(connection) if connection is not None else pg.get_conn()) as conn, conn.cursor() as cur:
            cur.execute("""SELECT id, display_name, object_type_rid, render_config
                           FROM instance WHERE project_id=%s AND deleted_at IS NOT NULL""", (pid,))
            return {iid: {"display_name": name, "object_type_rid": rid, "render_config": config or {}}
                    for iid, name, rid, config in cur.fetchall()}

    def edit_runtime_objects(self, pid, action, ids, destination, update):
        """Apply row identity/trash changes under the same lock as roster changes."""
        with self._lock, pg.get_conn() as conn, conn.transaction():
            with conn.cursor() as cur:
                cur.execute("SELECT id FROM project WHERE id=%s AND deleted_at IS NULL FOR UPDATE", (pid,))
                if not cur.fetchone():
                    raise ValueError("项目不存在")
                _guard_project_mutation(cur, pid)
                project = self._read_project(pid, conn)
                result = update(project, self._trashed_instances(pid, conn))
                if action == "restore":
                    cur.execute("UPDATE instance SET deleted_at=NULL WHERE project_id=%s AND id=ANY(%s)", (pid, ids))
                elif action == "delete":
                    cur.execute("""UPDATE instance SET deleted_at=now() WHERE project_id=%s
                                   AND id=ANY(%s) AND deleted_at IS NULL""", (pid, ids))
                else:
                    cur.execute("UPDATE instance SET id=%s WHERE project_id=%s AND id=%s", (destination, pid, ids[0]))
                    previous = self._current
                    try:
                        self._current = project
                        self._save_current(conn)
                    finally:
                        self._current = previous
            return result

    def transact_project(self, pid, updater, *, include_trash=False):
        """Read-modify-write on one connection/row lock, never resurrect a deleted project."""
        with self._lock:
            previous, dirty_before = self._current, self._dirty
            try:
                with pg.get_conn() as conn, conn.transaction():
                    with conn.cursor() as cur:
                        cur.execute('SELECT id FROM project WHERE id=%s AND deleted_at IS NULL FOR UPDATE', (pid,))
                        if cur.fetchone() is None:
                            raise ValueError(f'project not found: {pid}')
                    # Read under the row lock: request-scoped snapshots may predate another commit.
                    project = self._read_project(pid, conn)
                    working = copy.deepcopy(project)
                    if include_trash:
                        deleted = self._trashed_instances(pid, conn)
                        result = updater(working, deleted)
                    else:
                        result = updater(working)
                    self._current = working
                    self._save_current(conn)
            except Exception:
                self._current, self._dirty = previous, dirty_before
                raise
            finally:
                if self._active_id != pid:
                    self._current, self._dirty = previous, dirty_before
            return result

    def transact_projects(self, pids, updater):
        """Read-modify-write several projects in ONE transaction (OPT-16).

        Rows are locked in id order so two callers never deadlock; the updater
        gets ``{pid: working_copy}`` and either every project is saved or none.
        """
        pids = sorted({str(pid) for pid in pids if pid})
        with self._lock:
            previous, dirty_before = self._current, self._dirty
            workings = {}
            try:
                with pg.get_conn() as conn, conn.transaction():
                    with conn.cursor() as cur:
                        cur.execute(
                            'SELECT id FROM project WHERE id = ANY(%s) AND deleted_at IS NULL ORDER BY id FOR UPDATE',
                            (pids,),
                        )
                        found = {row[0] for row in cur.fetchall()}
                    missing = [pid for pid in pids if pid not in found]
                    if missing:
                        raise ValueError(f'project not found: {missing[0]}')
                    for pid in pids:
                        workings[pid] = copy.deepcopy(self._read_project(pid, conn))
                    result = updater(workings)
                    for pid in pids:
                        self._current = workings[pid]
                        self._save_current(conn)
            except Exception:
                self._current, self._dirty = previous, dirty_before
                raise
            self._current, self._dirty = previous, dirty_before
            if self._active_id in workings:
                self._current = workings[self._active_id]
            return result

    def _soft_delete_absent_instances(self):
        """按当前内存实例集合收敛 PG 实例表。仅用于明确的删除/重铸造操作。"""
        if not self._current:
            return
        pid = self._current["id"]
        present_ids = list((self._current.get("instances") or {}).keys())
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                if present_ids:
                    cur.execute(
                        """UPDATE instance SET deleted_at = now()
                           WHERE project_id = %s AND deleted_at IS NULL
                             AND id <> ALL(%s)""",
                        (pid, present_ids),
                    )
                else:
                    cur.execute(
                        "UPDATE instance SET deleted_at = now() WHERE project_id = %s AND deleted_at IS NULL",
                        (pid,),
                    )

    def remove(self, instance_id, expected_project_id=None):
        inst = super().remove(instance_id, expected_project_id=expected_project_id)
        if inst is not None and self._current:
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    cur.execute(
                        "UPDATE instance SET deleted_at = now() WHERE project_id = %s AND id = %s",
                        (self._current["id"], instance_id),
                    )
        return inst

    def clear_instances(self):
        with self._lock:
            if self._current:
                self._current["instances"] = {}
                self._save_current()
                self._soft_delete_absent_instances()

    # ── 回收站（走 PG 的 deleted_at 软删除，不用文件 trash） ─────────
    # 聚合窗口：同项目下 deleted_at 相差 ≤ 该秒数视为一次批量删除
    _TRASH_BATCH_WINDOW_SEC = 5

    def list_trash(self):
        items = []
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                # 已删项目
                cur.execute("""
                    SELECT p.id, p.name, p.deleted_at,
                           (SELECT count(*) FROM instance i
                              WHERE i.project_id = p.id AND i.deleted_at IS NULL)
                    FROM project p
                    WHERE p.deleted_at IS NOT NULL
                    ORDER BY p.deleted_at DESC
                """)
                for pid, name, dt, inst_count in cur.fetchall():
                    items.append({
                        "id": f"pg:prj:{pid}",
                        "kind": "project",
                        "deleted_at": dt.strftime("%Y-%m-%d %H:%M:%S") if dt else "",
                        "deleted_at_ts": int(dt.timestamp()) if dt else 0,
                        "project_id": pid,
                        "instance_id": None,
                        "name": name or pid,
                        "instance_count": inst_count,
                        "note": "",
                    })
                # 已删实例：按 (project_id, deleted_at ASC) 拿；同项目相邻 ≤ 窗口秒的聚合为 scene 批次
                cur.execute("""
                    SELECT i.project_id, i.id, i.display_name, i.deleted_at, p.name
                    FROM instance i
                    LEFT JOIN project p ON p.id = i.project_id
                    WHERE i.deleted_at IS NOT NULL
                    ORDER BY i.project_id, i.deleted_at ASC
                """)
                rows = cur.fetchall()

        cluster = None  # {pid, pname, start_ts, end_ts, rows}
        for pid, iid, disp, dt, pname in rows:
            ts = dt.timestamp() if dt else 0.0
            if cluster and cluster["pid"] == pid and (ts - cluster["end_ts"]) <= self._TRASH_BATCH_WINDOW_SEC:
                cluster["end_ts"] = ts
                cluster["rows"].append((iid, disp, dt))
            else:
                if cluster:
                    items.append(self._flush_trash_cluster(cluster))
                cluster = {"pid": pid, "pname": pname, "start_ts": ts, "end_ts": ts,
                           "rows": [(iid, disp, dt)]}
        if cluster:
            items.append(self._flush_trash_cluster(cluster))

        items.sort(key=lambda x: x.get("deleted_at_ts", 0), reverse=True)
        return items

    def _flush_trash_cluster(self, cluster):
        rows = cluster["rows"]
        pid = cluster["pid"]
        pname = cluster.get("pname") or ""
        if len(rows) == 1:
            iid, disp, dt = rows[0]
            return {
                "id": f"pg:inst:{pid}:{iid}",
                "kind": "instance",
                "deleted_at": dt.strftime("%Y-%m-%d %H:%M:%S") if dt else "",
                "deleted_at_ts": int(dt.timestamp()) if dt else 0,
                "project_id": pid,
                "instance_id": iid,
                "name": disp or iid,
                "note": pname,
            }
        earliest = min(r[2] for r in rows)
        latest = max(r[2] for r in rows)
        # 微秒精度：避免"同一秒内新发生的删除被 restore/delete 一起误伤"
        start_us = int(earliest.timestamp() * 1_000_000)
        end_us = int(latest.timestamp() * 1_000_000)
        return {
            "id": f"pg:batch:{pid}:{start_us}:{end_us}",
            "kind": "scene",
            "deleted_at": latest.strftime("%Y-%m-%d %H:%M:%S") if latest else "",
            "deleted_at_ts": int(latest.timestamp()) if latest else 0,
            "project_id": pid,
            "instance_id": None,
            "name": f"批量清空（{len(rows)} 项）",
            "instance_count": len(rows),
            "note": pname,
        }

    def _parse_pg_tid(self, tid):
        """解析 PG trash id：
          pg:prj:<pid>                    -> ('project', {pid})
          pg:inst:<pid>:<iid>             -> ('instance', {pid, iid})
          pg:batch:<pid>:<start>:<end>    -> ('batch',    {pid, start, end}) 秒级 int
        项目 id 与实例 id 都不含 ':' —— 已确认现存命名规则。
        """
        parts = str(tid or "").split(":")
        if len(parts) < 3 or parts[0] != "pg":
            return None, {}
        kind = parts[1]
        if kind == "prj" and len(parts) == 3:
            return "project", {"pid": parts[2]}
        if kind == "inst" and len(parts) == 4:
            return "instance", {"pid": parts[2], "iid": parts[3]}
        if kind == "batch" and len(parts) == 5:
            try:
                return "batch", {"pid": parts[2], "start": int(parts[3]), "end": int(parts[4])}
            except ValueError:
                return None, {}
        return None, {}

    def restore_trash(self, tid):
        kind, data = self._parse_pg_tid(tid)
        if kind is None:
            # 兜底：走文件 trash（PG 一般不产生，容错）
            return super().restore_trash(tid)
        if kind == "project":
            pid = data["pid"]
            with pg.get_conn() as conn:
                with conn.transaction():
                    with conn.cursor() as cur:
                        _guard_project_mutation(cur, pid)
                        cur.execute(
                            "UPDATE project SET deleted_at = NULL WHERE id = %s AND deleted_at IS NOT NULL RETURNING id",
                            (pid,),
                        )
                        if cur.fetchone() is None:
                            raise ValueError("not_found")
                        cur.execute(
                            """SELECT binding_id, ue_project_id, scene_id
                                 FROM project_scene_binding
                                WHERE project_id = %s AND status = 'trashed'
                                ORDER BY updated_at DESC LIMIT 1 FOR UPDATE""",
                            (pid,),
                        )
                        trashed_binding = cur.fetchone()
                        if trashed_binding:
                            binding_id, ue_project_id, scene_id = trashed_binding
                            cur.execute(
                                """SELECT 1 FROM project_scene_binding
                                    WHERE ue_project_id = %s AND scene_id = %s AND status = 'active'
                                    FOR UPDATE""",
                                (ue_project_id, scene_id),
                            )
                            if cur.fetchone() is None:
                                cur.execute(
                                    """UPDATE project_scene_binding
                                          SET status = 'active', updated_at = now(), revision = revision + 1
                                        WHERE binding_id = %s""",
                                    (binding_id,),
                                )
                            else:
                                cur.execute(
                                    """UPDATE project_scene_binding
                                          SET status = 'replaced', updated_at = now()
                                        WHERE binding_id = %s""",
                                    (binding_id,),
                                )
                                cur.execute(
                                    """UPDATE project
                                          SET dataset = jsonb_set(
                                                  jsonb_set(dataset, '{bound_ue_project_id}', '""'::jsonb),
                                                  '{bound_ue_project_name}', '""'::jsonb)
                                        WHERE id = %s AND jsonb_typeof(dataset) = 'object'""",
                                    (pid,),
                                )
            return "project", pid
        if kind == "instance":
            pid, iid = data["pid"], data["iid"]
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    _guard_project_mutation(cur, pid)
                    cur.execute(
                        "UPDATE instance SET deleted_at = NULL WHERE project_id = %s AND id = %s AND deleted_at IS NOT NULL RETURNING id",
                        (pid, iid),
                    )
                    if cur.fetchone() is None:
                        raise ValueError("not_found")
            with self._lock:
                if self._active_id == pid:
                    self._current = self._read_project(pid)
            return "instance", iid
        if kind == "batch":
            pid, st_us, et_us = data["pid"], data["start"], data["end"]
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    _guard_project_mutation(cur, pid)
                    # 微秒精度：st/et 已是微秒整数，除 1e6 得秒（含小数）
                    cur.execute(
                        """UPDATE instance SET deleted_at = NULL
                           WHERE project_id = %s
                             AND deleted_at IS NOT NULL
                             AND deleted_at BETWEEN to_timestamp(%s) AND to_timestamp(%s)
                           RETURNING id""",
                        (pid, st_us / 1_000_000, et_us / 1_000_000),
                    )
                    restored = [r[0] for r in cur.fetchall()]
            if not restored:
                raise ValueError("not_found")
            with self._lock:
                if self._active_id == pid:
                    self._current = self._read_project(pid)
            return "scene", pid
        raise ValueError(f"unknown_kind:{kind}")

    def trash_restore_records(self, tid):
        kind, data = self._parse_pg_tid(tid)
        if kind is None:
            return super().trash_restore_records(tid)
        if kind not in ("instance", "batch"):
            return data.get("pid"), []
        with pg.get_conn() as conn, conn.cursor() as cur:
            if kind == "instance":
                cur.execute("""SELECT object_type_rid, render_config FROM instance
                               WHERE project_id = %s AND id = %s AND deleted_at IS NOT NULL""",
                            (data["pid"], data["iid"]))
            else:
                cur.execute("""SELECT object_type_rid, render_config FROM instance
                               WHERE project_id = %s AND deleted_at IS NOT NULL
                                 AND deleted_at BETWEEN to_timestamp(%s) AND to_timestamp(%s)""",
                            (data["pid"], data["start"] / 1_000_000, data["end"] / 1_000_000))
            return data["pid"], [{"object_type_rid": rid, "render_config": config or {}}
                                 for rid, config in cur.fetchall()]

    def delete_trash(self, tid):
        kind, data = self._parse_pg_tid(tid)
        if kind is None:
            return super().delete_trash(tid)
        if kind == "project":
            pid = data["pid"]
            with pg.get_conn() as conn:
                with conn.transaction():
                    with conn.cursor() as cur:
                        _guard_project_mutation(cur, pid)
                        cur.execute(
                            "SELECT id FROM project WHERE id = %s AND deleted_at IS NOT NULL FOR UPDATE",
                            (pid,),
                        )
                        if cur.fetchone() is None:
                            return False
                        cur.execute("UPDATE user_session SET current_project_id = NULL WHERE current_project_id = %s", (pid,))
                        cur.execute("UPDATE ue_connection SET project_id = NULL WHERE project_id = %s", (pid,))
                        cur.execute(
                            """UPDATE audit_event
                                  SET detail = jsonb_set(COALESCE(detail, '{}'::jsonb), '{deleted_project_id}', to_jsonb(project_id)),
                                      project_id = NULL
                                WHERE project_id = %s""",
                            (pid,),
                        )
                        cur.execute("DELETE FROM trash_item WHERE project_id = %s", (pid,))
                        cur.execute(
                            "DELETE FROM project WHERE id = %s AND deleted_at IS NOT NULL RETURNING id",
                            (pid,),
                        )
                        return cur.fetchone() is not None
        if kind == "instance":
            pid, iid = data["pid"], data["iid"]
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    _guard_project_mutation(cur, pid)
                    cur.execute(
                        "DELETE FROM instance WHERE project_id = %s AND id = %s AND deleted_at IS NOT NULL RETURNING id",
                        (pid, iid),
                    )
                    return cur.fetchone() is not None
        if kind == "batch":
            pid, st_us, et_us = data["pid"], data["start"], data["end"]
            with pg.get_conn() as conn:
                with conn.cursor() as cur:
                    _guard_project_mutation(cur, pid)
                    cur.execute(
                        """DELETE FROM instance
                           WHERE project_id = %s
                             AND deleted_at IS NOT NULL
                             AND deleted_at BETWEEN to_timestamp(%s) AND to_timestamp(%s)
                           RETURNING id""",
                        (pid, st_us / 1_000_000, et_us / 1_000_000),
                    )
                    return bool(cur.rowcount)
        return False

    def purge_trash(self):
        n = 0
        with pg.get_conn() as conn:
            with conn.transaction():
                with conn.cursor() as cur:
                    cur.execute("SELECT DISTINCT p.id FROM project p LEFT JOIN instance i ON i.project_id=p.id WHERE p.deleted_at IS NOT NULL OR i.deleted_at IS NOT NULL")
                    for (pid,) in cur.fetchall():
                        _guard_project_mutation(cur, pid)
                    cur.execute("DELETE FROM instance WHERE deleted_at IS NOT NULL")
                    n += cur.rowcount or 0
                    cur.execute("SELECT id FROM project WHERE deleted_at IS NOT NULL FOR UPDATE")
                    deleted_pids = [r[0] for r in cur.fetchall()]
                    if deleted_pids:
                        cur.execute("UPDATE user_session SET current_project_id = NULL WHERE current_project_id = ANY(%s)", (deleted_pids,))
                        cur.execute("UPDATE ue_connection SET project_id = NULL WHERE project_id = ANY(%s)", (deleted_pids,))
                        cur.execute(
                            """UPDATE audit_event
                                  SET detail = jsonb_set(COALESCE(detail, '{}'::jsonb), '{deleted_project_id}', to_jsonb(project_id)),
                                      project_id = NULL
                                WHERE project_id = ANY(%s)""",
                            (deleted_pids,),
                        )
                        cur.execute("DELETE FROM trash_item WHERE project_id = ANY(%s)", (deleted_pids,))
                    cur.execute("DELETE FROM project WHERE deleted_at IS NOT NULL")
                    n += cur.rowcount or 0
        return n

    def mint_instances(self, dry_run=False, expected_project_id=None):
        return super().mint_instances(dry_run=dry_run, expected_project_id=expected_project_id)

    # ── 项目列举 / 数据集 ────────────────────────────────────
    def list_projects(self):
        out = []
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT p.id, p.name, p.created_at, p.dataset, p.schema_version,
                              (SELECT count(*) FROM object_type o
                                 WHERE o.project_id = p.id AND o.deleted_at IS NULL AND COALESCE(o.rid, '') <> 'ontotwin.placed_light'),
                              (SELECT count(*) FROM instance i
                                 WHERE i.project_id = p.id AND i.deleted_at IS NULL AND COALESCE(i.object_type_rid, '') NOT IN ('ontotwin.scene_object', 'ontotwin.placed_light')),
                              (SELECT count(DISTINCT i.zone_id) FROM instance i
                                 WHERE i.project_id = p.id AND i.deleted_at IS NULL AND i.zone_id IS NOT NULL AND COALESCE(i.object_type_rid, '') NOT IN ('ontotwin.scene_object', 'ontotwin.placed_light')),
                              (SELECT count(*) FROM instance i
                                 WHERE i.project_id = p.id AND i.deleted_at IS NULL AND i.zone_id IS NULL AND COALESCE(i.object_type_rid, '') NOT IN ('ontotwin.scene_object', 'ontotwin.placed_light'))
                       FROM project p WHERE p.deleted_at IS NULL""",
                )
                for pid, name, created, dataset, schema_version, tc, ic, zc, unzoned in cur.fetchall():
                    ds = dataset or {}
                    out.append({
                        "id": pid, "name": name, "created_at": created,
                        "schema_version": schema_version,
                        "type_count": tc, "instance_count": ic,
                        "zone_count": zc or 0,
                        "unzoned_instance_count": unzoned or 0,
                        "bound_ue_project_id": ds.get("bound_ue_project_id", ""),
                        "bound_ue_project_name": ds.get("bound_ue_project_name", ""),
                        "active": pid == self._active_id,
                    })
        return out

    def all_datasets(self):
        out = []
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT id, name, created_at, dataset
                       FROM project
                       WHERE deleted_at IS NULL"""
                )
                for pid, name, created_at, raw_dataset in cur.fetchall():
                    # 4.8 新建项目可以尚未导入语义图数据；仍返回一个空图
                    # 占位，保证旧业务列表与 /api/v4.8/projects 使用同一
                    # 项目目录，重启后也不会退回只显示 Demo。
                    dataset = _as_graph_dataset(pid, name, created_at, raw_dataset)
                    if not dataset:
                        dataset = {
                            "id": pid,
                            "name": name or pid,
                            "created_at": created_at,
                            "node_count": 0,
                            "link_count": 0,
                            "graph_data": {"nodes": [], "links": [], "categories": []},
                        }
                    out.append(dataset)
        return out

    # ── 新建 / 删除 ──────────────────────────────────────────
    def create_project(self, name, object_types=None, calibration=None,
                       project_id=None, dataset=None):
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
                "components": {},
                "instance_roster": [],
                "calibration": calibration,
                "spatial_profile": _default_spatial_profile(),
                "frames": [],
                "scene_interactions": _default_scene_interactions(),
                "media_policy": _default_media_policy(),
                "web_interactions": _default_web_interactions(),
                "zones": {},
            }
            self._current = proj
            self._active_id = pid
            self._save_current()
            self._save_active()
            return proj

    def delete_project(self, pid):
        with self._lock:
            with pg.get_conn() as conn:
                with conn.transaction():
                    with conn.cursor() as cur:
                        cur.execute(
                            "SELECT 1 FROM project WHERE id = %s AND deleted_at IS NULL FOR UPDATE", (pid,)
                        )
                        existed = cur.fetchone() is not None
                        if existed:
                            _guard_project_mutation(cur, pid)
                            cur.execute(
                                "UPDATE project SET deleted_at = now() WHERE id = %s", (pid,)
                            )
                            cur.execute(
                                """UPDATE project_scene_binding
                                      SET status = 'trashed', updated_at = now()
                                    WHERE project_id = %s AND status = 'active'""",
                                (pid,),
                            )
            if self._active_id == pid:
                self._active_id = None
                self._current = None
                self._save_active()
            return existed
