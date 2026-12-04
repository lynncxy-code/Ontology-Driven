import os
import time
import math
import copy
import uuid
import hashlib
import mimetypes
import requests as http_requests
from flask import Flask, jsonify, request, send_from_directory, g, redirect
from flask_cors import CORS
from ontology import SharedState
from instance_labels import resolve_label, register_label_routes
from mapping_store import (
    ONTOLOGY_PROPERTIES, INTERFACES, INTERFACE_MAP,
    TRANSFORM_TYPES, MOCK_ASSETS, OBJECT_TYPES,
    InstanceStore, MockInstanceSimulator
)
from presentation_routing import (
    build_presentation,
    profile_from_object_type,
    PRESENTATION_BEHAVIOR_LIBRARIES,
    DEFAULT_PLATFORM_BEHAVIORS,
    DEFAULT_PLATFORM_MODIFIERS,
)
from presentation_catalog import (
    CATALOG_VERSION,
    catalog_payload,
    get_resource as get_presentation_resource,
    list_resources as list_presentation_resources,
    validate_selection as validate_presentation_selection,
)
from ontology_parser import validate_files, parse_ontology_csvs
from writeback import apply_batch_writeback, apply_writeback, runtime_edit_state_hash
from material_writeback import apply_material_writeback
from part_transform_writeback import apply_part_transform_writeback
from ue_project_binding import (
    bind_active_dataset,
    check_request_can_write_active,
    check_request_matches_active,
    discovered_ue_projects,
    request_ue_project,
)
from runtime_placement import SCENERY_NAME, TYPE_RID as SCENERY_RID, register_runtime_placement_routes
from scene_presentation.placed_lights import TYPE_RID as PLACED_LIGHT_RID, snapshot_interfaces as placed_light_interfaces
from scene_presentation.placed_lights_api import check_trash_restore as check_placed_light_trash_restore
from realtime_channel import enrich_instances_with_realtime_channel
from scene_interaction.service import get_runtime_status
from dataset_activation import (
    activate_or_create_project,
    project_dataset_to_object_types,
)
from instance_model_binding.service import resolve_effective_model
from representation_container.service import resolve_effective_container
from scc_w18_semantic_mapping import decorate_graph as decorate_scc_w18_graph

# ── App Setup ───────────────────────────────────────────────────
# Windows 的 mimetypes 表里没有 woff2，本地字体会被当成 application/octet-stream
# 发出去。浏览器对 @font-face 不强制校验 MIME，能用，但不正确——显式补上。
mimetypes.add_type("font/woff2", ".woff2")
mimetypes.add_type("font/woff", ".woff")

frontend_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', 'frontend'))
app = Flask(__name__, static_folder=frontend_dir, static_url_path='')

from release_info import register_release_info_routes
register_release_info_routes(app)   # /release-info.json and UE plugin versions
app.json.ensure_ascii = False  # 中文字符不转义为 \uXXXX，便于 2.9.2 调试（Flask 2.2+ 用法）
CORS(app)

# ── ArtStudio 资产库配置（3.3.2：新库 + 环境变量可回滚）────────────
ARTSTUDIO_BASE_URL = os.environ.get(
    "ARTSTUDIO_BASE_URL", "https://artstudio.digioasis.tech/api"
).rstrip("/")
# 5 秒太贴脸：现场实测 ArtStudio 详情接口中位 0.39s，但偶发尖峰到 4.19s，
# 一抖就超时。超时的后果不是慢，是 UE 那边直接拿 404 → 换模型显示成占位立方体，
# 而且失败是静默的（UE 只打日志，Web 端只知道"配置已保存"）。
# 这是外网调用的上限保护，不是性能目标，放宽到 20s。
ARTSTUDIO_TIMEOUT = float(os.environ.get("ARTSTUDIO_TIMEOUT", "20"))
ARTSTUDIO_TOKEN = os.environ.get("ARTSTUDIO_TOKEN") or None
ARTSTUDIO_UPLOAD_MAX_MB = max(1, int(os.environ.get("ARTSTUDIO_UPLOAD_MAX_MB", "500")))

# 3.3：ArtStudio 运行时同步客户端（详情/版本缓存/下载代理）
import artstudio_client
artstudio_client.configure(
    ARTSTUDIO_BASE_URL, ARTSTUDIO_TOKEN, ARTSTUDIO_TIMEOUT,
    models_dir=os.environ.get("MODELS_DIR"),   # 仅保留给旧部署；当前绑定链路由 UE 自行缓存
)
import artstudio_auth
artstudio_auth.configure(
    ARTSTUDIO_BASE_URL,
    ARTSTUDIO_TIMEOUT,
    session_path=os.environ.get("ARTSTUDIO_SESSION_FILE"),
)

@app.after_request
def add_header(response):
    response.headers['Cache-Control'] = 'no-cache, no-store, must-revalidate, max-age=0'
    response.headers['Pragma'] = 'no-cache'
    response.headers['Expires'] = '0'
    # 4.8：业务页复用同一上下文桥。登录页本身不注入，避免登录前
    # 发起无意义的身份请求；iframe 业务页也必须注入桥接脚本，
    # 只是由脚本自己隐藏头像菜单，不能在服务端跳过项目上下文注入。
    if (
        response.status_code == 200
        and response.mimetype == 'text/html'
        and request.path != '/account'
    ):
        response.direct_passthrough = False
        html = response.get_data(as_text=True)
        # 不使用 defer：旧业务页的 body 内联脚本可能在解析阶段立即发起
        # 第一个 /api/v2 请求，桥必须先于这些脚本安装 fetch 包装器。
        # session_reauth.js（OPT-04 登录过期原地重新登录）必须在上下文桥之前加载。
        marker = '<link rel="stylesheet" href="/account_context.css"><script src="/session_reauth.js"></script><script src="/account_context.js"></script>'
        if marker not in html:
            html = html.replace('</head>', marker + '</head>')
            response.set_data(html)
            response.headers.pop('Content-Length', None)
    return response

# ── Global State ────────────────────────────────────────────────
# 旧版 1.x 状态（兼容）
states = {
    "vehicle_01": SharedState(),
    "equipment_01": SharedState(),
    "tooling_01": SharedState()
}
# 2.9.4 重构：统一项目存储（取代 InstanceStore）。
# 实例归属"当前激活项目"，与数据集/类型表一起持久化、一起加载、一起删——单一事实来源。
from project_store import ProjectStore, ProjectMismatch
from project_store_pg import ProjectMigrationFrozenError
from floor_profile_service import FloorProfileError, FloorProfileService
from scoped_project_store import ScopedProjectStore, project_view
_project_store_base = ProjectStore()
project_store = ScopedProjectStore(_project_store_base)
instance_store = project_store          # 向后兼容别名：实例操作接口一致


@app.errorhandler(ProjectMigrationFrozenError)
def migration_frozen_error(exc):
    """Turn the database freeze guard into a recoverable product response."""
    return jsonify({
        "error": "project_migration_frozen",
        "message": "项目正在迁移冻结，暂不能保存；请等待迁移完成后重试",
        "project_id": exc.project_id,
        "migration_id": exc.migration_id,
    }), 409

# OntoTwin 4.8：组织、账号、显式项目上下文和 UE 场景级绑定。
# 模块独立注册，保持旧版 /api 路由和旧版激活态兼容；4.8 页面/UE 使用
# /api/v4.8/*，不把浏览器会话的项目选择写入 app_singleton。
from tenant_api import (
    register_tenant_routes,
    legacy_project_scope,
    legacy_project_role,
    legacy_project_ue_allowed,
    validate_legacy_browser_session,
    ApiError,
)
register_tenant_routes(app, project_store)

# OPT-07：UE 高频轮询共用内存中的项目数据，写入后立即作废；ONTOTWIN_PROJECT_READ_CACHE=off 可关闭。
from project_read_cache import register_project_read_cache
project_read_cache = register_project_read_cache(app, project_store)

simulator = None
if os.environ.get("ONTOTWIN_MOCK_SIMULATOR_ENABLED", "false").strip().lower() in {
    "1", "true", "yes", "on"
}:
    simulator = MockInstanceSimulator(project_store)
    simulator.start()

# ObjectType 接口注册表（兼容旧函数名，但请求内改为显式项目视图）。
# 旧代码大量直接读 `_object_types`；这个轻量映射把读取转发到本请求的
# project_store clone，避免两个 UE 场景交替请求时串读全局激活项目。
class _ScopedObjectTypes(dict):
    def _target(self):
        try:
            scoped_pid = getattr(g, "ontotwin_project_id", None)
            if not scoped_pid:
                return self
            store = getattr(g, "ontotwin_project_store", project_store)
        except RuntimeError:
            return self
        try:
            value = store.get_object_types()
            if isinstance(value, dict):
                return value
        except Exception:
            pass
        return self

    def __getitem__(self, key): return self._target()[key] if self._target() is not self else super().__getitem__(key)
    def __iter__(self): return iter(self._target()) if self._target() is not self else super().__iter__()
    def __len__(self): return len(self._target()) if self._target() is not self else super().__len__()
    def __contains__(self, key): return key in self._target() if self._target() is not self else super().__contains__(key)
    def get(self, key, default=None): return self._target().get(key, default) if self._target() is not self else super().get(key, default)
    def keys(self): return self._target().keys() if self._target() is not self else super().keys()
    def items(self): return self._target().items() if self._target() is not self else super().items()
    def values(self): return self._target().values() if self._target() is not self else super().values()


_object_types = _ScopedObjectTypes({k: dict(v) for k, v in OBJECT_TYPES.items()})


def _set_object_types(value):
    """Replace the current request's type view without mutating global state."""
    value = {k: dict(v) for k, v in (value or {}).items()}
    try:
        scoped_store = getattr(g, "ontotwin_project_store", project_store)
        scoped_pid = getattr(g, "ontotwin_project_id", None)
    except RuntimeError:
        scoped_store = project_store
        scoped_pid = None
    store = scoped_store
    if scoped_pid:
        store.set_object_types(value)
    else:
        _object_types.clear()
        _object_types.update(value)


_V2_PROJECTLESS_EXACT = {
    "/api/v2/ontology/datasets", "/api/v2/ue/bind_active_project",
    "/api/v2/ue/binding_status", "/api/v2/ue/discovered", "/api/v2/scenes",
    "/api/v2/coord/preview", "/api/v2/coord/types/scan",
    "/api/v2/coord/types/check_conflicts", "/api/v2/coord/types/check_coverage",
    "/api/v2/cad/parse", "/api/v2/cad/latest", "/api/v2/cad/status",
    "/api/v2/presentation-library/status", "/api/v2/presentation-catalog",
    "/api/v2/presentation-library/catalog", "/api/v2/transforms",
    # 4.7 NEW-14：UE 在未绑定的关卡上也要能查下拉框里各关卡的绑定状态（只读）。
    "/api/v2/scene-presentation/level-statuses",
    # 4.7 OPT-16：UE 下拉框的关卡名单。未绑定的地图上也要能查；
    # 忽略工程里可能残留的旧 project_id（见下面 _PROJECT_ID_IGNORED）。
    "/api/v2/scene-presentation/levels",
    # 预览型数据源读取发生在“我的数据集”尚未选定项目之前；最终发布
    # 仍必须携带显式 project_id。把预检和预览放在项目上下文之外，
    # 避免用户还没创建项目就被旧路由拦成 project_id_required。
    "/api/v2/ontology/import_csv", "/api/v2/ontology/graph_from_registry",
    "/api/v2/ontology/fetch_api",
    "/api/v2/ontology/dataset-packages/preflight",
    "/api/v2/ontology/dataset-packages/import",
}


# UE 资产目录（/api/v2/ue/assets/*）是按「UE 工程 ID」独立落盘的扫描索引
# （backend/data/ue_asset_catalogs/），不属于任何项目的 ProjectStore 数据，
# 而且写入发生在项目绑定之前：TwinSceneManager 上的资产目录组件在 BeginPlay
# 就同步目录，此时还没有 BoundProjectId 可发。若在此要求显式 project_id，
# UE 侧固定收到 400 project_id_required，Web 端也就永远读不到目录。
# 这里只放行「带 UE 身份、且没带 project_id」的请求；一旦 UE 开始上报
# project_id，仍走下面的工程／场景绑定校验，不会跳过 ue_project_mismatch。
_V2_UE_ASSET_PREFIX = "/api/v2/ue/assets/"
# 写入路由自己逐行核对目标数据集的编辑权限（4.7 NEW-14 关卡切换配置页一次保存
# 同一 UE 程序里多个数据集的转场）。守卫只要求对当前数据集有查看权限。
_V2_ROW_AUTHORIZED_WRITES = {"/api/v2/scene-presentation/level-switch"}
# 这些 UE 路由只看 UE 身份，不看请求里带的 project_id：工程里配了旧数据集编号时，
# 未绑定的地图上不会因此被拦成 ue_project_mismatch。
_PROJECT_ID_IGNORED = {"/api/v2/ue/binding_status", "/api/v2/scene-presentation/levels"}


def _explicit_project_id():
    value = request.headers.get("X-OntoTwin-Project-Id")
    value = value or request.args.get("project_id") or request.form.get("project_id")
    if not value:
        body = request.get_json(silent=True)
        if isinstance(body, dict):
            value = body.get("project_id")
    return str(value).strip() if value else ""


@app.before_request
def _bind_explicit_v2_project():
    """Bind every stateful legacy request to its explicit project id.

    Requests without a 4.8 session remain compatible with old unit fixtures;
    once a browser session or UE identity is present, silently falling back to
    ``active_project_id`` is rejected so two tabs/scenes cannot cross-write.
    """
    if not request.path.startswith("/api/v2/"):
        return None
    pid = "" if request.path in _PROJECT_ID_IGNORED else _explicit_project_id()
    session_cookie = request.cookies.get("ontotwin_session") or request.headers.get("X-OntoTwin-Session")
    ue_id = request.headers.get("X-OntoTwin-UE-Project-Id") or ""
    # PostgreSQL is the 4.8 runtime.  The old JSON compatibility path may be
    # used by unit fixtures, but a live PG request must never become anonymous
    # merely because it used a legacy /api/v2 route.  UE calls are identified
    # separately and still require the explicit project/scene binding checks.
    if os.environ.get("ONTOTWIN_STORE", "pg").strip().lower() == "pg":
        if request.path.startswith("/api/v2/trash") and not session_cookie:
            return jsonify({
                "error": "auth_required",
                "message": "请先登录",
            }), 401
        if not session_cookie and not ue_id:
            return jsonify({
                "error": "auth_required",
                "message": "4.8 业务请求必须先登录",
            }), 401
    if os.environ.get("ONTOTWIN_STORE", "pg").strip().lower() == "pg" and session_cookie:
        try:
            validate_legacy_browser_session(ignore_project=request.path.startswith("/api/v2/trash"))
        except ApiError as exc:
            return jsonify({"error": exc.code, "message": exc.message}), exc.status
        except Exception:
            return jsonify({"error": "storage_unavailable", "message": "无法核验登录状态"}), 503
    # Projectless preview/list routes may still opt into a request-scoped
    # project when the browser supplies one.  This keeps the legacy route
    # usable before project creation while making its active view explicit
    # once a 4.8 project has been selected.
    if request.path in _V2_PROJECTLESS_EXACT and not pid:
        return None
    # 回收站一律按当前组织／工厂列出并逐条核对权限（OPT-08），不管请求是否携带项目编号。
    if request.path.startswith("/api/v2/trash"):
        return None
    scene_id = request.headers.get("X-OntoTwin-UE-Scene-Id") or request.args.get("scene_id") or request.args.get("scene") or ""
    if ue_id and not pid and request.path.startswith(_V2_UE_ASSET_PREFIX):
        return None
    if not pid:
        if session_cookie or ue_id:
            return jsonify({
                "error": "project_id_required",
                "message": "4.8 业务请求必须显式携带 project_id",
            }), 400
        return None
    if ue_id and not project_read_cache.ue_allowed(legacy_project_ue_allowed, pid, ue_id, scene_id):
        return jsonify({"error": "ue_project_mismatch", "message": "project_id 与 UE 场景绑定不一致"}), 403
    if session_cookie:
        role = legacy_project_role(pid)
        if role == "none":
            return jsonify({"error": "forbidden", "message": "无权访问该项目"}), 403
        if request.method not in {"GET", "HEAD", "OPTIONS"} and request.path not in _V2_ROW_AUTHORIZED_WRITES:
            # 旧路由也必须遵守项目级 edit 授权；组织 editor 只代表
            # 有资格建项目，不代表可以写入本工厂所有项目。
            write_role = legacy_project_role(pid, minimum="edit")
            if write_role == "none":
                return jsonify({"error": "forbidden", "message": "当前项目没有编辑权限"}), 403
    try:
        g.ontotwin_project_store = project_read_cache.request_view(
            project_store, pid, request.method, request.path)
    except KeyError:
        return jsonify({"error": "project_not_found", "project_id": pid}), 404
    g.ontotwin_project_id = pid
    return None


# ── 页面级登录守门（仅 UX 重定向，数据鉴权仍在 API 层）──────────────
# 未登录访问业务页面（/nexus、/workspace48、/ontology_graph 等）时
# 重定向到 /account，避免把工作台外壳裸出给未登录用户。
_PUBLIC_PAGE_PATHS = {"/", "/account", "/organization", "/release-info.json"}


@app.before_request
def _redirect_unauthenticated_pages():
    if request.method != "GET":
        return None
    path = request.path
    # API 有自己的 401 语义，不在这里重定向。
    if path.startswith("/api/") or path in _PUBLIC_PAGE_PATHS:
        return None
    # 静态资源（assets/vendor 及带扩展名的文件）放行。
    if path.startswith("/assets/") or path.startswith("/vendor/"):
        return None
    leaf = path.rsplit("/", 1)[-1]
    if "." in leaf and not leaf.endswith(".html"):
        return None
    # JSON 兼容模式没有 4.8 登录态，跳过页面守门（保持旧行为）。
    if os.environ.get("ONTOTWIN_STORE", "pg").strip().lower() != "pg":
        return None
    # 只做“有没有登录凭证”的轻量判断；过期/伪造凭证交给 /auth/me 与 API 兜底。
    if not (request.cookies.get("ontotwin_session") or request.headers.get("X-OntoTwin-Session")):
        return redirect("/account")
    return None


# ═══════════════════════════════════════════════════════════════
# 页面路由
# ═══════════════════════════════════════════════════════════════

@app.route('/')
def index():
    return app.send_static_file('index.html')

@app.route('/account')
def serve_account():
    """4.8 登录、初始化及组织／工厂选择入口。"""
    return app.send_static_file('account48.html')

@app.route('/organization')
def serve_organization():
    """兼容原型链接；正式入口仍从头像菜单回到账号页。"""
    return app.send_static_file('account48.html')

@app.route('/nexus')
def serve_nexus():
    return app.send_static_file('nexus48.html')

@app.route('/nexus-legacy')
def serve_nexus_legacy():
    """旧版 Nexus 外壳回退入口；内部业务页面保持同源可用。"""
    return app.send_static_file('nexus.html')

@app.route('/workspace48')
def serve_workspace48():
    """4.8 登录后的真实项目选择工作台；旧 /nexus 保持兼容。"""
    return app.send_static_file('workspace48.html')

@app.route('/presentation_library')
def serve_presentation_library():
    return app.send_static_file('presentation_library.html')

@app.route('/ontology')
def serve_ontology():
    return app.send_static_file('ontology.html')

@app.route('/instance')
def serve_instance():
    return app.send_static_file('instance.html')

@app.route('/interaction')
def serve_interaction():
    return app.send_static_file('interaction.html')

@app.route('/ontology_graph')
def serve_ontology_graph():
    return app.send_static_file('ontology_graph.html')

@app.route('/coming_soon.html')
def serve_coming_soon():
    return app.send_static_file('coming_soon.html')

@app.route('/cad_generator')
def serve_cad_generator():
    return app.send_static_file('cad_generator.html')

@app.route('/coord')
def serve_coord_workbench():
    return app.send_static_file('coord_workbench.html')

@app.route('/floor_pulse')
def serve_floor_pulse():
    return app.send_static_file('floor_pulse.html')

@app.route('/binding')
def serve_binding():
    return app.send_static_file('binding.html')

@app.route('/trash')
def serve_trash():
    return app.send_static_file('trash.html')

# ═══════════════════════════════════════════════════════════════
# PRD 2.9 — 坐标标定工作台 API（无状态）
# ═══════════════════════════════════════════════════════════════

import json as _json
import tempfile
from spatial_assets.cad_parser import parse_cad
from spatial_assets.validators import SpatialFrameValidationError
from coord_transform import (calibrate as coord_calibrate, apply_transform as coord_apply,
                             canonical_to_ue as coord_canon_to_ue, invert_affine as coord_invert,
                             build_ue_matrix as coord_build_ue_matrix, yaw_to_ue as coord_yaw_to_ue)

_MAPPING_FILE = os.path.join(os.path.dirname(__file__), 'block_asset_mapping.json')

@app.route('/api/v2/coord/preview', methods=['POST'])
def coord_preview():
    """DXF 上传解析，返回预览数据（仅 CAD 模式）"""
    if 'file' not in request.files:
        return jsonify({"error": "未检测到上传文件"}), 400
    
    f = request.files['file']
    if not f.filename.lower().endswith('.dxf'):
        return jsonify({"error": "仅支持 .dxf 文件"}), 400
    
    # 写入临时文件供 ezdxf 读取
    tmp = tempfile.NamedTemporaryFile(suffix='.dxf', delete=False)
    try:
        f.save(tmp.name)
        tmp.close()
        result = parse_cad(tmp.name, 'preview')
        if 'error' in result:
            return jsonify(result), 400
        return jsonify(result)
    except SpatialFrameValidationError as exc:
        return jsonify({'error':str(exc),'code':exc.code}), exc.status
    finally:
        try:
            os.unlink(tmp.name)
        except:
            pass


@app.route('/api/v2/coord/types/scan', methods=['POST'])
def coord_types_scan():
    """
    PRD 2.9.2 § 4.4 — 扫描 DXF，返回候选 ObjectType 列表。
    上传 file=<dxf>，返回 { summary, candidates, filtered_log, dxf_encoding }
    """
    if 'file' not in request.files:
        return jsonify({"error": "未检测到上传文件"}), 400

    f = request.files['file']
    if not f.filename.lower().endswith('.dxf'):
        return jsonify({"error": "仅支持 .dxf 文件"}), 400

    # 读 block_asset_mapping.json 用于 preset_asset_id 预填
    mapping = {}
    if os.path.exists(_MAPPING_FILE):
        try:
            with open(_MAPPING_FILE, 'r', encoding='utf-8') as mf:
                mapping = _json.load(mf) or {}
        except Exception:
            mapping = {}

    tmp = tempfile.NamedTemporaryFile(suffix='.dxf', delete=False)
    try:
        f.save(tmp.name)
        tmp.close()
        result = parse_cad(tmp.name, 'types', mapping=mapping)
        return jsonify(result)
    except SpatialFrameValidationError as exc:
        return jsonify({'error':str(exc),'code':exc.code}), exc.status
    except Exception as e:
        return jsonify({"error": f"DXF 解析失败: {str(e)}"}), 500
    finally:
        try:
            os.unlink(tmp.name)
        except:
            pass


def _item_to_node(item, source_file=None):
    """
    把 commit 请求中的一个 item 转为数据集 node 格式（与 _project_dataset_to_object_types 的输入一致）。
    PRD 2.9.2 § 9 — 平铺结构 + source 字段。
    """
    block_name = item.get("block_name") or item.get("rid")
    name = (item.get("name") or block_name or "").strip()
    return {
        "rid": block_name,                      # rid 强制 = block_name
        "name": name or block_name,
        "category": item.get("category") or "Core",
        "description": item.get("description") or (
            f"由 CAD 解析自动创建（来源：{source_file}）" if source_file else ""
        ),
        "color": item.get("color") or "#0891b2",
        "properties": item.get("properties") or [],
        "injected_interfaces": item.get("injected_interfaces") or [
            "I3D_Representable", "I3D_Spatial"
        ],
        "asset_id": (item.get("asset_id") or "").strip() or None,
        "ue_asset_path": (item.get("ue_asset_path") or item.get("asset_id") or "").strip() or None,
        "mock_instances": [],
        "source": f"cad_auto:{source_file}" if source_file else item.get("source"),
        "created_at": time.time(),
    }


def _write_back_asset_mapping(items):
    """把 items 中非空 asset_id 回写至 block_asset_mapping.json。返回写入条数。"""
    existing = {}
    if os.path.exists(_MAPPING_FILE):
        try:
            with open(_MAPPING_FILE, 'r', encoding='utf-8') as f:
                existing = _json.load(f) or {}
        except Exception:
            existing = {}
    n = 0
    for it in items:
        bn = it.get("block_name") or it.get("rid")
        ai = (it.get("asset_id") or "").strip()
        if bn and ai:
            existing[bn] = ai
            n += 1
    if n > 0:
        try:
            with open(_MAPPING_FILE, 'w', encoding='utf-8') as f:
                _json.dump(existing, f, ensure_ascii=False, indent=2)
        except Exception as e:
            print(f"WARN: asset mapping 回写失败: {e}")
    return n


@app.route('/api/v2/coord/types/commit', methods=['POST'])
def coord_types_commit():
    """
    PRD 2.9.2 § 10 — 提交审核结果，发布新数据集或合并到现有数据集。

    Body: {
        "source_file": "新块.dxf",
        "mode": "publish" | "merge",
        "items": [...],
        "publish_options": { "name": "..." },
        "merge_options":   { "target_dataset_id": "..." },
        "conflict_strategy": "skip" | "overwrite",   // merge 模式
        "force": bool                                // 跳过副作用警告
    }
    """
    global _datasets, _active_dataset_id, _object_types

    import datetime
    data = request.json or {}
    mode = data.get("mode", "publish")
    items = data.get("items") or []
    source_file = data.get("source_file") or ""
    force = bool(data.get("force"))

    if not items:
        return jsonify({"error": "items 为空，请至少勾选一项"}), 400

    if mode == "publish":
        return _commit_publish(data, items, source_file, force)
    elif mode == "merge":
        return _commit_merge(data, items, source_file, force)
    else:
        return jsonify({"error": f"未知 mode: {mode}"}), 400


def _commit_publish(data, items, source_file, force):
    """publish 模式：新建数据集 + 默认激活 + 副作用检测。"""
    global _datasets, _active_dataset_id, _object_types
    import datetime

    opts = data.get("publish_options") or {}
    name = (opts.get("name") or "").strip()
    if not name:
        name = f"cad:{source_file or 'untitled'}"

    # 重名检测（漏洞 11）
    existing = [ds for ds in _datasets if ds["name"] == name]
    if existing:
        return jsonify({
            "error": "name_duplicated",
            "message": f"已存在同名数据集: {name}",
            "existing": [{"id": ds["id"], "name": ds["name"]} for ds in existing]
        }), 409

    # 构建 nodes
    nodes = [_item_to_node(it, source_file) for it in items]

    # 副作用预检：若激活新集，当前 _object_types 中"将被全量替换"的 rid 集合
    new_rid_set = {n["rid"] for n in nodes}
    old_rid_set = set(_object_types.keys())
    will_be_lost = old_rid_set - new_rid_set     # 被移除的
    will_be_overwritten = old_rid_set & new_rid_set  # 被覆盖的（但定义可能改了）
    affected_rids = list(will_be_lost) + list(will_be_overwritten)
    dangling = _detect_dangling_refs(affected_rids)
    if dangling and not force:
        return jsonify({
            "status": "pending_warnings",
            "mode": "publish",
            "dataset_name_to_create": name,
            "warnings": {
                "dangling_refs": dangling,
                "summary": f"切换激活数据集会让 {sum(d['instance_count'] for d in dangling)} 个实例的类型引用悬空"
            },
            "hint": "确认后请用 force=true 重新提交"
        })

    # 真正写入
    ds_id = f"ds_{int(datetime.datetime.now().timestamp() * 1000)}"
    while any(d["id"] == ds_id for d in _datasets):
        ds_id = ds_id + "_x"
    new_ds = {
        "id": ds_id,
        "name": name,
        "created_at": datetime.datetime.now().strftime("%Y-%m-%d %H:%M"),
        "node_count": len(nodes),
        "link_count": 0,
        "graph_data": {"nodes": nodes, "links": [], "categories": []}
    }
    _datasets.append(new_ds)
    _set_active_dataset_view(ds_id)
    # A new project must not inherit capability configuration from the project
    # that happened to be active when it was published.
    _set_object_types(_project_dataset_to_object_types(new_ds, existing_types={}))
    # 持久化为一个项目(含类型表+graph),并设为激活 → 后续 coord 投产落入此项目
    project_store.create_project(name, object_types=_object_types,
                                 project_id=ds_id, dataset=new_ds)
    mapping_n = _write_back_asset_mapping(items)

    return jsonify({
        "status": "ok",
        "mode": "publish",
        "dataset_id": ds_id,
        "dataset_name": name,
        "written_count": len(nodes),
        "asset_mapping_updated": mapping_n,
        "active_dataset_id": _active_dataset_view(),
        "hint": "若其他标签页正在浏览语义图谱总览，请手动刷新查看新数据集"
    })


def _commit_merge(data, items, source_file, force):
    """merge 模式：追加/覆盖到目标数据集 + 同名冲突处理 + 副作用预检（仅当 target == active）。"""
    global _datasets, _active_dataset_id, _object_types

    opts = data.get("merge_options") or {}
    target_id = opts.get("target_dataset_id")
    strategy = data.get("conflict_strategy", "skip")  # skip | overwrite
    active_id = globals().get("_active_dataset_view", lambda: _active_dataset_id)()
    if not target_id:
        return jsonify({"error": "merge 模式必须提供 target_dataset_id"}), 400
    if target_id == "demo":
        return jsonify({"error": "Demo 数据集只读，不能合并"}), 400
    # Never mutate the shared dataset object before validation/persistence.
    # Cross-project failures must leave both memory and disk untouched.
    target_project = (project_store.get_active_copy() if target_id == project_store.get_active_id()
                      else project_store.read_project(target_id))
    if not target_project:
        return jsonify({"error": f"找不到数据集: {target_id}"}), 404
    target_ds = copy.deepcopy((target_project or {}).get('dataset'))
    baseline_dataset = copy.deepcopy(target_ds)
    if not target_ds:
        # 4.8 permits project creation before its first ontology/CAD import.
        # Initialize only the graph projection, within the existing transaction.
        existing_nodes = [dict(copy.deepcopy(value), rid=rid)
                          for rid, value in (target_project.get('object_types') or {}).items()]
        target_ds = {'id': target_id, 'name': target_project.get('name') or target_id,
                     'created_at': target_project.get('created_at'),
                     'graph_data': {'nodes': existing_nodes, 'links': [], 'categories': []},
                     'node_count': len(existing_nodes), 'link_count': 0}
    if strategy not in ("skip", "overwrite"):
        return jsonify({"error": f"未知 conflict_strategy: {strategy}"}), 400

    # 构建新 nodes
    new_nodes = [_item_to_node(it, source_file) for it in items]
    new_rid_set = {n["rid"] for n in new_nodes}

    # 找出目标集中已存在的同 rid（冲突）
    target_nodes = (target_ds.get("graph_data") or {}).get("nodes", [])
    existing_rids = {n.get("rid") for n in target_nodes if n.get("rid")}
    collide = new_rid_set & existing_rids

    # 副作用预检：仅当 target == active（合并会刷新 _object_types）
    if target_id == active_id and collide:
        # 被覆盖的 rid 中，被实例引用且 strategy=overwrite 的需要警告
        if strategy == "overwrite":
            dangling = _detect_dangling_refs(list(collide))
            if dangling and not force:
                return jsonify({
                    "status": "pending_warnings",
                    "mode": "merge",
                    "target_dataset_id": target_id,
                    "warnings": {
                        "dangling_refs": dangling,
                        "summary": f"覆盖会影响 {sum(d['instance_count'] for d in dangling)} 个实例引用的类型定义"
                    },
                    "hint": "确认后请用 force=true 重新提交，或改用 conflict_strategy=skip"
                })

    # 真正合并
    skipped = 0
    overwritten = 0
    added = 0
    asset_bindings_applied = 0
    asset_bindings_updated = 0
    final_nodes = list(target_nodes)  # 复制
    by_rid = {n.get("rid"): i for i, n in enumerate(final_nodes) if n.get("rid")}
    for nn in new_nodes:
        rid = nn["rid"]
        incoming_asset_id = str(nn.get("asset_id") or "").strip()
        incoming_ue_asset_path = str(nn.get("ue_asset_path") or incoming_asset_id).strip()
        has_confirmed_asset = bool(incoming_asset_id or incoming_ue_asset_path)
        if rid in by_rid:
            old_node = final_nodes[by_rid[rid]]
            old_asset_id = str((old_node or {}).get("asset_id") or "").strip()
            old_ue_asset_path = str((old_node or {}).get("ue_asset_path") or old_asset_id).strip()
            if strategy == "skip":
                # “保留原有定义”只保留类型结构；用户显式确认的模型绑定是独立修改，
                # 不能随结构冲突一起被丢弃。只补丁两个模型字段，避免覆盖本体属性、
                # 接口和业务语义。
                if has_confirmed_asset:
                    patched = dict(old_node or {})
                    patched["asset_id"] = incoming_asset_id or incoming_ue_asset_path
                    patched["ue_asset_path"] = incoming_ue_asset_path or incoming_asset_id
                    final_nodes[by_rid[rid]] = patched
                    asset_bindings_applied += 1
                    if (old_asset_id, old_ue_asset_path) != (
                        patched["asset_id"], patched["ue_asset_path"]
                    ):
                        asset_bindings_updated += 1
                skipped += 1
            else:  # overwrite
                final_nodes[by_rid[rid]] = nn
                overwritten += 1
                if has_confirmed_asset:
                    asset_bindings_applied += 1
                    if (old_asset_id, old_ue_asset_path) != (
                        incoming_asset_id, incoming_ue_asset_path
                    ):
                        asset_bindings_updated += 1
        else:
            final_nodes.append(nn)
            by_rid[rid] = len(final_nodes) - 1
            added += 1
            if has_confirmed_asset:
                asset_bindings_applied += 1

    target_ds["graph_data"]["nodes"] = final_nodes
    target_ds["node_count"] = len(final_nodes)

    # 若目标是当前激活的，刷新 _object_types 并持久化；
    # 非当前项目也必须写回其项目快照，不能只改进程内 _datasets。
    def persist_merge(working):
        if working.get('dataset') != baseline_dataset:
            raise ValueError('目标类型库已变化，请重新提交并确认')
        working['dataset'] = copy.deepcopy(target_ds)
        working['object_types'] = _project_dataset_to_object_types(
            target_ds, existing_types=working.get('object_types') or {})
        return copy.deepcopy(working['object_types'])
    try:
        with project_store._lock:
            merged_types = project_store.transact_project(target_id, persist_merge)
            # Keep the legacy projection in the same critical section as the
            # durable write, so another merge cannot publish an older snapshot.
            shared_target = next((d for d in _datasets if d['id'] == target_id), None)
            if shared_target is not None:
                shared_target.clear()
                shared_target.update(copy.deepcopy(target_ds))
            else:
                _datasets.append(copy.deepcopy(target_ds))
            if target_id == active_id:
                _set_object_types(merged_types)
    except ValueError as exc:
        return jsonify({'error': 'merge_conflict', 'message': str(exc)}), 409

    mapping_n = _write_back_asset_mapping(items)

    return jsonify({
        "status": "ok",
        "mode": "merge",
        "target_dataset_id": target_id,
        "target_dataset_name": target_ds["name"],
        "added": added,
        "overwritten": overwritten,
        "skipped": skipped,
        "asset_bindings_applied": asset_bindings_applied,
        "asset_bindings_updated": asset_bindings_updated,
        "asset_mapping_updated": mapping_n,
        "active_dataset_id": _active_dataset_view(),
        "hint": "保留原类型结构时，人工确认模型仍会独立写入；若其他标签页正在浏览语义图谱总览，请手动刷新查看更新"
    })


@app.route('/api/v2/coord/types/check_conflicts', methods=['POST'])
def coord_types_check_conflicts():
    """
    PRD 2.9.2 § 8.4 — 给定将要写入的 rid 列表与目标数据集，返回冲突信息。

    Body: {
        "rids": ["SDT-0200-甲-3", "AGV", ...],     # 待写入的 rid 列表
        "mode": "publish" | "merge",
        "target_dataset_id": str   # 仅 merge 模式必填
    }
    Response: {
        "in_target_dataset": [{"rid": ..., "old": {...}}],   # 仅 merge 有意义
        "in_other_datasets": [{"rid": ..., "datasets": [{"id","name"}, ...]}]
    }
    """
    data = request.json or {}
    rids = data.get("rids") or []
    mode = data.get("mode", "publish")
    target_ds_id = data.get("target_dataset_id")

    rid_set = set(rids)
    in_target = []
    in_other = {}  # rid -> [(ds_id, ds_name)]

    for ds in _datasets:
        graph = ds.get("graph_data") or {}
        nodes = graph.get("nodes", []) if graph else []
        # Demo 数据集走 OBJECT_TYPES（其 graph_data=None）
        if ds["id"] == "demo":
            for rid, ot in OBJECT_TYPES.items():
                if rid in rid_set:
                    in_other.setdefault(rid, []).append({"id": ds["id"], "name": ds["name"]})
            continue
        for node in nodes:
            rid = node.get("rid")
            if rid in rid_set:
                if mode == "merge" and ds["id"] == target_ds_id:
                    in_target.append({"rid": rid, "old": node})
                else:
                    in_other.setdefault(rid, []).append({"id": ds["id"], "name": ds["name"]})

    return jsonify({
        "in_target_dataset": in_target,
        "in_other_datasets": [
            {"rid": rid, "datasets": dss} for rid, dss in in_other.items()
        ]
    })


@app.route('/api/v2/coord/types/check_coverage', methods=['POST'])
def coord_types_check_coverage():
    """
    PRD 2.9.2 § 8.3.1 — "跳过此步"按钮的覆盖率检查。
    给定 block_name 列表，返回激活数据集中覆盖了哪些 / 缺失哪些。

    Body: { "block_names": ["SDT-0200-甲-3", ...] }
    Response: { total, covered, missing, missing_samples }
    """
    data = request.json or {}
    names = data.get("block_names") or []
    covered = [n for n in names if n in _object_types]
    missing = [n for n in names if n not in _object_types]
    return jsonify({
        "total": len(names),
        "covered": len(covered),
        "missing": len(missing),
        "missing_samples": missing[:10],
        "active_dataset_id": _active_dataset_view(),
    })


def _derive_instance_id(item, rid):
    """instance_id 推导：优先 attribs.EQUIP_ID；缺失则 <rid>-<6位hash>。"""
    iid = (item.get("instance_id") or "").strip()
    if iid:
        return iid
    attribs = item.get("attribs") or {}
    eq = (attribs.get("EQUIP_ID") or attribs.get("equip_id") or "").strip()
    if eq:
        return eq
    # hash 兜底
    import hashlib
    seed = f"{rid}|{item.get('cad_xy')}|{item.get('rotation')}"
    h = hashlib.md5(seed.encode('utf-8')).hexdigest()[:6]
    return f"{rid}-{h}"


def _find_rid_in_other_datasets(rid):
    """返回该 rid 所在的（非激活）数据集列表，用于三态校验。"""
    hits = []
    for ds in _datasets:
        if ds["id"] == _active_dataset_view():
            continue
        graph = ds.get("graph_data") or {}
        # Demo 走 OBJECT_TYPES 常量
        if ds["id"] == "demo":
            if rid in OBJECT_TYPES:
                hits.append({"id": ds["id"], "name": ds["name"]})
            continue
        nodes = graph.get("nodes", []) if graph else []
        if any(n.get("rid") == rid for n in nodes):
            hits.append({"id": ds["id"], "name": ds["name"]})
    return hits


def _has_real_coord(raw_state):
    """坐标是否已设置（任一非 0 视为已部署）"""
    if not raw_state:
        return False
    for k in ("translation_x", "translation_y", "translation_z"):
        if abs(float(raw_state.get(k) or 0)) > 1e-6:
            return True
    return False


@app.route('/api/v2/coord/spawn_instances', methods=['POST'])
def coord_spawn_instances():
    """
    PRD 2.9.1 — 批量把 CAD/图片实体投入 InstanceStore。

    Body: {
        "source_label": "新块.dxf" | "image:xxx.png",
        "mode": "dxf" | "image",
        "transform_matrix": [[a,b,tx],[c,d,ty]],
        "items": [
            {"block_name": str, "cad_xy": [x,y], "rotation": float,
             "attribs": {"EQUIP_ID": ...}, "instance_id": str (可选, 覆盖推导)}
        ],
        "conflict_strategy": "update_coord" | "skip" | "duplicate",  # 默认 update_coord
        "commit": bool   # false=dry-run，true=真写入
    }
    """
    data = request.json or {}
    items = data.get("items") or []
    matrix = data.get("transform_matrix")
    commit = bool(data.get("commit"))
    mode = data.get("mode", "dxf")
    source_label = data.get("source_label") or ""
    strategy = data.get("conflict_strategy") or "update_coord"
    expected = data.get("expected_project_id")

    if not items:
        return jsonify({"error": "items 为空"}), 400
    if not matrix:
        return jsonify({"error": "缺少 transform_matrix（请先完成标定）"}), 400
    if strategy not in ("update_coord", "skip", "duplicate"):
        return jsonify({"error": f"未知 conflict_strategy: {strategy}"}), 400

    to_create = []
    to_update_coord_only = []
    conflicts = []
    errors = []
    warnings = []

    # 用于本批次内重名检测
    batch_iids = set()
    # 用于 duplicate 模式时的后缀计数
    suffix_counter = {}

    for item in items:
        block_name = (item.get("block_name") or "").strip()
        if not block_name:
            errors.append({"item": item, "reason": "block_name 为空"})
            continue

        # 1) 三态校验
        if block_name not in _object_types:
            other_dss = _find_rid_in_other_datasets(block_name)
            if other_dss:
                errors.append({
                    "block_name": block_name,
                    "reason": "type_not_in_active_dataset",
                    "found_in_datasets": other_dss,
                    "hint": f"该类型存在于数据集 '{other_dss[0]['name']}'，请先激活该数据集"
                })
            else:
                errors.append({
                    "block_name": block_name,
                    "reason": "type_not_found",
                    "found_in_datasets": [],
                    "hint": "请先在 2.9.2 中创建该类型"
                })
            continue

        # 2) 应用变换矩阵
        cad_xy = item.get("cad_xy")
        if not cad_xy or len(cad_xy) < 2:
            errors.append({"block_name": block_name, "reason": "cad_xy 缺失或非法"})
            continue
        try:
            ue_xy = coord_apply(matrix, cad_xy)
        except Exception as e:
            errors.append({"block_name": block_name, "reason": f"变换失败: {e}"})
            continue

        # 3) 推导 instance_id
        iid = _derive_instance_id(item, block_name)

        # 4) 批内重名（自动 -2/-3 后缀）
        original_iid = iid
        if iid in batch_iids:
            n = suffix_counter.get(original_iid, 1) + 1
            while f"{original_iid}-{n}" in batch_iids:
                n += 1
            iid = f"{original_iid}-{n}"
            suffix_counter[original_iid] = n
            warnings.append({
                "block_name": block_name, "original_id": original_iid, "renamed_to": iid,
                "reason": "批内重名已自动重命名"
            })
        batch_iids.add(iid)

        rotation = float(item.get("rotation") or 0.0)
        record = {
            "instance_id": iid,
            "object_type_rid": block_name,
            "translation_x": float(ue_xy[0]),
            "translation_y": float(ue_xy[1]),
            "translation_z": 0.0,
            "rotation_z": rotation,
            "cad_xy": cad_xy,
        }

        # ObjectType.asset_id 缺失警告
        ot = _object_types.get(block_name) or {}
        if not ot.get("asset_id"):
            warnings.append({
                "block_name": block_name, "instance_id": iid,
                "reason": "asset_id 缺失，UE 不会渲染该实例"
            })

        # 5) 与 InstanceStore 现有实例的冲突分类
        existing = instance_store._instances.get(iid)
        if existing is None:
            to_create.append(record)
        else:
            existing_rid = existing.get("object_type_rid")
            if existing_rid != block_name:
                errors.append({
                    "block_name": block_name, "instance_id": iid,
                    "reason": f"instance_id 已被类型 '{existing_rid}' 占用"
                })
                continue
            # 同类型，看坐标是否已设置
            if not _has_real_coord(existing.get("raw_state")):
                # 视为 2.3.1 / MES 注册但未部署 → 补充坐标（非冲突）
                to_update_coord_only.append(record)
            else:
                conflicts.append({**record, "existing": {
                    "translation_x": existing["raw_state"].get("translation_x"),
                    "translation_y": existing["raw_state"].get("translation_y"),
                }})

    # dry-run：返回预览不写
    summary = {
        "total": len(items),
        "to_create": len(to_create),
        "to_update_coord_only": len(to_update_coord_only),
        "conflicts": len(conflicts),
        "errors": len(errors),
        "warnings": len(warnings),
    }
    if not commit:
        return jsonify({
            "status": "dry_run",
            "summary": summary,
            "to_create": to_create,
            "to_update_coord_only": to_update_coord_only,
            "conflicts": conflicts,
            "errors": errors,
            "warnings": warnings,
        })

    # 真写入
    written_create = 0
    written_update = 0
    written_conflict = 0
    skipped_conflict = 0
    dup_records = []

    def _coord_patch(rec):
        return {
            "translation_x": rec["translation_x"],
            "translation_y": rec["translation_y"],
            "translation_z": rec["translation_z"],
            "rotation_z": rec["rotation_z"],
        }

    # expected 非 None 时把它透传给每个写调用，下游在锁内校验激活项目。
    # 逐 item 写非原子：中途切项目会先部分写、后续 item 触发 409（同 M3 writeback）。
    try:
        # 5.1 to_create — 全部 spawn（绑定当前激活数据集为 scene_id，冻结渲染配置）
        for rec in to_create:
            instance_store.spawn(rec["instance_id"], rec["object_type_rid"], {
                "x": rec["translation_x"], "y": rec["translation_y"], "z": rec["translation_z"]
            },            render_config=_build_render_config(rec["object_type_rid"]),
                expected_project_id=expected)
            instance_store.update_raw_state(rec["instance_id"], {"rotation_z": rec["rotation_z"]}, persist=True,
                expected_project_id=expected)
            written_create += 1

        # 5.2 to_update_coord_only — 补充坐标
        for rec in to_update_coord_only:
            instance_store.update_raw_state(rec["instance_id"], _coord_patch(rec), persist=True,
                expected_project_id=expected)
            written_update += 1

        # 5.3 conflicts — 按策略处理
        for rec in conflicts:
            if strategy == "update_coord":
                instance_store.update_raw_state(rec["instance_id"], _coord_patch(rec), persist=True,
                    expected_project_id=expected)
                written_conflict += 1
            elif strategy == "skip":
                skipped_conflict += 1
            elif strategy == "duplicate":
                new_iid = rec["instance_id"]
                n = 2
                while new_iid in instance_store._instances:
                    new_iid = f"{rec['instance_id']}-{n}"; n += 1
                instance_store.spawn(new_iid, rec["object_type_rid"], {
                    "x": rec["translation_x"], "y": rec["translation_y"], "z": rec["translation_z"]
                },                render_config=_build_render_config(rec["object_type_rid"]),
                    expected_project_id=expected)
                instance_store.update_raw_state(new_iid, {"rotation_z": rec["rotation_z"]}, persist=True,
                    expected_project_id=expected)
                dup_records.append({"original_id": rec["instance_id"], "new_id": new_iid})
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409

    return jsonify({
        "status": "ok",
        "summary": {
            **summary,
            "written_create": written_create,
            "written_update": written_update,
            "written_conflict": written_conflict,
            "skipped_conflict": skipped_conflict,
            "duplicated": len(dup_records),
        },
        "duplicated": dup_records,
        "source_label": source_label,
        "mode": mode,
        "hint": "实例已写入 InstanceStore，可在 /instance 页面查看；UE 端将于下次轮询同步显示"
    })


@app.route('/api/v2/coord/save_components', methods=['POST'])
def coord_save_components():
    """
    3.0 — 坐标标定的产物是"构件"（匿名：类型+几何+坐标，无身份证号），
    保存到当前激活项目的 components，供实例绑定台后续绑定身份、铸造实例。
    取代旧的"直接 spawn 实例"。

    Body: {
        "mode": "dxf" | "image",
        "source_label": "xxx.dxf" | "image:xxx.png",
        "transform_matrix": [[a,b,tx],[c,d,ty]],
        "items": [{"block_name", "cad_xy":[x,y], "source_xy":[x,y], "rotation", "attribs":{"EQUIP_ID":...}}]
    }
    重复保存按构件 id 保留已有绑定（bound_instance_id 不丢）。
    """
    import hashlib
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目，请先合并类型库以建立项目"}), 400
    data = request.json or {}
    items = data.get("items") or []
    matrix = data.get("transform_matrix")
    mode = (data.get("mode") or "dxf").strip().lower()
    source_label = (data.get("source_label") or "").strip()
    if mode not in ("dxf", "image"):
        return jsonify({"error": f"未知 mode: {mode}"}), 400
    if not items and not source_label:
        return jsonify({"error": "清空构件时缺少来源标识"}), 400
    if not matrix:
        return jsonify({"error": "缺少 transform_matrix（请先完成标定）"}), 400

    if mode == "dxf":
        from cad_component_update import CadUpdateError, save_cad_components
        try:
            return jsonify(save_cad_components(project_store, data, _build_render_config))
        except CadUpdateError as exc:
            return jsonify({"error": exc.code, "message": str(exc)}), exc.status
        except ProjectMismatch as exc:
            return jsonify({"error": "project changed", "expected": exc.expected,
                            "actual": exc.actual}), 409

    # 3.1/3.2/3.0.2：规范系 = 来源帧坐标 − 规范原点。
    # 每个来源保存自己的 source→UE 矩阵，避免图片源/CAD 源互相覆盖。
    # CAD 仍可更新项目默认 canonical→UE；图片只作为独立空间源写入构件。
    # Task 8：不再三次独立加锁+保存；先在内存中算出 profile/frame/components 三份产物，
    # 末尾用 save_component_bundle 一次持锁、一次保存（原子）。
    import copy
    expected_project_id = data.get("expected_project_id")
    # get_spatial_profile() 返回 live 内部引用；先深拷贝再改，绝不原地改动当前项目
    # live spatial_profile —— 否则 bundle 事务校验失败/回滚时该内存改动无法还原。
    profile = copy.deepcopy(project_store.get_spatial_profile())
    origin = [0.0, 0.0] if mode == "image" else (profile.get("canonical_origin") or [0.0, 0.0])[:2]
    source_to_ue_matrix = _compose_origin(matrix, origin)
    profile_patch = None
    if mode == "dxf":
        profile["ue_transform"]["matrix"] = source_to_ue_matrix
        profile_patch = profile          # 整体替换（对齐 set_spatial_profile）
    requested_frame_id = str(data.get("frame_id") or "").strip()
    frame_id = requested_frame_id or ("frame_image" if mode == "image" else "frame_cad")
    frame_name = "图片平面图" if mode == "image" else "CAD 图纸"
    frame_unit = "px" if mode == "image" else "mm"
    existing_frame = project_store.get_frame(frame_id) if requested_frame_id else None
    frame_patch = None
    if requested_frame_id:
        expected_frame_kind = "image" if mode == "image" else "cad"
        if not existing_frame or existing_frame.get("kind") != expected_frame_kind:
            label = "图片" if mode == "image" else "CAD"
            return jsonify({"error": f"找不到当前{label}对应的项目空间底图"}), 400
        existing_to_ue = existing_frame.get("to_ue") or {}
        existing_matrix = existing_to_ue.get("matrix") if isinstance(existing_to_ue, dict) else existing_to_ue
        if not existing_matrix:
            return jsonify({"error": "当前空间底图尚未保存有效标定"}), 400
        source_to_ue_matrix = existing_matrix if mode == "image" else _compose_origin(existing_matrix, origin)
        frame_name = existing_frame.get("name") or frame_name
        if mode == "dxf":
            profile["ue_transform"]["matrix"] = source_to_ue_matrix
            profile_patch = profile
            if not source_label:
                source_label = ((existing_frame.get("cad") or {}).get("original_name") or frame_name)
    else:
        # 兼容旧图片/CAD 工作流；4.0.1 项目图片 Frame 已由 spatial_assets 模块维护，
        # 保存构件时不得再覆盖其图片身份、锚点、版本或 Z 基准。
        frame_patch = {
            "id": frame_id, "name": frame_name, "kind": mode, "unit": frame_unit,
            "to_canonical": {"method": "anchor", "matrix": [[1, 0, 0], [0, 1, 0], [0, 0, 1]]},
            "to_ue": {"method": "anchor", "matrix": source_to_ue_matrix},
            "floor": 1, "map_code": None,
        }

    configured_floors = {
        int(item.get("floor"))
        for item in (profile.get("floor_table") or [])
        if isinstance(item, dict) and item.get("floor") is not None
    }
    requested_floors = {int(item.get("floor") or 1) for item in items}
    missing_floors = sorted(requested_floors - configured_floors)
    if missing_floors:
        labels = "、".join(f"{floor}F" for floor in missing_floors)
        return jsonify({
            "error": "floor_not_configured",
            "message": f"请先在③标定保存楼层空间配置：{labels}",
            "floors": missing_floors,
        }), 400

    old = project_store.get_components()
    def _source_key(comp):
        comp_mode = comp.get("source_mode")
        if not comp_mode:
            comp_mode = "image" if comp.get("frame_id") == "frame_image" else "dxf"
        return (comp_mode, comp.get("source_label") or "")

    current_source_key = (mode, source_label)
    old_source_ids = {
        cid for cid, comp in old.items()
        if _source_key(comp) == current_source_key
    }
    # 只替换当前来源的构件；保留其他 CAD/图片/历史构件，避免多空间源互相冲掉。
    comps = {
        cid: comp for cid, comp in old.items()
        if _source_key(comp) != current_source_key
    }
    errors = []
    for item in items:
        block_name = (item.get("block_name") or "").strip()
        if not block_name:
            errors.append({"item": item, "reason": "block_name 为空"})
            continue
        if block_name not in _object_types:
            errors.append({"block_name": block_name, "reason": "type_not_in_active_dataset",
                           "hint": "请先在类型审核把该类型合并进当前类型库"})
            continue
        source_xy = item.get("source_xy") or item.get("cad_xy")
        if not source_xy or len(source_xy) < 2:
            errors.append({"block_name": block_name, "reason": "来源坐标缺失或非法"})
            continue
        floor = int(item.get("floor") or 1)
        canonical_xy = [float(source_xy[0]) - float(origin[0]), float(source_xy[1]) - float(origin[1])]
        try:
            ue_xy = coord_apply(source_to_ue_matrix, canonical_xy)
            scale = float(((profile or {}).get("ue_transform") or {}).get("scale_to_cm", 0.1) or 0.1)
            ue = [ue_xy[0], ue_xy[1], round(_floor_zbase_mm(profile, floor) * scale, 2)]
        except Exception as e:
            errors.append({"block_name": block_name, "reason": f"变换失败: {e}"})
            continue
        # 构件 id：按 块名+CAD坐标 取稳定短哈希 → 重存同图纸 id 不漂移，可保留绑定
        key = f"{mode}|{source_label}|{block_name}|{round(float(source_xy[0]),2)}|{round(float(source_xy[1]),2)}"
        cid = "cmp_" + hashlib.md5(key.encode("utf-8")).hexdigest()[:12]
        ot = _object_types.get(block_name) or {}
        comps[cid] = {
            "id": cid,
            "object_type_rid": block_name,
            "type_name": ot.get("name", block_name),
            "frame_id": frame_id,
            "source_mode": mode,
            "source_label": source_label,
            "to_ue_matrix": source_to_ue_matrix,
            "floor": floor,
            "source_xy": [float(source_xy[0]), float(source_xy[1])],   # 留痕：原始源坐标
            "cad_xy": [float(source_xy[0]), float(source_xy[1])],      # 兼容旧字段；图片模式语义为像素坐标
            "canonical_xy": canonical_xy,                         # 3.1：规范坐标（事实来源）
            "canonical_z": _floor_zbase_mm(profile, floor),       # 3.2：规范 Z（默认楼层基准，可微调）
            "ue_xy": [ue[0], ue[1]],                             # 派生缓存
            "ue_z": ue[2],
            "rotation": float(item.get("rotation") or 0.0),
            "attribs": item.get("attribs") or {},
            "asset_path": ot.get("asset_id") or "",
            "render_config": _build_render_config(block_name),
            # 保留已有绑定（按 id 命中旧构件）
            "bound_instance_id": (old.get(cid) or {}).get("bound_instance_id"),
        }
    source_saved = sum(1 for comp in comps.values() if _source_key(comp) == current_source_key)
    removed = len(old_source_ids - set(comps))
    # 一次持锁、一次保存：profile + frame + components 组合事务（原子）。
    try:
        project_store.save_component_bundle(
            expected_project_id=expected_project_id,
            profile_patch=profile_patch,
            frame_patch=frame_patch,
            component_plan={"mode": "publish", "components": comps},
            mode="publish",
        )
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({
        "status": "ok",
        "saved": len(comps),
        "source_saved": source_saved,
        "removed": removed,
        "errors": errors,
        "hint": "构件已保存到当前项目，请前往『实例绑定台』绑定实例编号并铸造实例",
    })


# ═══════════════════════════════════════════════════════════════
# 3.1 — 三维坐标体系：空间剖面 / 帧 / 派生重算
# ═══════════════════════════════════════════════════════════════

def _compose_origin(matrix, origin):
    """cad→帧 仿射 → 规范→帧（规范 = cad − origin）：t' = A·origin + t。"""
    a, b, t0 = matrix[0]
    c, d, t1 = matrix[1]
    ox, oy = float(origin[0]), float(origin[1])
    return [[a, b, a*ox + b*oy + t0], [c, d, c*ox + d*oy + t1], [0, 0, 1]]


def _floor_zbase_mm(profile, floor):
    for ft in profile.get("floor_table") or []:
        if ft.get("floor") == floor:
            return float(ft.get("z_base_mm", 0) or 0)
    return 0.0


def _rederive_components(sync_instances=True):
    """按当前 spatial_profile 重算所有构件的派生 UE 坐标；并同步已绑定实例的位置。
    profile/楼层表变更后调用（FR-8 改一处全场重算）。"""
    # 已知限制（并发）：本函数独立取当前激活项目、逐步 set_components/mint_instances/update_raw_state，
    # 无整段项目护栏。调用它的 profile PUT / transform PUT 在初始护栏通过后若激活项目被切，
    # 重算可能落到新项目。多步非原子，接受为已知限制（单用户顺序调用风险低）。
    profile = project_store.get_spatial_profile()
    origin = (profile.get("canonical_origin") or [0.0, 0.0])[:2]
    scale = (profile.get("ue_transform") or {}).get("scale_to_cm", 0.1)
    comps = project_store.get_components()
    for c in comps.values():
        canon = c.get("canonical_xy")
        if canon is None:                       # 旧构件无 canonical → 用 cad_xy 回填
            cad = c.get("cad_xy") or [0.0, 0.0]
            canon = [float(cad[0]) - float(origin[0]), float(cad[1]) - float(origin[1])]
            c["canonical_xy"] = canon
        if c.get("canonical_z") is None:        # 旧构件无 canonical_z → 楼层基准回填
            c["canonical_z"] = _floor_zbase_mm(profile, c.get("floor", 1))
        source_matrix = c.get("to_ue_matrix")
        if source_matrix:
            ue_xy = coord_apply(source_matrix, canon)
            ue = [ue_xy[0], ue_xy[1], 0.0]
        else:
            ue = coord_canon_to_ue(profile, canon, c.get("floor", 1))
        c["ue_xy"] = [ue[0], ue[1]]
        c["ue_z"] = round(float(c["canonical_z"]) * scale, 2)   # 3.2：Z 由 canonical_z 派生（可微调）
    project_store.set_components(comps)
    if not sync_instances:
        return
    # mint 不重置已有实例位置 → 这里显式把新派生坐标推给已绑定实例
    project_store.mint_instances()
    for c in comps.values():
        iid = c.get("bound_instance_id")
        if iid:
            instance_store.update_raw_state(iid, {
                "translation_x": c["ue_xy"][0],
                "translation_y": c["ue_xy"][1],
                "translation_z": c.get("ue_z", 0.0),
                "rotation_z": float(c.get("rotation") or 0.0),
            }, persist=True)


@app.route('/api/v2/spatial/profile', methods=['GET'])
def spatial_profile_get():
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    return jsonify(project_store.get_spatial_profile())


def _floor_profile_error_response(exc):
    payload = {"error": exc.code, "message": str(exc)}
    if exc.fields:
        payload["fields"] = exc.fields
    return jsonify(payload), exc.status


@app.route('/api/v2/spatial/floors', methods=['GET'])
def spatial_floors_get():
    try:
        return jsonify(FloorProfileService(project_store).list_floors())
    except FloorProfileError as exc:
        return _floor_profile_error_response(exc)


@app.route('/api/v2/spatial/floors/<floor>', methods=['PUT'])
def spatial_floor_put(floor):
    data = request.get_json(silent=True) or {}
    try:
        result = FloorProfileService(project_store).update_floor(
            floor,
            data,
            expected_project_id=data.get("expected_project_id"),
        )
        return jsonify(result)
    except FloorProfileError as exc:
        return _floor_profile_error_response(exc)
    except ProjectMismatch as exc:
        return jsonify({
            "error": "project changed",
            "expected": exc.expected,
            "actual": exc.actual,
        }), 409


@app.route('/api/v2/spatial/profile', methods=['PUT'])
def spatial_profile_put():
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    data = request.json or {}
    expected = data.get("expected_project_id")
    try:
        result = FloorProfileService(project_store).update_profile(data, expected)
    except FloorProfileError as exc:
        return _floor_profile_error_response(exc)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify(result)


@app.route('/api/v2/spatial/frames', methods=['GET'])
def spatial_frames_get():
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    return jsonify({"frames": project_store.list_frames()})


@app.route('/api/v2/spatial/frames', methods=['POST'])
def spatial_frames_post():
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    frame = request.json or {}
    expected = frame.pop("expected_project_id", None)  # 从帧数据剥离，避免污染存储
    if not frame.get("id"):
        return jsonify({"error": "缺少 frame id"}), 400
    try:
        project_store.upsert_frame(frame, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok", "frames": project_store.list_frames()})


@app.route('/api/v2/spatial/frames/<frame_id>/calibrate', methods=['POST'])
def spatial_frame_calibrate(frame_id):
    """标定一个自定义源帧。Body: {anchors:[{src:规范坐标, dst:源读数}], name?, unit?}。
    锚点 src 取"规范坐标(cad−origin)"、dst 取该源读数 → 拟合得 from_canonical(规范→源)，
    并存其逆 to_canonical(源→规范)。供 P2 多坐标面板正/逆换算。"""
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    data = request.json or {}
    anchors = data.get("anchors")
    if not anchors or len(anchors) < 2:
        return jsonify({"error": "至少需要 2 组锚点"}), 400
    try:
        res = coord_calibrate(anchors)              # 规范 → 源
    except Exception as e:
        return jsonify({"error": f"标定失败: {e}"}), 400
    from_canon = res["transform_matrix"]
    to_canon = coord_invert(from_canon)
    import copy
    # 深拷贝已存在帧再改：get_frame 返回活引用，被 expected 护栏拒绝后活帧会被污染（同 profile 别名类）
    frame = copy.deepcopy(project_store.get_frame(frame_id)) or {"id": frame_id, "kind": "custom", "unit": "mm"}
    if data.get("name"):
        frame["name"] = data["name"]
    if data.get("unit"):
        frame["unit"] = data["unit"]
    frame["from_canonical"] = {"method": "anchor", "matrix": from_canon}
    frame["to_canonical"] = {"method": "anchor", "matrix": to_canon} if to_canon else None
    expected = data.get("expected_project_id")
    try:
        project_store.upsert_frame(frame, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok", "metrics": res.get("metrics"), "frame": frame})


@app.route('/api/v2/spatial/preview', methods=['POST'])
def spatial_preview():
    """给一批规范坐标 + 可选 profile 覆盖，返回派生 UE 坐标（画布/实时预览用）。
    Body: {points:[[x,y],...], floor?, profile?}"""
    profile = (request.json or {}).get("profile") or project_store.get_spatial_profile()
    points = (request.json or {}).get("points") or []
    floor = int((request.json or {}).get("floor") or 1)
    out = []
    for p in points:
        try:
            out.append(coord_canon_to_ue(profile, p, floor))
        except Exception:
            out.append(None)
    return jsonify({"ue": out})


@app.route('/api/v2/instances/<path:instance_id>/transform', methods=['GET'])
def instance_transform_get(instance_id):
    """FR-7：取实例当前坐标，供微调弹窗预填。
    构件绑定实例以构件为真源；历史迁移等自由实例以 raw_state 为真源。"""
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    comp = project_store.get_component_by_instance(instance_id)
    profile = project_store.get_spatial_profile()
    raw = project_store.get_raw_state(instance_id)
    if not comp and raw is None:
        return jsonify({"error": "找不到该实例"}), 404

    if comp:
        mode = "component_bound"
        canon = comp.get("canonical_xy") or comp.get("cad_xy") or [0, 0]
        floor = comp.get("floor", 1)
        cz = comp.get("canonical_z")
        if cz is None:
            cz = _floor_zbase_mm(profile, floor)
        ue_xy = comp.get("ue_xy") or [0, 0]
        ue_z = comp.get("ue_z", 0.0)
        rotation = comp.get("rotation", 0.0)
    else:
        mode = "free_instance"
        tx = float(raw.get("translation_x", 0.0) or 0.0)
        ty = float(raw.get("translation_y", 0.0) or 0.0)
        tz = float(raw.get("translation_z", 0.0) or 0.0)
        rotation = float(raw.get("rotation_z", 0.0) or 0.0)
        floor = 1
        m = coord_build_ue_matrix(profile)
        inv = coord_invert(m)
        if inv:
            canon = coord_apply(inv, [tx, ty])
        else:
            canon = [tx, ty]
        scale = float(((profile or {}).get("ue_transform") or {}).get("scale_to_cm", 0.1) or 0.1)
        cz = tz / scale if scale else tz
        ue_xy = [tx, ty]
        ue_z = tz

    # 各已标定"自定义源"的坐标（规范→源）：供多坐标面板展示第三列
    frames_out = []
    for f in project_store.list_frames():
        if f.get("id") == "frame_cad":
            continue
        fc = f.get("from_canonical") or {}
        m = fc.get("matrix") if isinstance(fc, dict) else fc
        if not m:
            continue
        try:
            xy = coord_apply(m, canon)
        except Exception:
            continue
        frames_out.append({"id": f.get("id"), "name": f.get("name", f.get("id")),
                           "unit": f.get("unit", "mm"), "xy": xy})
    return jsonify({
        "mode": mode,
        "canonical_xy": canon,
        "canonical_z": cz,
        "rotation": rotation,
        "floor": floor,
        "ue_xy": ue_xy,
        "ue_z": ue_z,
        "frames": frames_out,
    })


@app.route('/api/v2/instances/<path:instance_id>/transform', methods=['PUT'])
def instance_transform_put(instance_id):
    """FR-7 / 3.2 单实例微调：改绑定构件 canonical_xy / canonical_z / rotation / floor
    → 重派生 → 同步实例；自由实例直接写 raw_state。
    前端已把任一帧坐标折算成规范坐标后再传入。"""
    if project_store.get_active() is None:
        return jsonify({"error": "当前无激活项目"}), 400
    data = request.json or {}
    expected = data.get("expected_project_id")
    comp = project_store.get_component_by_instance(instance_id)
    if not comp:
        raw = project_store.get_raw_state(instance_id)
        if raw is None:
            return jsonify({"error": "找不到该实例"}), 404
        profile = project_store.get_spatial_profile()
        canon_xy = data.get("canonical_xy") or [0, 0]
        ue_xy = coord_canon_to_ue(profile, [float(canon_xy[0]), float(canon_xy[1])], int(data.get("floor") or 1))
        scale = float(((profile or {}).get("ue_transform") or {}).get("scale_to_cm", 0.1) or 0.1)
        canonical_z = float(data.get("canonical_z") or 0.0)
        try:
            ok, info = apply_writeback(project_store, instance_id, {
                "tx": float(ue_xy[0]),
                "ty": float(ue_xy[1]),
                "tz": canonical_z * scale,
                "rx": float(raw.get("rotation_x", 0.0) or 0.0),
                "ry": float(raw.get("rotation_y", 0.0) or 0.0),
                "rz": float(data.get("rotation") or 0.0),
                "sx": float(raw.get("scale_x", 1.0) or 1.0),
                "sy": float(raw.get("scale_y", 1.0) or 1.0),
                "sz": float(raw.get("scale_z", 1.0) or 1.0),
            }, persist=True, expected_project_id=expected)
        except ProjectMismatch as e:
            return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
        if not ok:
            return jsonify({"error": info.get("error", "保存失败")}), 404
        return jsonify({"status": "ok", "mode": "free_instance", "writeback": info})

    patch = {}
    if "canonical_xy" in data and data["canonical_xy"]:
        patch["canonical_xy"] = [float(data["canonical_xy"][0]), float(data["canonical_xy"][1])]
    if "rotation" in data:
        patch["rotation"] = float(data["rotation"] or 0.0)
    if "floor" in data:
        new_floor = int(data["floor"])
        patch["floor"] = new_floor
        # 切楼层 → Z 跳到新层基准（除非本次同时显式给了 canonical_z）
        if "canonical_z" not in data:
            patch["canonical_z"] = _floor_zbase_mm(project_store.get_spatial_profile(), new_floor)
    if "canonical_z" in data and data["canonical_z"] is not None:
        patch["canonical_z"] = float(data["canonical_z"])
    if not patch:
        return jsonify({"error": "无可更新字段（canonical_xy / canonical_z / rotation / floor）"}), 400
    try:
        project_store.update_component(comp["id"], patch, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    _rederive_components()
    return jsonify({"status": "ok", "mode": "component_bound"})


@app.route('/api/v2/coord/calibrate', methods=['POST'])
def coord_calibrate_api():
    """锚点标定，返回仿射变换矩阵与精度指标"""
    data = request.json
    if not data or 'anchors' not in data:
        return jsonify({"success": False, "error": "missing_anchors", "message": "请提供锚点数据"}), 400
    
    anchors = data['anchors']
    if len(anchors) < 2:
        return jsonify({"success": False, "error": "insufficient_anchors", "message": "至少需要 2 组锚点"}), 400
    
    try:
        result = coord_calibrate(anchors)
        return jsonify(result)
    except ValueError as e:
        return jsonify({"success": False, "error": "calibration_failed", "message": str(e)}), 400


@app.route('/api/v2/coord/export', methods=['POST'])
def coord_export():
    """导出场景 JSON（CAD 模式），坐标经仿射变换"""
    data = request.json
    if not data:
        return jsonify({"error": "请求体为空"}), 400
    
    matrix = data.get('transform_matrix')
    entities_in = data.get('entities', [])
    polylines_in = data.get('polylines', [])
    wall_height = data.get('wall_height', 4500)
    wall_thickness = data.get('wall_thickness', 240)
    
    if not matrix:
        return jsonify({"error": "缺少 transform_matrix"}), 400
    
    out_entities = []
    
    # 处理 INSERT 实体
    for ent in entities_in:
        if not ent.get('export', True):
            continue
        pos = ent.get('position', [0, 0])
        ue = coord_apply(matrix, pos)
        out_entities.append({
            "id": ent.get('id', ''),
            "layer": ent.get('layer', ''),
            "generate_type": "INSTANCE",
            "data": {
                "mesh_id": ent.get('asset_path', ent.get('block_name', '')),
                "transform": {
                    "loc": [ue[0], ue[1], 0],
                    "rot": [0, 0, coord_yaw_to_ue(matrix, ent.get('rotation', 0))],
                    "scale": [1, 1, 1]
                },
                "metadata": ent.get('attribs', {})
            }
        })
    
    # 处理 Polyline 实体
    for p in polylines_in:
        if not p.get('export', True):
            continue
        ue_pts = [coord_apply(matrix, pt) for pt in p.get('points', [])]
        gt = p.get('generate_type', 'PROCEDURAL_WALL')
        entry = {
            "id": p.get('id', ''),
            "layer": p.get('layer', ''),
            "generate_type": gt,
            "data": {"path": ue_pts}
        }
        if gt == 'PROCEDURAL_WALL':
            entry["data"]["height"] = wall_height
            entry["data"]["thickness"] = wall_thickness
        out_entities.append(entry)
    
    output = {
        "header": {
            "version": "1.0",
            "calibration": {
                "matrix": matrix,
                "anchor_count": data.get('anchor_count', 0)
            }
        },
        "entities": out_entities
    }
    
    return jsonify(output)


@app.route('/api/v2/coord/mapping', methods=['GET'])
def coord_mapping_get():
    """读取块名→资产路径全局映射"""
    try:
        with open(_MAPPING_FILE, 'r', encoding='utf-8') as f:
            mapping = _json.load(f)
    except (FileNotFoundError, _json.JSONDecodeError):
        mapping = {}
    return jsonify(mapping)


@app.route('/api/v2/coord/mapping', methods=['POST'])
def coord_mapping_save():
    """保存/合并块名→资产路径映射"""
    data = request.json
    if not data or not isinstance(data, dict):
        return jsonify({"error": "请提供 JSON 对象"}), 400
    
    # 读取现有映射
    try:
        with open(_MAPPING_FILE, 'r', encoding='utf-8') as f:
            mapping = _json.load(f)
    except (FileNotFoundError, _json.JSONDecodeError):
        mapping = {}
    
    # 合并新数据
    mapping.update(data)
    
    with open(_MAPPING_FILE, 'w', encoding='utf-8') as f:
        _json.dump(mapping, f, ensure_ascii=False, indent=2)
    
    return jsonify({"saved": True, "total_entries": len(mapping)})


# ═══════════════════════════════════════════════════════════════
# 数字脉搏 — OntoTwin Middleware 代理接口
# 默认对接 localhost:5001（可通过环境变量 ONTOTWIN_MIDDLEWARE_URL 覆盖）
# 运行中转站时请指定不同端口：ONTOTWIN_PORT=5001 python app.py
# ═══════════════════════════════════════════════════════════════

MIDDLEWARE_BASE_URL = os.environ.get('ONTOTWIN_MIDDLEWARE_URL', 'http://127.0.0.1:5001')

# ── Mock Override State ──
_fp_mock_enabled = False
_fp_mock_snapshot = {} # instanceId -> item dict
_fp_mock_events = []
_fp_mock_event_id = 9000000

@app.route('/api/v2/floor_pulse/mock/toggle', methods=['POST'])
def toggle_fp_mock():
    global _fp_mock_enabled, _fp_mock_snapshot, _fp_mock_events, _fp_mock_event_id
    data = request.json or {}
    _fp_mock_enabled = data.get("enabled", False)
    if not _fp_mock_enabled:
        _fp_mock_snapshot.clear()
        _fp_mock_events.clear()
    return jsonify({"enabled": _fp_mock_enabled})

@app.route('/api/v2/floor_pulse/mock/move', methods=['POST'])
def fp_mock_move():
    global _fp_mock_event_id
    if not _fp_mock_enabled:
        return jsonify({"error": "模拟开关未打开"}), 400
    
    data = request.json or {}
    instance_id = data.get("instanceId")
    ws_id = data.get("workstationId")
    ws_name = data.get("workstationName")
    if not instance_id or not ws_id:
        return jsonify({"error": "Missing params"}), 400

    import datetime
    now_iso = datetime.datetime.utcnow().isoformat() + 'Z'
    _fp_mock_event_id += 1

    # 休息区 WS-00 → idle，其他工位 → working
    status = "idle" if ws_id == "WS-00" else "working"

    # 构造事件
    event = {
        "messageType": "event",
        "eventId": _fp_mock_event_id,
        "eventType": "state_changed",
        "instanceId": instance_id,
        "entityType": "human",
        "version": 999,
        "occurredAt": now_iso,
        "from": None,
        "to": {
            "workstationId": ws_id,
            "workstationName": ws_name,
            "status": status
        }
    }
    _fp_mock_events.append(event)
    
    # 更新快照缓存
    if instance_id not in _fp_mock_snapshot:
        _fp_mock_snapshot[instance_id] = {}
    _fp_mock_snapshot[instance_id]["workstationId"] = ws_id
    _fp_mock_snapshot[instance_id]["workstationName"] = ws_name
    _fp_mock_snapshot[instance_id]["status"] = status

    return jsonify({"status": "ok", "eventId": _fp_mock_event_id})

@app.route('/api/v2/floor_pulse/snapshot')
def proxy_floor_pulse_snapshot():
    """代理拉取中转站快照，注入服务端时间戳"""
    import datetime
    try:
        resp = http_requests.get(f'{MIDDLEWARE_BASE_URL}/api/ue/snapshot', timeout=5)
        data = resp.json()
        
        # 注入 Mock 覆写
        if _fp_mock_enabled:
            for item in data.get("items", []):
                iid = item.get("instanceId")
                if iid in _fp_mock_snapshot:
                    if "state" not in item: item["state"] = {}
                    item["state"]["workstationId"] = _fp_mock_snapshot[iid]["workstationId"]
                    item["state"]["workstationName"] = _fp_mock_snapshot[iid]["workstationName"]
            if _fp_mock_events:
                data["latestEventId"] = _fp_mock_event_id

        data['_proxy_fetched_at'] = datetime.datetime.utcnow().isoformat() + 'Z'
        data['_middleware_url'] = MIDDLEWARE_BASE_URL
        return jsonify(data), resp.status_code
    except http_requests.exceptions.ConnectionError:
        return jsonify({
            'error': 'middleware_unreachable',
            'message': f'无法连接到中转站 {MIDDLEWARE_BASE_URL}，请确认中转站已启动',
            'middleware_url': MIDDLEWARE_BASE_URL
        }), 503
    except Exception as e:
        return jsonify({'error': str(e), 'middleware_url': MIDDLEWARE_BASE_URL}), 503

@app.route('/api/v2/floor_pulse/events')
def proxy_floor_pulse_events():
    """代理拉取中转站增量事件"""
    after_event_id = request.args.get('afterEventId', '0')
    try:
        resp = http_requests.get(
            f'{MIDDLEWARE_BASE_URL}/api/ue/events',
            params={'afterEventId': after_event_id},
            timeout=5
        )
        data = resp.json()
        
        # 注入 Mock 事件
        if _fp_mock_enabled:
            try:
                after_id = int(after_event_id)
                new_mocks = [e for e in _fp_mock_events if e["eventId"] > after_id]
                if new_mocks:
                    if "items" not in data: data["items"] = []
                    data["items"].extend(new_mocks)
                    data["items"].sort(key=lambda x: x["eventId"])
                    data["isLive"] = True
                    data["queryRange"] = { "afterEventId": after_id, "latestEventId": _fp_mock_event_id }
            except:
                pass

        return jsonify(data), resp.status_code
    except http_requests.exceptions.ConnectionError:
        return jsonify({'error': 'middleware_unreachable'}), 503
    except Exception as e:
        return jsonify({'error': str(e)}), 503

@app.route('/api/v2/floor_pulse/health')
def proxy_floor_pulse_health():
    """代理查询中转站健康状态"""
    try:
        resp = http_requests.get(f'{MIDDLEWARE_BASE_URL}/health', timeout=3)
        return jsonify(resp.json()), resp.status_code
    except Exception:
        return jsonify({'status': 'unreachable'}), 503


# ═══════════════════════════════════════════════════════════════
# 旧版 1.x API（兼容保留）
# ═══════════════════════════════════════════════════════════════

@app.route('/api/state', methods=['GET'])
def get_state():
    instance_id = request.args.get('id', 'vehicle_01')
    target_state = states.get(instance_id)
    if not target_state:
        return jsonify({"error": "Instance not found"}), 404
    data = target_state.to_dict()
    data['asset_id'] = instance_id
    return jsonify(data)

@app.route('/api/update', methods=['POST'])
def update_state():
    data = request.json
    instance_id = request.args.get('id') or data.get('id', 'vehicle_01')
    target_state = states.get(instance_id)
    if not target_state:
        return jsonify({"error": "Instance not found"}), 404
    for key in ['translation_x', 'translation_y', 'translation_z',
                'rotation_x', 'rotation_y', 'rotation_z',
                'scale_x', 'scale_y', 'scale_z']:
        if key in data and data[key] is not None:
            try:
                data[key] = float(data[key])
            except (ValueError, TypeError):
                pass
    import time as _time
    data['timestamp'] = _time.time()
    target_state.update(data)
    ret_data = target_state.to_dict()
    ret_data['asset_id'] = instance_id
    return jsonify(ret_data)


# ═══════════════════════════════════════════════════════════════
# 2.3 API — 本体对象类型 (ObjectType Registry)
# ═══════════════════════════════════════════════════════════════

def _model_path_label(path):
    text = str(path or "").strip()
    if not text:
        return ""
    if text.startswith("/Game/"):
        return text.split("/")[-1]
    if text.startswith(artstudio_client.PREFIX):
        return text
    return os.path.basename(text.replace("\\", "/")) or text


def _model_source(path, asset_id=""):
    text = str(path or asset_id or "").strip()
    if not text:
        return "none"
    if text.startswith(artstudio_client.PREFIX):
        return "artstudio"
    if text.startswith("/Game/") or text.startswith("/Engine/"):
        return "ue"
    if text.lower().endswith((".glb", ".gltf", ".fbx", ".usd", ".usdz")) or text.startswith("/static/"):
        return "local"
    return "manual"


def _normalize_runtime_model_name(text):
    """
    将用户输入的运行时模型引用规范成 UE 可在 ModelsDir 下查找的文件名。

    允许：
      - SM_Forklift.glb
      - SM_Forklift            -> SM_Forklift.glb
      - /static/models/xxx.glb -> xxx.glb（旧 UI 兼容）
    不把 /Game/... 放进这里；/Game 是 UE 已 cook 资产链路。
    """
    value = (text or "").strip().replace("\\", "/")
    if not value:
        return "", None
    lower = value.lower()
    if value.startswith("/Game/") or value.startswith("/Engine/"):
        return "", None
    if lower.startswith("/static/models/") or lower.startswith("static/models/") or lower.startswith("/models/") or lower.startswith("models/"):
        value = value.rsplit("/", 1)[-1]
        lower = value.lower()
    if "/" in value:
        return "", "运行时模型请填写 Models 目录下的文件名，例如 SM_Forklift.glb；不要填写目录路径。"
    if lower.endswith((".glb", ".gltf")):
        return value, None
    if "." not in value:
        return f"{value}.glb", None
    return "", None


def _model_binding_summary(rid, ot, instances_by_type=None):
    asset_id = (ot.get("asset_id") or "").strip() if isinstance(ot.get("asset_id"), str) else ot.get("asset_id")
    ue_asset_path = (ot.get("ue_asset_path") or "").strip() if isinstance(ot.get("ue_asset_path"), str) else ot.get("ue_asset_path")
    default_path = ue_asset_path or asset_id or ""
    default_model = None
    if default_path:
        default_model = {
            "source": _model_source(default_path, asset_id),
            "asset_id": asset_id or "",
            "ue_asset_path": ue_asset_path or "",
            "path": default_path,
            "label": _model_path_label(default_path),
        }

    groups = {}
    instances = (
        instances_by_type.get(rid, [])
        if instances_by_type is not None
        else [inst for inst in instance_store.list_all()
              if inst.get("object_type_rid") == rid]
    )
    # render_config 只在实例没有 source_asset_path 时才用得上（下面那个分支）。
    # 以前是每个实例都调一次 get_render_config，等于抢 N 次锁；而写路径的
    # _save_current() 握着同一把锁全量重写整个项目，UE 实时上报时每次占锁一秒多，
    # 507 个实例就被放大成好几秒。现在只给真正缺 path 的那些实例批量取，一次抢锁；
    # 迁移进来的实例都带 source_asset_path，这个集合通常是空的，一次都不用抢。
    # 判据和下面循环里的 `if not path` 逐字一致，避免两处口径漂移。
    need_cfg = [inst.get("id") for inst in instances
                if not (inst.get("source_asset_path") or "")]
    configs = instance_store.get_render_configs(need_cfg) if need_cfg else {}

    for inst in instances:
        path = inst.get("source_asset_path") or ""
        if not path:
            cfg = configs.get(inst.get("id")) or {}
            if _is_assembly_render_config(cfg):
                path = cfg.get("ue_asset_path") or cfg.get("asset_id") or ""
        path = str(path or "").strip()
        if not path:
            continue
        g = groups.setdefault(path, {
            "source": "ue_migration" if inst.get("source_folder_path") or inst.get("source_asset_path") else _model_source(path),
            "path": path,
            "label": _model_path_label(path),
            "instance_count": 0,
            "sample_instances": [],
        })
        g["instance_count"] += 1
        if len(g["sample_instances"]) < 5:
            g["sample_instances"].append(inst.get("id"))

    return {
        "default_model": default_model,
        "migration_models": sorted(groups.values(), key=lambda x: (-x["instance_count"], x["path"])),
    }


def _object_type_response(rid, ot, instances_by_type=None):
    injected = ot.get("injected_interfaces", [])
    return {
        "rid": ot.get("rid", rid),
        "name": SCENERY_NAME if rid == SCENERY_RID else ot.get("name", rid),
        "category": ot.get("category", ""),
        # Keep the origin available to the catalog UI.  CAD-generated types
        # use this to distinguish their layer-based category from ordinary
        # business categories without changing the stored ObjectType shape.
        "source": ot.get("source", ""),
        "description": ot.get("description", ""),
        "color": ot.get("color", "#888888"),
        "properties": ot.get("properties", []),
        "injected_interfaces": injected,
        "interface_configs": ot.get("interface_configs", {}),
        "presentation_profile": profile_from_object_type(ot),
        "asset_id": ot.get("asset_id"),
        "ue_asset_path": ot.get("ue_asset_path", ""),
        "container_blueprint_id": ot.get("container_blueprint_id", ""),
        "container_slot": ot.get("container_slot") or "primary",
        "mock_instances": ot.get("mock_instances", []),
        "has_representable": "I3D_Representable" in injected,
        "model_binding": _model_binding_summary(rid, ot, instances_by_type),
    }


@app.route('/api/v2/ontology/types', methods=['GET'])
def get_object_types():
    """获取所有 ObjectType 及其接口挂载状态"""
    instances_by_type = {}
    for inst in instance_store.list_all():
        instances_by_type.setdefault(inst.get("object_type_rid"), []).append(inst)
    # NEW-16: the placed-light system type is managed on the environment page only.
    result = [
        _object_type_response(rid, ot, instances_by_type)
        for rid, ot in _object_types.items() if rid != PLACED_LIGHT_RID
    ]
    return jsonify(result)

@app.route('/api/v2/ontology/types/<object_type_rid>', methods=['GET'])
def get_object_type(object_type_rid):
    """获取单个 ObjectType"""
    ot = _object_types.get(object_type_rid)
    if not ot:
        return jsonify({"error": "ObjectType not found"}), 404
    return jsonify(_object_type_response(object_type_rid, ot))


def _presentation_profile_contains_disallowed_key(value):
    """Reject asset paths and instance-level overrides at the presentation boundary."""
    if isinstance(value, dict):
        for key, child in value.items():
            if str(key).lower() in {"asset_path", "asset_paths", "instance_override", "instance_overrides"}:
                return True
            if _presentation_profile_contains_disallowed_key(child):
                return True
    elif isinstance(value, list):
        return any(_presentation_profile_contains_disallowed_key(child) for child in value)
    return False


@app.route('/api/v2/presentation-library/status', methods=['GET'])
def presentation_library_status():
    """Describe the finite industrial library without claiming UE runtime state."""
    return jsonify({
        "available": True,
        "interface_rid": "I3D_Behavioral",
        "legacy_interface_rid": "I3D_Presentation",
        "catalog_version": CATALOG_VERSION,
        "resource_count": len(list_presentation_resources()),
        "behavior_libraries": [
            {"id": key, "label": label}
            for key, label in PRESENTATION_BEHAVIOR_LIBRARIES.items()
        ],
        "supported_states": ["待机", "运行", "故障", "离线"],
        "supported_modifiers": ["告警", "严重告警", "低电量", "维护", "通信降级"],
        "channel_count": 4,
        "platform_behavior_count": sum(len(value) for value in DEFAULT_PLATFORM_BEHAVIORS.values()),
        "platform_modifier_count": len(DEFAULT_PLATFORM_MODIFIERS),
        "runtime_note": "Nexus 预览可验证路由契约；UE 插件实际加载仍需在隔离工程 PIE/Cook 中确认。",
    })


@app.route('/api/v2/presentation-catalog', methods=['GET'])
@app.route('/api/v2/presentation-library/catalog', methods=['GET'])
def presentation_catalog():
    """Return the curated presentation-resource metadata catalog."""
    return jsonify(catalog_payload(
        source=request.args.get('source'),
        channel=request.args.get('channel'),
        object_type=request.args.get('object_type_rid') or request.args.get('object_type'),
        state=request.args.get('state'),
        include_unavailable=request.args.get('include_unavailable', '').lower() in {'1', 'true'},
    ))


@app.route('/api/v2/presentation-catalog/<resource_id>', methods=['GET'])
def presentation_catalog_resource(resource_id):
    resource = get_presentation_resource(resource_id, request.args.get('revision', type=int))
    if not resource:
        return jsonify({"error": "presentation resource not found"}), 404
    return jsonify(resource)


def _store_behavior_profile(ot, profile):
    """Persist I3D_Behavioral config while retaining legacy readers."""
    configs = ot.setdefault("interface_configs", {})
    if not isinstance(configs, dict):
        configs = {}
        ot["interface_configs"] = configs
    behavioral = configs.get("I3D_Behavioral")
    if not isinstance(behavioral, dict):
        behavioral = {}
    behavioral["presentation_profile"] = copy.deepcopy(profile)
    configs["I3D_Behavioral"] = behavioral
    legacy = configs.get("I3D_Presentation")
    if not isinstance(legacy, dict):
        legacy = {}
    legacy["presentation_profile"] = copy.deepcopy(profile)
    configs["I3D_Presentation"] = legacy
    ot["presentation_profile"] = copy.deepcopy(profile)


def _validate_behavior_profile(profile):
    if not isinstance(profile, dict):
        return "presentation_profile must be an object"
    channels = profile.get("channels", {})
    if channels is not None and not isinstance(channels, dict):
        return "presentation_profile.channels must be an object"
    if _presentation_profile_contains_disallowed_key(profile):
        return "presentation_profile only accepts logical resource references and controlled slots"
    for channel, config in (channels or {}).items():
        if channel not in {"animation", "visual", "material", "fx", "label"}:
            return f"unsupported presentation channel: {channel}"
        validation_channel = "visual" if channel == "material" else channel
        if not isinstance(config, dict):
            continue
        groups = (config.get("states") or {}, config.get("primary_states") or {}, config.get("modifiers") or {})
        for group in groups:
            if not isinstance(group, dict):
                continue
            for selection in group.values():
                if isinstance(selection, dict) and (selection.get("resource_id") or selection.get("source")):
                    ok, error, _ = validate_presentation_selection(selection, channel=validation_channel)
                    if not ok:
                        return error
        if config.get("resource_id") or config.get("source"):
            ok, error, _ = validate_presentation_selection(config, channel=validation_channel)
            if not ok:
                return error
    return None


@app.route('/api/v2/ontology/types/<object_type_rid>/behavior-config', methods=['GET', 'PUT', 'DELETE'])
def manage_behavior_config(object_type_rid):
    """Read and persist ObjectType-level I3D_Behavioral configuration."""
    ot = _object_types.get(object_type_rid)
    if not ot:
        return jsonify({"error": "ObjectType not found"}), 404
    if request.method == 'GET':
        return jsonify({
            "object_type_rid": object_type_rid,
            "interface_rid": "I3D_Behavioral",
            "presentation_profile": profile_from_object_type(ot),
        })
    if request.method == 'DELETE':
        profile = {"version": "1.0", "behavior_library": "none", "channels": {}}
        _store_behavior_profile(ot, profile)
        _persist_active_project()
        return jsonify({"object_type_rid": object_type_rid, "presentation_profile": profile})
    data = request.get_json(silent=True) or {}
    profile = data.get("presentation_profile", data.get("behavior_config", data))
    error = _validate_behavior_profile(profile)
    if error:
        return jsonify({"error": error}), 400
    _store_behavior_profile(ot, profile)
    _persist_active_project()
    return jsonify({
        "object_type_rid": object_type_rid,
        "interface_rid": "I3D_Behavioral",
        "presentation_profile": profile,
        "sync": {"status": "saved"},
    })


@app.route('/api/v2/ontology/types/<object_type_rid>/presentation-profile', methods=['GET', 'PUT', 'DELETE'])
def manage_presentation_profile(object_type_rid):
    """Read or update the ObjectType-level semantic presentation profile.

    The profile is stored in the existing ``interface_configs`` extension point
    to avoid a ProjectStore format migration.  Instance-level route overrides
    are intentionally not accepted in 4.5.0.
    """
    ot = _object_types.get(object_type_rid)
    if not ot:
        return jsonify({"error": "ObjectType not found"}), 404
    if request.method == 'GET':
        return jsonify({
            "object_type_rid": object_type_rid,
            "presentation_profile": profile_from_object_type(ot),
        })
    configs = ot.setdefault("interface_configs", {})
    if not isinstance(configs, dict):
        configs = {}
        ot["interface_configs"] = configs
    if request.method == 'DELETE':
        profile = {"version": "1.0", "behavior_library": "none", "channels": {}}
        _store_behavior_profile(ot, profile)
        _persist_active_project()
        return jsonify({"object_type_rid": object_type_rid, "presentation_profile": profile})
    data = request.get_json(silent=True)
    profile = data.get("presentation_profile") if isinstance(data, dict) else None
    if not isinstance(profile, dict):
        return jsonify({"error": "presentation_profile must be an object"}), 400
    channels = profile.get("channels", {})
    if channels is not None and not isinstance(channels, dict):
        return jsonify({"error": "presentation_profile.channels must be an object"}), 400
    # Keep profile references logical: asset paths and instance overrides are
    # rejected at the API boundary rather than silently persisted.
    if _presentation_profile_contains_disallowed_key(profile):
        return jsonify({"error": "presentation_profile only accepts logical behavior IDs and controlled slots"}), 400
    behavior_library = profile.get("behavior_library", "industrial.default")
    if behavior_library not in PRESENTATION_BEHAVIOR_LIBRARIES and behavior_library not in {"none", "disabled"}:
        return jsonify({"error": "presentation_profile.behavior_library is not supported"}), 400
    configs["I3D_Presentation"] = {"presentation_profile": profile}
    _persist_active_project()
    return jsonify({
        "object_type_rid": object_type_rid,
        "presentation_profile": profile_from_object_type(ot),
    })


@app.route('/api/v2/ontology/types/<object_type_rid>/presentation-preview', methods=['POST'])
def preview_presentation_profile(object_type_rid):
    """Preview a type-level presentation route without persisting it.

    The UI uses this endpoint to make acceptance reproducible without requiring
    a live UE project or a hand-written HTTP request. A supplied profile is
    evaluated only for the preview; it is never written to ProjectStore.
    """
    ot = _object_types.get(object_type_rid)
    if not ot:
        return jsonify({"error": "ObjectType not found"}), 404
    data = request.get_json(silent=True) or {}
    raw_state = data.get("raw_state", {})
    if not isinstance(raw_state, dict):
        return jsonify({"error": "raw_state must be an object"}), 400
    profile = data.get("presentation_profile")
    if profile is None:
        profile = profile_from_object_type(ot)
    if not isinstance(profile, dict):
        return jsonify({"error": "presentation_profile must be an object"}), 400
    if _presentation_profile_contains_disallowed_key(profile):
        return jsonify({"error": "presentation_profile only accepts logical behavior IDs and controlled slots"}), 400
    behavior_library = profile.get("behavior_library", "industrial.default")
    if behavior_library not in PRESENTATION_BEHAVIOR_LIBRARIES and behavior_library not in {"none", "disabled"}:
        return jsonify({"error": "presentation_profile.behavior_library is not supported"}), 400
    instance_id = str(data.get("instance_id") or f"preview:{object_type_rid}").strip()
    if not instance_id:
        instance_id = f"preview:{object_type_rid}"
    presentation = build_presentation(instance_id, raw_state, profile)
    return jsonify({
        "object_type_rid": object_type_rid,
        "instance_id": instance_id,
        "raw_state": raw_state,
        "presentation_profile": profile,
        "presentation": presentation,
    })


@app.route('/api/v2/object-types/<object_type_rid>/model-binding/promote', methods=['POST'])
def promote_migration_model(object_type_rid):
    """Promote a migrated instance model path to the ObjectType default model."""
    ot = _object_types.get(object_type_rid)
    if not ot:
        return jsonify({"error": "ObjectType not found"}), 404
    data = request.json or {}
    source_asset_path = (data.get("source_asset_path") or data.get("path") or "").strip()
    if not source_asset_path:
        return jsonify({"error": "source_asset_path is required"}), 400

    summary = _model_binding_summary(object_type_rid, ot)
    known_paths = {m["path"] for m in summary.get("migration_models", [])}
    if source_asset_path not in known_paths:
        return jsonify({"error": "该模型不属于当前类型的历史实例模型，不能提升为默认模型"}), 400

    ot["asset_id"] = source_asset_path
    ot["ue_asset_path"] = source_asset_path
    _persist_active_project()
    return jsonify({
        "status": "ok",
        "rid": object_type_rid,
        "asset_id": source_asset_path,
        "ue_asset_path": source_asset_path,
        "model_binding": _model_binding_summary(object_type_rid, ot),
    })


@app.route('/api/v2/ontology/inject', methods=['POST'])
def inject_interfaces():
    """
    为 ObjectType 挂载能力接口。
    Body: { "object_type_rid": str, "interfaces": [str], "asset_id": str (optional) }
    """
    data = request.json or {}
    rid = data.get("object_type_rid")
    interfaces = data.get("interfaces", [])

    if not rid:
        return jsonify({"error": "object_type_rid is required"}), 400
    if rid not in _object_types:
        return jsonify({"error": f"ObjectType '{rid}' not found"}), 404

    # 外观与动态行为可独立挂载，与页面勾选及卸载规则保持一致。
    current = set(_object_types[rid].get("injected_interfaces", []))
    adding = set(interfaces)
    child_ifaces = {"I3D_Presentation", "I3D_Spatial", "I3D_Overlay"}
    if adding & child_ifaces and "I3D_Representable" not in (current | adding):
        return jsonify({"error": "子能力接口需要先挂载 I3D_Representable"}), 400

    # 合并（追加，不覆盖）
    merged = list(current | adding)
    # 保证 I3D_Representable 在首位
    if "I3D_Representable" in merged:
        merged = ["I3D_Representable"] + [i for i in merged if i != "I3D_Representable"]

    _object_types[rid]["injected_interfaces"] = merged

    # 如果同时传了 asset_id，一并保存
    if "asset_id" in data and data["asset_id"]:
        _object_types[rid]["asset_id"] = data["asset_id"]

    _persist_active_project()   # 接口/资产变更写回当前项目
    return jsonify({
        "object_type_rid": rid,
        "injected_interfaces": merged,
        "asset_id": _object_types[rid].get("asset_id")
    })

@app.route('/api/v2/ontology/inject', methods=['DELETE'])
@app.route('/api/v2/ontology/inject/remove', methods=['POST', 'DELETE'])
def remove_interface():
    """
    从 ObjectType 移除某接口。
    Body: { "object_type_rid": str, "interface_rid": str }
    注意：移除 I3D_Representable 会同时移除所有子接口。
    """
    data = request.json or {}
    rid = request.args.get("object_type_rid") or data.get("object_type_rid")
    iface = request.args.get("interface_rid") or data.get("interface_rid")
    if not rid or not iface:
        return jsonify({"error": "object_type_rid and interface_rid are required"}), 400
    if rid not in _object_types:
        return jsonify({"error": "ObjectType not found"}), 404

    current = list(_object_types[rid].get("injected_interfaces", []))
    if iface == "I3D_Representable":
        # 外观与动态行为是并列能力；卸载三维存在只级联移除仍依赖它的旧层级能力。
        representable_dependents = {"I3D_Representable", "I3D_Presentation", "I3D_Spatial", "I3D_Overlay"}
        current = [i for i in current if i not in representable_dependents]
        _object_types[rid]["asset_id"] = None
        _object_types[rid]["ue_asset_path"] = None
    else:
        current = [i for i in current if i != iface]
    _object_types[rid]["injected_interfaces"] = current
    _persist_active_project()
    return jsonify({"object_type_rid": rid, "injected_interfaces": current})


# ═══════════════════════════════════════════════════════════════
# 2.3 API — 接口定义查询
# ═══════════════════════════════════════════════════════════════

@app.route('/api/v2/ontology/interfaces', methods=['GET'])
def get_ontology_interfaces():
    """获取全部能力接口定义（含两层结构信息）"""
    return jsonify(INTERFACES)

@app.route('/api/v2/ontology/properties', methods=['GET'])
def get_ontology_properties():
    return jsonify(ONTOLOGY_PROPERTIES)

@app.route('/api/v2/ontology/registry', methods=['GET'])
def get_ontology_registry():
    """
    3.4：从 Neo4j 本体图库读取注册表（接口含继承/必需属性 + 类型含实现接口/x_ 扩展）。
    图库不可达时降级 503，不影响 Nexus 其余功能。写入不走 API——见 db/graph.py 模块注释。
    """
    from db import graph
    if not graph.ping():
        return jsonify({"error": "本体图库(Neo4j)不可达，请确认 neo4j 服务已启动"}), 503
    return jsonify(graph.fetch_registry())

@app.route('/api/v2/transforms', methods=['GET'])
def get_transform_types():
    return jsonify(TRANSFORM_TYPES)


# ═══════════════════════════════════════════════════════════════
# 2.3 API — 资产管理 (Asset Registry)
# ═══════════════════════════════════════════════════════════════

def _artstudio_identity_payload(result):
    payload = {
        "authenticated": bool(result.get("ok")),
        "configured": bool(result.get("configured")),
    }
    if result.get("ok"):
        payload["user"] = result.get("user", {})
    else:
        payload["code"] = result.get("code", "artstudio_identity_unavailable")
        payload["message"] = result.get("message", "ArtStudio 身份校验失败。")
    return payload


@app.route('/api/v2/assets/identity', methods=['GET'])
def get_artstudio_identity():
    """校验当前设备的 ArtStudio 会话；响应中绝不返回 Token。"""
    result = artstudio_client.fetch_identity()
    return jsonify(_artstudio_identity_payload(result)), int(result.get("status", 502))


artstudio_auth.register_routes(app)

from artstudio_upload import register_artstudio_upload_routes
artstudio_upload_service = register_artstudio_upload_routes(
    app,
    artstudio_client,
    ARTSTUDIO_BASE_URL,
    timeout=ARTSTUDIO_TIMEOUT,
    max_size_bytes=ARTSTUDIO_UPLOAD_MAX_MB * 1024 * 1024,
)


@app.route('/api/v2/assets', methods=['GET'])
def list_assets():
    """
    资产列表。
    - source=studio：返回 ArtStudio 公开资产；无需登录。
    - source=mine：个人 Token 校验通过后，只返回当前用户自己的资产。
    - source=mock：只返回本地默认资产库。

    支持服务端分页 + 分类筛选：
      ?page=1&size=10&category=1&q=&sort=newest
    """
    page     = int(request.args.get("page", 1))
    size     = int(request.args.get("size", 10))
    source   = request.args.get("source", "studio")
    category = request.args.get("category")
    owner_type = request.args.get("ownerType")
    sort     = request.args.get("sort", "newest")
    q        = request.args.get("q", "")

    if source not in ("studio", "mine", "mock"):
        return jsonify({"error": "不支持的资产源"}), 400

    is_mine = source == "mine"
    if is_mine:
        identity = artstudio_client.fetch_identity()
        if not identity.get("ok"):
            return jsonify(_artstudio_identity_payload(identity)), int(identity.get("status", 502))

    # ── ArtStudio：失败时不回退 MOCK，避免标签页显示错数据源 ─────────────
    if source in ("studio", "mine"):
        try:
            params = {"page": page, "size": size, "sort": sort}
            if category:
                params["category"] = category
            if is_mine:
                params["ownerType"] = "2"
                params["mine"] = "true"
            elif owner_type:
                params["ownerType"] = owner_type
            if q:
                params["keyword"] = q

            # 公开库始终匿名访问；只有“我的资产”携带个人 Token。
            headers = artstudio_client.auth_headers() if is_mine else {}

            resp = http_requests.get(
                f"{ARTSTUDIO_BASE_URL}/assets",
                params=params, headers=headers, timeout=ARTSTUDIO_TIMEOUT,
            )
            if is_mine and resp.status_code in (401, 403):
                invalid = {
                    "ok": False,
                    "configured": True,
                    "status": 401,
                    "code": "artstudio_token_invalid",
                    "message": "ArtStudio 登录状态已失效，请重新连接账号后再试。",
                }
                return jsonify(_artstudio_identity_payload(invalid)), 401
            resp.raise_for_status()
            body = resp.json()

            raw_items = body.get("data", {}).get("list", [])
            items = []
            for a in raw_items:
                asset_id = str(a["id"])
                ext_list = [
                    str(ext).lstrip(".").upper()
                    for ext in (a.get("fileExtensions") or [])
                    if ext
                ]
                fmt = "GLB" if "GLB" in ext_list else (ext_list[0] if ext_list else "未知")
                cover_urls = a.get("coverUrls")
                cover_url = a.get("coverUrl") or (
                    cover_urls[0]
                    if isinstance(cover_urls, list) and cover_urls
                    else ""
                )
                items.append({
                    "file_number": asset_id,
                    "name":        a.get("name", ""),
                    "format":      fmt,
                    "formats":     ext_list,
                    "bindable":    "GLB" in ext_list,
                    "bounding_box": {},
                    "download_url": "",
                    # ArtStudio returns both the legacy scalar and the current
                    # coverUrls array depending on endpoint/version.
                    "cover_url":   cover_url,
                    "ue_path":     "",
                    "_source": {
                        "artstudio_id": asset_id,
                    },
                })

            return jsonify({
                "items":     items,
                "total":     body.get("data", {}).get("total", len(items)),
                "page":      page,
                "size":      size,
                "_source":   "mine" if is_mine else "studio",
            })

        except Exception as e:
            msg = f"ArtStudio 资产库暂不可用: {e}"
            app.logger.warning(f"[ArtStudio] {msg}")
            payload = {
                "items": [],
                "total": 0,
                "page": page,
                "size": size,
                "_source": "mine_error" if is_mine else "studio_error",
                "warning": msg,
            }
            return jsonify(payload), (502 if is_mine else 200)

    # ── MOCK_ASSETS（服务端模拟分页） ───────────────────────────
    all_items = []
    for fn, meta in MOCK_ASSETS.items():
        fmt = str(meta.get("format", "glb")).lstrip(".").upper()
        all_items.append({
            "file_number":  fn,
            "name":         meta.get("name", fn),
            "format":       fmt,
            "formats":      [fmt],
            "bindable":     True,
            "bounding_box": meta.get("bounding_box", {}),
            "download_url": meta.get("download_url", ""),
            "cover_url":    "",
            "ue_path":      meta.get("ue_path", ""),
            "_source":      None,
        })

    # 模拟分页
    if q:
        ql = q.lower()
        all_items = [i for i in all_items if ql in i["name"].lower() or ql in i["file_number"].lower()]
    if category:
        # MOCK_ASSETS 没有分类，不过滤
        pass

    total = len(all_items)
    start = (page - 1) * size
    paged = all_items[start:start + size]

    return jsonify({
        "items":   paged,
        "total":   total,
        "page":    page,
        "size":    size,
        "_source": "mock",
    })

@app.route('/api/v2/assets/bind', methods=['POST'])
def bind_asset():
    """
    绑定资产到 ObjectType。

    支持两种数据源：
      - ArtStudio：file_number 是数字 ID（如 "322966478972260352"）
      - MOCK_ASSETS：file_number 是语义标识（如 "SM_Rack_01a_Shelf"）

    Body: { "object_type_rid": str, "file_number": str }
    """
    data = request.json or {}
    rid = data.get("object_type_rid")
    file_number = data.get("file_number", "").strip()

    if not rid or not file_number:
        return jsonify({"error": "object_type_rid and file_number are required"}), 400
    if rid not in _object_types:
        return jsonify({"error": "ObjectType not found"}), 404

    if data.get("source") == "ue_catalog":
        from ue_asset_catalog.service import AssetCatalogError
        try:
            result = ue_asset_catalog_service.bind_type(data)
            _refresh_object_types_after_overlay_save()
            return jsonify(result)
        except AssetCatalogError as exc:
            return jsonify({"error": exc.code, "message": str(exc)}), exc.status

    # ── 判断数据源 ─────────────────────────────────────────────
    asset_meta = None
    is_from_studio = False
    name = ""

    # 先查 ArtStudio（数字 ID）
    artstudio_detail = None
    if file_number.isdigit():
        artstudio_detail = artstudio_client.fetch_detail(file_number)
        if artstudio_detail:
            name = artstudio_detail.get("name", "")
            is_from_studio = True

    # 再查 MOCK_ASSETS（语义标识）
    if not is_from_studio:
        asset_meta = MOCK_ASSETS.get(file_number)
        if asset_meta:
            name = asset_meta.get("name", "")

    # UE 已 cook 资产：只适合已经被项目打包进 pak 的 /Game 或 /Engine 资产。
    is_ue_cooked_asset = file_number.startswith("/Game/") or file_number.startswith("/Engine/")

    # 本地运行时 glb/gltf：不在资产库里，UE 侧由 glTFRuntime 从 ModelsDir 直接加载。
    runtime_model_name = ""
    runtime_warning = None
    is_local_runtime = False
    if not is_from_studio and asset_meta is None and not is_ue_cooked_asset:
        runtime_model_name, runtime_warning = _normalize_runtime_model_name(file_number)
        is_local_runtime = bool(runtime_model_name)
        if is_local_runtime:
            file_number = runtime_model_name

    # 3.3：ArtStudio 资产 → 解析 glb + 版本，组装稳定标识 artstudio:{id}:v{n}
    # 本期仅支持 glb；fbx/usd 等拒绝、不写绑定。
    artstudio_stable_id = None
    artstudio_reject = None
    if is_from_studio:
        glb = artstudio_client.pick_glb_file(artstudio_detail)
        if glb:
            artstudio_stable_id = artstudio_client.make_stable_id(file_number, artstudio_detail["version"])
        else:
            artstudio_reject = "该资产暂不支持（本期仅支持 glb 模型，fbx/usd 待格式转换上线）"

    valid = (is_from_studio and artstudio_stable_id) or asset_meta is not None or is_local_runtime or is_ue_cooked_asset
    if artstudio_reject:
        warning = artstudio_reject
    elif runtime_warning:
        warning = runtime_warning
    elif is_ue_cooked_asset:
        warning = "这是 UE 已打包资产引用。PIE 可见不代表打包后可见；请确认该资产目录已加入 Cook，否则 exe 会显示占位盒。"
    else:
        warning = None if valid else f"资产库中未找到编号 '{file_number}'，请确认后再绑定。"

    # ── UE 资产路径 ────────────────────────────────────────────
    ue_asset_path = data.get("ue_asset_path", "").strip()
    if artstudio_stable_id:
        ue_asset_path = artstudio_stable_id            # ArtStudio：稳定标识优先
    elif not ue_asset_path and asset_meta:
        ue_asset_path = asset_meta.get("ue_path", "")  # 从 MOCK_ASSETS 自动预填
    elif not ue_asset_path and is_local_runtime:
        ue_asset_path = file_number                    # 本地 glb 直连：UE 路径即文件名
    elif not ue_asset_path and is_ue_cooked_asset:
        ue_asset_path = file_number                    # UE 已 cook 资产：直接下发 /Game 或 /Engine 引用

    # ── 写入绑定：只有校验通过的路径才写库，避免错误路径污染 ObjectType ───────
    if valid:
        _object_types[rid]["asset_id"] = file_number
        _object_types[rid]["ue_asset_path"] = ue_asset_path
        _persist_active_project()   # 资产绑定写回当前项目，重启不丢

    return jsonify({
        "object_type_rid": rid,
        "file_number":     file_number,
        "valid":           valid,
        "warning":         warning,
        "name":            name,
        "format":          asset_meta.get("format", "") if asset_meta else "",
        "bounding_box":    asset_meta.get("bounding_box", {}) if asset_meta else {},
        "ue_asset_path":   ue_asset_path,
        "_source":         "studio" if is_from_studio else ("mock" if asset_meta else ("ue_cooked" if is_ue_cooked_asset else ("local" if is_local_runtime else None))),
    })


@app.route('/api/v2/assets/download', methods=['GET'])
def download_artstudio_asset():
    """
    3.3：ArtStudio glb 下载代理。UE → Flask → S3 流式转发，隐藏 presigned/token。
    入参 id=ArtStudio 资产数字 id、version=绑定版本；只转发 glb。
    """
    from flask import Response, stream_with_context
    asset_id = request.args.get("id", "").strip()
    if not asset_id:
        return jsonify({"error": "缺少 id"}), 400

    binding_ok, binding_info = check_request_matches_active(project_store, request)
    if not binding_ok:
        return jsonify(binding_info), 403

    version_text = request.args.get("version", "").strip()
    expected_version = None
    if version_text:
        try:
            expected_version = int(version_text)
        except ValueError:
            return jsonify({"error": "invalid_version", "message": "模型版本号无效。"}), 400
        if expected_version < 1:
            return jsonify({"error": "invalid_version", "message": "模型版本号无效。"}), 400

    # 版本校验并入下面这一次调用：它内部本来就要拉一次详情，详情里就带版本号。
    # 以前这里先单独 get_version 再 open_download_stream，等于两次外网往返；
    # 而 UE 下载必带 version（TwinInstance.cpp 拼的就是 ?id=..&version=..），
    # 于是每次换模型都要赌两次网络，任一次撞上延迟尖峰就 404、UE 显示占位立方体。
    upstream, filename, info = artstudio_client.open_download_stream(
        asset_id, expected_version
    )
    if upstream is None:
        if info.get("reason") == "version_mismatch":
            # 资产更新了，不是没了——保持 409 语义，让前端提示重新选模型。
            return jsonify({
                "error": "asset_version_changed",
                "message": "ArtStudio 模型版本已更新，请重新选择该模型后再试。",
                "expected_version": expected_version,
                "current_version": info.get("current_version"),
            }), 409
        return jsonify({
            "error": f"资产 {asset_id} 无 glb 文件或不可达",
            "reason": info.get("reason"),
        }), 404

    def _gen():
        try:
            for chunk in upstream.iter_content(chunk_size=65536):
                if chunk:
                    yield chunk
        finally:
            upstream.close()

    # Content-Disposition 必须 latin-1：用 ASCII 安全名（id.glb），
    # 中文 displayName 经 RFC 5987 的 filename* 传递，避免 UnicodeEncodeError。
    from urllib.parse import quote
    resp = Response(stream_with_context(_gen()), content_type="model/gltf-binary")
    resp.headers["Content-Disposition"] = (
        f"inline; filename=\"{asset_id}.glb\"; filename*=UTF-8''{quote(filename)}"
    )
    if upstream.headers.get("Content-Length"):
        resp.headers["Content-Length"] = upstream.headers["Content-Length"]
    return resp


@app.route('/api/v2/assets/resolve', methods=['GET'])
def resolve_asset():
    """通过 file_number 获取资产元数据（先查 ArtStudio，再查 MOCK_ASSETS）。"""
    file_number = request.args.get("file_number", "")
    if not file_number:
        return jsonify({"error": "file_number is required"}), 400

    # 先查 ArtStudio
    if file_number.isdigit():
        detail = artstudio_client.fetch_detail(file_number)
        if detail:
            return jsonify({
                "valid": True,
                "file_number": file_number,
                "name": detail.get("name", ""),
                "_source": "studio",
            })

    # 再查 MOCK_ASSETS
    asset = MOCK_ASSETS.get(file_number)
    if not asset:
        return jsonify({"error": f"Asset '{file_number}' not found", "valid": False}), 404
    return jsonify({"valid": True, **asset, "_source": "mock"})


# ═══════════════════════════════════════════════════════════════
# 2.3 API — 实例管理 (Instance Lifecycle)
# ═══════════════════════════════════════════════════════════════

@app.route('/api/v2/instances', methods=['GET'])
def list_instances():
    """
    获取当前激活数据集下的实例清单（含在线状态）。
    实例按其 object_type_rid 是否属于当前类型库（_object_types）过滤：
    切换数据集后，不属于当前数据集的实例自动隐藏（不删除，切回即恢复）。
    """
    all_inst = instance_store.list_all()
    visible = [i for i in all_inst if i["object_type_rid"] in _object_types]
    runtime_status = get_runtime_status(project_store.get_active_id())
    items = enrich_instances_with_realtime_channel(visible, runtime_status)
    for item in items:
        if item["object_type_rid"] == SCENERY_RID:
            item["object_type_name"] = SCENERY_NAME
            if item.get("hierarchy_path") == ["场景对象"]:
                item["hierarchy_path"] = [SCENERY_NAME]
    # NEW-16: placed lights are listed on the environment page, not with devices.
    return jsonify([item for item in items if item["object_type_rid"] != PLACED_LIGHT_RID])

@app.route('/api/v2/instances', methods=['POST'])
def spawn_instance():
    """
    投产新实例。
    Body: { "instance_id": str, "object_type_rid": str,
            "initial_position": {"x": float, "y": float, "z": float} }
    """
    data = request.json or {}
    instance_id = data.get("instance_id", "").strip()
    object_type_rid = data.get("object_type_rid", "").strip()
    initial_position = data.get("initial_position", {"x": 0, "y": 0, "z": 0})

    if not instance_id:
        return jsonify({"error": "instance_id is required"}), 400
    if not object_type_rid:
        return jsonify({"error": "object_type_rid is required"}), 400
    if object_type_rid not in _object_types:
        return jsonify({"error": f"ObjectType '{object_type_rid}' not found"}), 404
    if not _object_types[object_type_rid].get("injected_interfaces"):
        return jsonify({"error": "该 ObjectType 尚未挂载任何三维接口，请先在本体注入中心配置。"}), 400

    existing = instance_store.get_raw_state(instance_id)
    if existing is not None:
        return jsonify({"error": f"实例 ID '{instance_id}' 已存在"}), 409

    metadata = {
        "display_name": data.get("display_name") or instance_id,
        "hierarchy_path": data.get("hierarchy_path"),
        "classification_status": data.get("classification_status") or "confirmed",
    }
    expected = data.get("expected_project_id")
    try:
        inst = instance_store.spawn(instance_id, object_type_rid, initial_position,
                                    render_config=_build_render_config(object_type_rid),
                                    metadata=metadata, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "spawned", "instance": inst}), 201

@app.route('/api/v2/instances/<path:instance_id>', methods=['DELETE'])
@app.route('/api/v2/instances/<path:instance_id>/delete', methods=['POST', 'DELETE'])
def delete_instance(instance_id):
    """销毁实例"""
    expected = (request.get_json(silent=True) or {}).get("expected_project_id")
    try:
        removed = instance_store.remove(instance_id, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    if removed:
        return jsonify({"status": "removed", "id": instance_id})
    return jsonify({"error": "Instance not found"}), 404

@app.route('/api/v2/instances/<path:instance_id>', methods=['GET'])
def get_instance(instance_id):
    """获取单实例信息（仅限当前激活数据集内的实例）"""
    raw = instance_store.get_raw_state(instance_id)
    if raw is None:
        return jsonify({"error": "Instance not found"}), 404
    meta = instance_store.get_instance_metadata(instance_id)
    # 数据集隔离：类型不在当前数据集时按 404 处理（与 list 行为一致）
    if meta and meta.get("object_type_rid") not in _object_types:
        return jsonify({"error": "Instance not found"}), 404
    return jsonify({"id": instance_id, **(meta or {}), "raw_state": raw})


# ═══════════════════════════════════════════════════════════════
# 2.3 API — 状态快照 & Override
# ═══════════════════════════════════════════════════════════════

def _build_render_config(object_type_rid):
    """
    从当前 _object_types 抓取该类型的接口/资产配置，冻结成一份快照。
    spawn 时写进实例的 render_config，使快照生成不再依赖易失的 _object_types
    （A 方案：配置随实例走，场景文件可独立移植）。
    """
    ot = _object_types.get(object_type_rid, {})
    asset_id = ot.get("asset_id") or ""
    asset_meta = MOCK_ASSETS.get(asset_id, {})
    return {
        "injected_interfaces": list(ot.get("injected_interfaces", [])),
        "interface_configs": dict(ot.get("interface_configs") or {}),
        # Keep the profile in the existing render_config extension point so
        # newly spawned instances carry a portable, type-level route snapshot.
        "presentation_profile": profile_from_object_type(ot),
        "asset_id": asset_id,
        "ue_asset_path": ot.get("ue_asset_path") or asset_meta.get("ue_path") or asset_id,
        "container_blueprint_id": ot.get("container_blueprint_id") or "",
        "container_slot": ot.get("container_slot") or "primary",
        "object_type_name": ot.get("name", object_type_rid),
    }


def _is_assembly_render_config(config):
    """Whether an instance freezes an assembly_v1 composite representation."""
    return isinstance(config, dict) and (
        "render_parts" in config or "assembly_signature" in config
    )


def _resolve_instance_render_assets(raw, config, object_type, asset_catalog):
    """Resolve model fields using instance override, type default, then assembly."""
    config = config if isinstance(config, dict) else {}
    object_type = object_type if isinstance(object_type, dict) else {}
    asset_catalog = asset_catalog if isinstance(asset_catalog, dict) else {}
    override = config.get("model_override") if isinstance(config, dict) else None
    if isinstance(override, dict) and (
        override.get("ue_asset_path") or override.get("asset_id")
    ):
        asset_id = override.get("asset_id") or raw.get("asset_id", "")
        return asset_id, override.get("ue_asset_path") or asset_id

    asset_id = object_type.get("asset_id") or ""
    asset_meta = asset_catalog.get(asset_id, {})
    ue_asset_path = object_type.get("ue_asset_path") or asset_meta.get("ue_path") or asset_id
    if asset_id or ue_asset_path:
        return asset_id, ue_asset_path

    if _is_assembly_render_config(config):
        asset_id = config.get("asset_id") or raw.get("asset_id", "")
        return asset_id, config.get("ue_asset_path") or asset_id

    asset_id = config.get("asset_id") or raw.get("asset_id", "")
    return asset_id, config.get("ue_asset_path") or asset_id


def _build_representable_interface(
    ue_asset_path,
    asset_id,
    is_visible,
    config=None,
    container_config=None,
):
    """Build I3D_Representable while preserving assembly data byte-for-byte logically."""
    payload = {
        "asset_id": ue_asset_path,
        "file_number": asset_id,
        "is_visible": is_visible,
    }
    if isinstance(config, dict):
        # Do not reshape, filter, or infer part transforms here. UE exported these
        # values in its own coordinate contract and must receive them unchanged.
        if "render_parts" in config:
            payload["render_parts"] = config["render_parts"]
        if "assembly_signature" in config:
            payload["assembly_signature"] = config["assembly_signature"]
    if not _is_assembly_render_config(config) and isinstance(container_config, dict):
        container_path = container_config.get("container_blueprint_id") or ""
        if container_config.get("enabled") and container_path:
            payload["container_blueprint_id"] = container_path
            payload["container_slot"] = container_config.get("container_slot") or "primary"
    return payload


class _SnapshotContext:
    """Abstract snapshot data source over active project OR a loaded by-pid project.
    3.5：UE 请求按 UE-ID 路由到它绑的项目（可能不是当前激活），需要这层抽象。"""
    def __init__(self, get_raw_state, get_inst_meta, get_render_config,
                 object_types, media_policy):
        self.get_raw_state = get_raw_state
        self.get_inst_meta = get_inst_meta
        self.get_render_config = get_render_config
        self.object_types = object_types
        self.media_policy = media_policy or {}


def _active_snapshot_context():
    return _SnapshotContext(
        get_raw_state=instance_store.get_raw_state,
        get_inst_meta=instance_store.get_instance_metadata,
        get_render_config=lambda iid: instance_store.get_render_config(iid) or {},
        object_types=_object_types,
        media_policy=(project_store.get_active() or {}).get("media_policy") or {},
    )


def _project_snapshot_context(project):
    """从任意项目 dict 构造快照上下文（不改任何激活态）。"""
    insts = project.get("instances") or {}

    def get_meta(iid):
        r = insts.get(iid) or {}
        return {"id": iid, **{k: v for k, v in r.items() if k != "raw_state"}}

    def get_raw(iid):
        r = insts.get(iid)
        if not r or "raw_state" not in r:
            return None
        return dict(r["raw_state"])

    def get_render(iid):
        r = insts.get(iid)
        return dict(r.get("render_config") or {}) if r else {}

    return _SnapshotContext(
        get_raw_state=get_raw,
        get_inst_meta=get_meta,
        get_render_config=get_render,
        object_types=project.get("object_types") or {},
        media_policy=project.get("media_policy") or {},
    )


def _iter_instance_ids(project, zone=None):
    """按 zone 过滤某项目下的实例 id。"""
    insts = project.get("instances") or {}
    if zone is None:
        return list(insts.keys())
    return [iid for iid, r in insts.items() if isinstance(r, dict) and r.get("zone_id") == zone]


def _build_snapshot(instance_id, ctx=None):
    """
    将 raw_state 组装为标准接口格式快照。
    优先使用实例自带的 render_config（spawn 时冻结）；老实例无此字段时
    回退到当前 object_types，并沿用"类型不在激活数据集则隐藏"的旧逻辑。

    ctx=None → 使用当前激活项目（旧行为，保持兼容）。
    ctx=<_SnapshotContext> → 按上下文读（3.5 UE 按 UE-ID 路由用）。
    """
    if ctx is None:
        ctx = _active_snapshot_context()
    raw = ctx.get_raw_state(instance_id)
    if raw is None:
        return None

    inst_meta = ctx.get_inst_meta(instance_id) or {}
    ot_rid = inst_meta.get("object_type_rid", "")

    cfg = ctx.get_render_config(instance_id) or {}
    if ot_rid in ctx.object_types:
        # 类型在项目类型表 → 用实时配置：绑定资产/换模型立即生效（不被 spawn 时的快照锁死）
        ot = ctx.object_types[ot_rid]
        injected = ot.get("injected_interfaces", [])
        # 3.3.3: explicit instance override wins; otherwise the live type
        # default wins; a migrated assembly is the preserved fallback.
        effective_model = resolve_effective_model(
            raw,
            cfg,
            ot,
            MOCK_ASSETS,
        )
        asset_id = effective_model["asset_id"]
        ue_asset_path = effective_model["ue_asset_path"]
        assembly_config = cfg if effective_model["mode"] == "original_assembly" else None
        container_config = resolve_effective_container(cfg, ot, effective_model)
        ot_name = ot.get("name", ot_rid)
    elif cfg:
        # 类型已不在当前数据集（场景被切走/移植到别的后端）→ 回退实例冻结的配置
        injected = cfg.get("injected_interfaces", [])
        effective_model = resolve_effective_model(raw, cfg, {}, MOCK_ASSETS)
        asset_id = effective_model["asset_id"]
        ue_asset_path = effective_model["ue_asset_path"]
        assembly_config = cfg if effective_model["mode"] == "original_assembly" else None
        container_config = resolve_effective_container(cfg, {}, effective_model)
        ot_name = cfg.get("object_type_name", ot_rid)
    else:
        # 无配置可用 → 隐藏，避免给 UE 推空接口
        return None

    # ArtStudio bindings stay as stable identifiers in the snapshot.  PIE and
    # packaged executables download through the backend proxy and keep their
    # own project-local Saved/ModelCache; the backend is not tied to one UE
    # project's Models directory.

    now = time.time()
    # 注意别写成 .get("last_seen", 0)：ue_migrated 实例的该键存在但值为 None，
    # 默认值不会生效，None 参与减法会让快照接口整个 500（UE 侧直接断流）。
    last_seen = inst_meta.get("last_seen")
    online = last_seen is not None and (now - last_seen) < 3.0

    interfaces = {}

    if "I3D_Representable" in injected:
        interfaces["I3D_Representable"] = _build_representable_interface(
            ue_asset_path,
            asset_id,
            raw.get("is_loaded", True),
            assembly_config,
            container_config,
        )

    if "I3D_Spatial" in injected:
        interfaces["I3D_Spatial"] = {
            "translation_x": raw.get("translation_x", 0.0),
            "translation_y": raw.get("translation_y", 0.0),
            "translation_z": raw.get("translation_z", 0.0),
            "rotation_x":    raw.get("rotation_x", 0.0),
            "rotation_y":    raw.get("rotation_y", 0.0),
            "rotation_z":    raw.get("rotation_z", 0.0),
            "scale_x":       raw.get("scale_x", 1.0),
            "scale_y":       raw.get("scale_y", 1.0),
            "scale_z":       raw.get("scale_z", 1.0),
        }

    label_source = ot if ot_rid in ctx.object_types else cfg
    label_text = resolve_label(label_source, {**inst_meta, "id": instance_id}, raw)
    # OPT-03: "显示模型" belongs to every instance that has a model, so the
    # legacy I3D_Visual projection is sent whenever the model capability is on.
    # Old fixed material variants were test-only settings and are no longer
    # honoured; state-driven materials come from I3D_Presentation instead.
    if "I3D_Visual" in injected or "I3D_Representable" in injected:
        interfaces["I3D_Visual"] = {
            "ui_label_content": label_text,
            "material_variant": "normal",
            "is_visible": raw.get("is_visible", True)
        }

    if "I3D_Behavioral" in injected:
        interfaces["I3D_Behavioral"] = {
            "animation_state":  raw.get("animation_state", "idle"),
            "fx_trigger":       raw.get("fx_trigger", ""),
            "ui_label_content": label_text
        }

    if "I3D_Behavioral" in injected or "I3D_Presentation" in injected:
        # A live type profile wins while the type exists.  Only an instance
        # whose type left the active project uses its frozen render_config
        # profile; deleting a live profile must not resurrect stale config.
        profile_source = ot if ot_rid in ctx.object_types else cfg
        profile = profile_from_object_type(profile_source)
        presentation = build_presentation(instance_id, raw, profile)
        for route in presentation.get("resolution", {}).get("channels", {}).values():
            resource = get_presentation_resource(route.get("resource_id", ""))
            if resource:
                route["display_name"] = resource["display_name"]
        interfaces["I3D_Presentation"] = presentation
        # Keep the legacy projections present for clients that only understand
        # the old interfaces, while marking the new authority explicitly.
        if "I3D_Visual" in interfaces:
            interfaces["I3D_Visual"]["presentation_revision"] = presentation.get("presentation_revision", 0)
            interfaces["I3D_Visual"]["presentation_authoritative"] = True
        if "I3D_Behavioral" in interfaces:
            interfaces["I3D_Behavioral"]["presentation_revision"] = presentation.get("presentation_revision", 0)
            interfaces["I3D_Behavioral"]["presentation_authoritative"] = True

    if "I3D_Overlay" in injected:
        try:
            overlay_type = ot if ot_rid in ctx.object_types else {
                "rid": ot_rid,
                "name": ot_name,
                "injected_interfaces": injected,
                "interface_configs": cfg.get("interface_configs") or {},
            }
            overlay_instance = dict(inst_meta)
            overlay_instance["render_config"] = cfg
            overlay_instance["raw_state"] = raw
            overlay_payload = overlay_service.resolve_instance_interface(
                overlay_type,
                overlay_instance,
                raw_state=raw,
                online=online,
                project_media_policy=ctx.media_policy,
            )
            if overlay_payload is not None:
                interfaces["I3D_Overlay"] = overlay_payload
        except Exception as overlay_error:
            print(f"[overlay] snapshot resolve failed instance={instance_id}: {overlay_error}")

    interfaces.update(placed_light_interfaces(ot_rid, cfg, inst_meta.get("zone_id")))

    if ot_rid == SCENERY_RID:
        ot_name = SCENERY_NAME
    hierarchy_path = inst_meta.get("hierarchy_path") or [ot_name]
    if ot_rid == SCENERY_RID and hierarchy_path == ["场景对象"]:
        hierarchy_path = [SCENERY_NAME]
    if not isinstance(hierarchy_path, list):
        hierarchy_path = [str(hierarchy_path)]

    return {
        "instanceId":      instance_id,
        "objectTypeRid":   ot_rid,
        "objectTypeName":  ot_name,
        "displayName":     inst_meta.get("display_name") or instance_id,
        "hierarchyPath":   [str(p) for p in hierarchy_path if str(p).strip()],
        "sourceFolderPath": inst_meta.get("source_folder_path", ""),
        "sourceAssetPath": inst_meta.get("source_asset_path", ""),
        "classificationStatus": inst_meta.get("classification_status", "confirmed"),
        "classificationKey": inst_meta.get("classification_key", ""),
        "runtimeEditor": {
            "spatialEditable": bool(raw.get("runtime_spatial_editable", True)),
            "stateHash": runtime_edit_state_hash(raw),
        },
        "timestamp":       now,
        "online":          online,
        "raw_state":       raw,
        "interfaces":      interfaces,
        "injected_interfaces": injected
    }

@app.route('/api/v2/state/snapshot', methods=['GET'])
def get_state_snapshot():
    """获取指定实例经接口映射后的表现值快照。3.5：按 UE-ID 路由到它绑的项目。"""
    from ue_project_binding import resolve_project_for_ue
    instance_id = request.args.get('id')
    if not instance_id:
        return jsonify({"error": "Missing instance id"}), 400
    pid, ok, info = resolve_project_for_ue(project_store, request)
    if not ok:
        return jsonify(info), 403
    ctx = None
    if pid is not None:
        # The active PG project is already fully materialized in memory.  Reading it
        # again reconstructs every instance and render part from PostgreSQL, which can
        # stall the single-process development server for large UE scenes.
        active_id = project_store.get_active_id()
        if pid == active_id:
            ctx = _active_snapshot_context()
        else:
            project = project_store.read_project(pid)
            if project is None:
                return jsonify({"error": "project_gone", "project_id": pid}), 410
            ctx = _project_snapshot_context(project)
    snap = _build_snapshot(instance_id, ctx=ctx)
    if snap is None:
        return jsonify({"error": "Instance not found"}), 404
    return jsonify(snap)

@app.route('/api/v2/state/snapshots', methods=['GET'])
def get_all_snapshots():
    """
    获取实例快照（3D 渲染端批量轮询用）。
    ?zone=<zone_id>（兼容旧 ?scene=）只返回该分区实例；不传则返回项目全部。
    FR-3：一分区一 TwinSceneManager，各自按 zone 拉取、互不串台。
    3.5：UE 请求按 UE-ID→pid 索引路由到它绑的项目；Web 请求继续走激活项目。
    """
    from ue_project_binding import resolve_project_for_ue
    pid, ok, info = resolve_project_for_ue(project_store, request)
    if not ok:
        return jsonify(info), 403
    zone = request.args.get('zone') or request.args.get('scene') or None
    result = []
    if pid is None:
        # Web 请求 → 走激活项目（旧路径）
        for iid in instance_store.get_all_ids(zone):
            snap = _build_snapshot(iid)
            if snap:
                result.append(snap)
    else:
        # UE 请求 → 按其绑的项目读，切激活不影响
        if pid == project_store.get_active_id():
            # Fast path for the common PIE case: reuse the active in-memory stores.
            # Non-active UE bindings still use the project-specific context below.
            for iid in instance_store.get_all_ids(zone):
                snap = _build_snapshot(iid)
                if snap:
                    result.append(snap)
        else:
            project = project_store.read_project(pid)
            if project is None:
                return jsonify({"error": "project_gone", "project_id": pid}), 410
            ctx = _project_snapshot_context(project)
            for iid in _iter_instance_ids(project, zone):
                snap = _build_snapshot(iid, ctx=ctx)
                if snap:
                    result.append(snap)
    return jsonify(result)

@app.route('/api/v2/state/override', methods=['POST'])
def override_state():
    """
    手动 Override 指定实例的属性值（调试用）。
    Body: { "instance_id": str, "patch": { field: value, ... } }
    3.5：UE 请求按 UE-ID 路由；只允许写到当前激活项目（非激活 → 409）
    """
    data = request.json or {}
    instance_id = data.get("instance_id")
    patch = data.get("patch", {})
    if not instance_id:
        return jsonify({"error": "instance_id is required"}), 400

    from ue_project_binding import resolve_project_for_ue as _ue_resolve
    pid, ok, info = _ue_resolve(project_store, request)
    if not ok:
        return jsonify(info), 403
    if pid is not None and pid != project_store.get_active_id():
        return jsonify({
            "error": "ue_project_not_active",
            "message": "UE 所绑项目非当前激活项目；只有激活项目可写入。请在 Web UI 激活后重试。",
            "ue_project_id": pid,
            "active_project_id": project_store.get_active_id(),
        }), 409

    # 类型转换：数值字段强制 float
    numeric_fields = {
        'translation_x', 'translation_y', 'translation_z',
        'rotation_x', 'rotation_y', 'rotation_z',
        'scale_x', 'scale_y', 'scale_z'
    }
    for k, v in patch.items():
        if k in numeric_fields:
            try:
                patch[k] = float(v)
            except (ValueError, TypeError):
                pass
        if k in ('is_visible', 'is_loaded', 'runtime_spatial_editable') and isinstance(v, str):
            patch[k] = v.lower() not in ('false', '0', 'no')

    expected = data.get("expected_project_id")
    try:
        success = instance_store.update_raw_state(
            instance_id, patch, persist=True, expected_project_id=expected
        )
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    if not success:
        return jsonify({"error": "Instance not found"}), 404

    snap = _build_snapshot(instance_id)
    return jsonify({"status": "ok", "snapshot": snap})


@app.route('/api/v2/state/writeback', methods=['POST'])
def writeback_state():
    """
    FR-5：UE→ontotwin 空间回写。把 UE 端调整后的空间变换（UE cm）落回真源。
    Body: { "instance_id": str, "transform": { tx,ty,tz, rx,ry,rz, sx,sy,sz } }
    绑定 CAD 构件的实例逆变换回规范系写构件真源；自由实例直接写 raw_state。
    传输中立：编辑器回写与未来 runtime 拖拽回写共用本端点。
    """
    data = request.json or {}
    instance_id = data.get("instance_id")
    transform = data.get("transform") or {}
    if not instance_id:
        return jsonify({"error": "instance_id is required"}), 400

    # 3.5：UE 请求按 UE-ID 路由；只允许写到当前激活项目
    # 语义："已经打开的读取不受影响；激活的能修改" —— 非激活项目 UE-Y 想改 → 409
    from ue_project_binding import resolve_project_for_ue as _ue_resolve
    pid, ok, info = _ue_resolve(project_store, request)
    if not ok:
        return jsonify(info), 403
    if pid is not None and pid != project_store.get_active_id():
        return jsonify({
            "error": "ue_project_not_active",
            "message": "UE 所绑项目非当前激活项目；只有激活项目可写入。请在 Web UI 激活后重试。",
            "ue_project_id": pid,
            "active_project_id": project_store.get_active_id(),
        }), 409

    expected = data.get("expected_project_id")
    try:
        ok, info = apply_writeback(instance_store, instance_id, transform, persist=True,
                                   expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    if not ok:
        return jsonify({"status": "error", **info}), 404
    snap = _build_snapshot(instance_id)
    return jsonify({"status": "ok", "writeback": info, "snapshot": snap})


@app.route('/api/v2/state/writeback/preview-batch', methods=['POST'])
def writeback_editor_preview():
    from preview_writeback import commit_preview, PreviewConflict
    from part_transform_writeback import PartTransformWritebackError
    allowed, info, status = check_request_can_write_active(project_store, request)
    if not allowed:
        return jsonify(info), status
    data = request.get_json(silent=True)
    try:
        count = commit_preview(getattr(g, "ontotwin_project_store", project_store.base), data.get("changes") if isinstance(data, dict) else None)
    except (PreviewConflict, PartTransformWritebackError) as error:
        return jsonify(error.response()), error.status
    return jsonify(status="ok", count=count)


@app.route('/api/v2/state/writeback/batch', methods=['POST'])
def writeback_state_batch():
    """原子保存一个 Runtime Editor 会话，最多包含 100 个实例。"""
    bind_ok, bind_info, bind_status = check_request_can_write_active(project_store, request)
    if not bind_ok:
        return jsonify(bind_info), bind_status

    data = request.json or {}
    ok, info, status = apply_batch_writeback(instance_store, data.get("changes"), max_changes=100)
    if not ok:
        return jsonify({"status": "error", **info}), status

    snapshots = []
    for change in data.get("changes") or []:
        snapshot = _build_snapshot(change.get("instance_id"))
        if snapshot is not None:
            snapshots.append(snapshot)
    return jsonify({
        "status": "ok",
        "count": info["count"],
        "writebacks": info["results"],
        "snapshots": snapshots,
    })


@app.route('/api/v2/state/material-writeback', methods=['POST'])
def material_writeback_state():
    """Atomically persist editor-preview material overrides for assembly parts."""
    bind_ok, bind_info, bind_status = check_request_can_write_active(project_store, request)
    if not bind_ok:
        return jsonify(bind_info), bind_status

    data = request.json or {}
    try:
        ok, info, status = apply_material_writeback(
            instance_store,
            data.get("changes"),
            expected_project_id=data.get("expected_project_id"),
        )
    except ProjectMismatch as error:
        return jsonify({
            "status": "error",
            "error": "project_changed",
            "expected": error.expected,
            "actual": error.actual,
        }), 409
    if not ok:
        return jsonify({"status": "error", **info}), status

    snapshots = []
    for instance_id in info["instance_ids"]:
        snapshot = _build_snapshot(instance_id)
        if snapshot is not None:
            snapshots.append(snapshot)
    return jsonify({
        "status": "ok",
        "instance_count": info["instance_count"],
        "part_count": info["part_count"],
        "component_sync_count": info["component_sync_count"],
        "snapshots": snapshots,
    })


@app.route('/api/v2/state/render-part-writeback', methods=['POST'])
def render_part_writeback_state():
    """Atomically persist relative transforms edited on assembly child parts."""
    bind_ok, bind_info, bind_status = check_request_can_write_active(project_store, request)
    if not bind_ok:
        return jsonify(bind_info), bind_status

    data = request.json or {}
    try:
        ok, info, status = apply_part_transform_writeback(
            instance_store,
            data.get("changes"),
            expected_project_id=data.get("expected_project_id"),
        )
    except ProjectMismatch as error:
        return jsonify({
            "status": "error",
            "error": "project_changed",
            "expected": error.expected,
            "actual": error.actual,
        }), 409
    if not ok:
        return jsonify({"status": "error", **info}), status

    snapshots = []
    for instance_id in info["instance_ids"]:
        snapshot = _build_snapshot(instance_id)
        if snapshot is not None:
            snapshots.append(snapshot)
    return jsonify({
        "status": "ok",
        "instance_count": info["instance_count"],
        "part_count": info["part_count"],
        "component_sync_count": info["component_sync_count"],
        "writebacks": info["results"],
        "snapshots": snapshots,
    })


@app.route('/api/v2/scenes', methods=['GET'])
def list_scenes():
    """列出所有项目及其实例数（运维/清理用）。"""
    return jsonify({
        "active_project": project_store.get_active_id(),
        "projects": project_store.list_projects()
    })


@app.route('/api/v2/scene/clear', methods=['POST'])
def clear_scene():
    """
    清空一个场景的全部实例（内存 + 磁盘）。
    Body: { "scene": "<scene_id>" }  不传则清当前激活数据集对应的场景。
    清空后 UE 轮询会自动销毁这些（非编辑器预置的）实例。
    """
    before = len(project_store.get_all_ids())
    project_store.clear_instances()   # 清空当前激活项目的实例
    return jsonify({"status": "ok", "cleared": before})


# ═══════════════════════════════════════════════════════════════
# 3.0.1 实例绑定台 API（构件 ↔ 身份证号 → 铸造实例）
# 作用域：当前激活项目。构件来自坐标标定，实例由绑定铸造。
# ═══════════════════════════════════════════════════════════════

# 清单 CSV 表头归一化：中英文兼容
_ROSTER_HEADER_MAP = {
    "instance_id": "instance_id", "实例编号": "instance_id", "身份证号": "instance_id", "编号": "instance_id",
    "id": "instance_id", "资产编号": "instance_id",
    "type": "type", "类型": "type", "设备类型": "type",
    "name": "name", "名称": "name",
    "area": "area", "区域": "area", "位置": "area",
    "equip_id": "equip_id", "设备编号": "equip_id", "EQUIP_ID": "equip_id",
}


def _require_active_project():
    """无激活项目时返回 (None, 错误响应)。"""
    if project_store.get_active() is None:
        return None, (jsonify({"error": "当前无激活项目，请先在坐标标定保存构件"}), 400)
    return project_store.get_active(), None


@app.route('/api/v2/binding/components', methods=['GET'])
def binding_components():
    """当前项目的构件列表（含绑定状态）。"""
    active, err = _require_active_project()
    if err:
        return err
    comps = project_store.get_components()
    return jsonify({
        "project_id": active.get("id"),
        "components": list(comps.values()),
        "count": len(comps),
    })


@app.route('/api/v2/binding/components/<path:component_id>', methods=['DELETE'])
def binding_component_delete(component_id):
    """删除项目构件及其绑定关系；已经铸造的运行实例保持不变。"""
    _, err = _require_active_project()
    if err:
        return err
    removed = project_store.remove_component(component_id)
    if removed is None:
        return jsonify({"error": "构件不存在或已删除"}), 404
    return jsonify({
        "status": "deleted",
        "component_id": component_id,
        "bound_instance_id": removed.get("bound_instance_id"),
        "instance_preserved": True,
    })


@app.route('/api/v2/binding/roster', methods=['GET'])
def binding_roster_get():
    _, err = _require_active_project()
    if err:
        return err
    return jsonify({"roster": project_store.get_roster()})


@app.route('/api/v2/binding/roster', methods=['POST'])
def binding_roster_add():
    """手动新增/编辑清单行。Body: {entries:[{instance_id,...}]} 或单条 {instance_id,...}。"""
    _, err = _require_active_project()
    if err:
        return err
    data = request.json or {}
    entries = data.get("entries") or ([data] if data.get("instance_id") else [])
    entries = [dict(e, source=e.get("source", "manual")) for e in entries if e.get("instance_id")]
    if not entries:
        return jsonify({"error": "缺少 instance_id"}), 400
    project_store.add_roster_entries(entries)
    return jsonify({"status": "ok", "roster": project_store.get_roster()})


@app.route('/api/v2/binding/roster/upload', methods=['POST'])
def binding_roster_upload():
    """上传 CSV 解析入清单。表头中英文兼容，缺列容错。"""
    import csv as _csv
    import io as _io
    _, err = _require_active_project()
    if err:
        return err
    if 'file' not in request.files:
        return jsonify({"error": "未检测到上传文件"}), 400
    content = request.files['file'].read().decode('utf-8-sig')
    reader = _csv.DictReader(_io.StringIO(content))
    entries = []
    for row in reader:
        norm = {}
        for k, v in row.items():
            key = _ROSTER_HEADER_MAP.get((k or "").strip())
            if key and v is not None and str(v).strip():
                norm[key] = str(v).strip()
        if norm.get("instance_id"):
            norm["source"] = "upload"
            entries.append(norm)
    if not entries:
        return jsonify({"error": "未解析到有效行（至少需要『实例编号』列）"}), 400
    # multipart 上传：expected 走 form field（非 JSON body）。缺省不传则跳过、旧行为不变。
    # 校验下沉到 add_roster_entries 锁内、写之前，杜绝 handler 级 check-then-act 的 TOCTOU。
    expected = request.form.get("expected_project_id")
    try:
        project_store.add_roster_entries(entries, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok", "added": len(entries), "roster": project_store.get_roster()})


@app.route('/api/v2/binding/auto-number', methods=['POST'])
def binding_auto_number():
    """3.0.1.1：预览或原子完成自动编号、清单写入与构件绑定。"""
    _, err = _require_active_project()
    if err:
        return err
    data = request.get_json(silent=True)
    if request.data and data is None:
        return jsonify({"error": "invalid JSON body"}), 400
    data = data or {}
    if not isinstance(data, dict):
        return jsonify({"error": "JSON body must be an object"}), 400
    dry_run = data.get("dry_run", True)
    if not isinstance(dry_run, bool):
        return jsonify({"error": "dry_run must be a JSON boolean"}), 400
    component_ids = data.get("component_ids")
    if not isinstance(component_ids, list) or not component_ids:
        return jsonify({"error": "请至少选择一个需要自动编号的构件"}), 400
    try:
        result = project_store.auto_number_bind(
            prefix=data.get("prefix", "AUTO"),
            width=data.get("width", 4),
            component_ids=component_ids,
            dry_run=dry_run,
            expected_project_id=data.get("expected_project_id"),
        )
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    except ValueError as e:
        return jsonify({"error": str(e)}), 400
    return jsonify({"status": "preview" if dry_run else "ok", **result})


@app.route('/api/v2/binding/automatch', methods=['POST'])
def binding_automatch():
    """自动撮合建议（不落库）：构件 attribs.EQUIP_ID 精确匹配清单身份证号/EQUIP_ID。"""
    _, err = _require_active_project()
    if err:
        return err
    comps = project_store.get_components()
    roster = project_store.get_roster()
    # 清单索引：身份证号 / equip_id → instance_id
    by_id = {e["instance_id"]: e["instance_id"] for e in roster if e.get("instance_id")}
    by_equip = {e["equip_id"]: e["instance_id"] for e in roster if e.get("equip_id")}
    # 已被占用的身份证号
    taken = {c.get("bound_instance_id") for c in comps.values() if c.get("bound_instance_id")}
    suggestions = []
    for cid, c in comps.items():
        if c.get("bound_instance_id"):
            continue
        eq = (c.get("attribs") or {}).get("EQUIP_ID")
        if not eq:
            continue
        target = by_id.get(eq) or by_equip.get(eq)
        if target and target not in taken:
            suggestions.append({
                "component_id": cid, "instance_id": target,
                "reason": "EQUIP_ID 精确匹配", "score": 1.0,
            })
            taken.add(target)
    return jsonify({"suggestions": suggestions, "count": len(suggestions)})


@app.route('/api/v2/binding/bind', methods=['POST'])
def binding_bind():
    """绑定单条。Body: {component_id, instance_id}。"""
    _, err = _require_active_project()
    if err:
        return err
    data = request.json or {}
    expected = data.get("expected_project_id")
    try:
        ok, e = project_store.bind(
            data.get("component_id"),
            (data.get("instance_id") or "").strip(),
            expected_project_id=expected,
        )
    except ProjectMismatch as ex:
        return jsonify({"error": "project changed", "expected": ex.expected, "actual": ex.actual}), 409
    if not ok:
        return jsonify({"error": e}), 400
    return jsonify({"status": "ok"})


@app.route('/api/v2/binding/bind_batch', methods=['POST'])
def binding_bind_batch():
    """批量绑定（采纳自动撮合）。Body: {pairs:[{component_id,instance_id}]}。"""
    _, err = _require_active_project()
    if err:
        return err
    data = request.json or {}
    pairs = data.get("pairs") or []
    expected = data.get("expected_project_id")
    try:
        res = project_store.bind_batch(pairs, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok", **res})


@app.route('/api/v2/binding/unbind', methods=['POST'])
def binding_unbind():
    _, err = _require_active_project()
    if err:
        return err
    data = request.json or {}
    expected = data.get("expected_project_id")
    try:
        ok = project_store.unbind(data.get("component_id"), expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok" if ok else "noop"})


@app.route('/api/v2/binding/mint', methods=['POST'])
def binding_mint():
    """把已绑定构件铸造/同步为实例；支持 dry_run 预览与 expected_project_id 原子校验。"""
    _, err = _require_active_project()
    if err:
        return err
    # 严格 JSON 边界：有 JSON content-type 且 body 非空但畸形 → 400，不静默真写
    if request.content_type and 'application/json' in request.content_type and request.data:
        parsed = request.get_json(silent=True)
        if parsed is None:
            return jsonify({"error": "invalid JSON body"}), 400
        data = parsed
    else:
        data = {}
    dry_run = data.get("dry_run", False)
    if not isinstance(dry_run, bool):
        return jsonify({"error": "dry_run must be a JSON boolean"}), 400
    expected = data.get("expected_project_id")
    try:
        res = project_store.mint_instances(dry_run=dry_run, expected_project_id=expected)
    except ProjectMismatch as e:
        return jsonify({"error": "project changed", "expected": e.expected, "actual": e.actual}), 409
    return jsonify({"status": "ok", **res})


# ═══════════════════════════════════════════════════════════════
# 动态图谱数据：CSV 导入 / API 代理
# ═══════════════════════════════════════════════════════════════

# 内存缓存：最近一次通过 CSV 或 API 导入的自定义图谱数据
_custom_graph_data = None

# 数据集列表：第一个元素永远是内置 Demo
_datasets = [
    {
        "id": "demo",
        "name": "标准实践（内置 Demo）",
        "created_at": "built-in",
        "node_count": None,   # 延迟卡，初始化时填充
        "link_count": None,
        "graph_data": None    # None 表示使用 get_graph_data 的硬标编 Demo
    }
]
# 当前激活的数据集 ID
_active_dataset_id = "demo"


def _active_dataset_view():
    try:
        # 4.8 显式项目上下文就是当前项目的运行视图；不能再退回进程级
        # app_singleton.active_project_id / Demo，否则新建项目在旧页面会
        # 永远显示成“未激活”。
        return (
            getattr(g, "ontotwin_request_active_dataset_id", None)
            or getattr(g, "ontotwin_project_id", None)
            or _active_dataset_id
        )
    except RuntimeError:
        return _active_dataset_id


def _set_active_dataset_view(value):
    global _active_dataset_id
    try:
        if getattr(g, "ontotwin_project_id", None):
            g.ontotwin_request_active_dataset_id = value
            return
    except RuntimeError:
        pass
    _active_dataset_id = value


# ── 同步视图 ↔ ProjectStore ────────────────────────────────────────────────
# _datasets / _active_dataset_id / _object_types 是"当前激活项目"的内存视图；
# ProjectStore 是唯一事实来源(持久化+实例归属)。下面两个 helper 负责双向同步。

def _persist_active_project():
    """把当前 _object_types + 激活数据集 写回 ProjectStore 的激活项目并落盘。
    数据集层任何变更(发布/合并/激活/绑资产)后调用。demo 不持久化。"""
    if _active_dataset_view() == "demo":
        return
    active_id = _active_dataset_view()
    ds = next((d for d in _datasets if d.get("id") == active_id), None)
    # Materialize before replacing the store's dictionary. Keeping the request
    # proxy there makes its target point back to itself and exposes global types.
    saved_types = copy.deepcopy({rid: value for rid, value in _object_types.items()})
    if project_store.get_active_id() != active_id:
        # 目标项目可能还没有文件 → 建一个(create_project 会设为激活)
        if not project_store.activate(active_id):
            project_store.create_project(
                ds.get("name") if ds else active_id,
                object_types=saved_types,
                project_id=active_id,
                dataset=ds)
            return
    project_store.set_object_types(saved_types)
    if ds is not None:
        project_store.set_dataset(ds)


def _init_from_project_store():
    """启动时从 ProjectStore 恢复 _datasets / _active_dataset_id / _object_types。"""
    global _datasets, _active_dataset_id, _object_types
    index_by_id = {d["id"]: i for i, d in enumerate(_datasets) if d.get("id")}
    for ds in project_store.all_datasets():
        if not ds.get("id"):
            continue
        if ds["id"] in index_by_id:
            _datasets[index_by_id[ds["id"]]] = ds
        else:
            _datasets.append(ds)
            index_by_id[ds["id"]] = len(_datasets) - 1
    active_id = project_store.get_active_id()
    if active_id:
        _set_active_dataset_view(active_id)
        # 即使激活项目类型表为空，也必须覆盖默认内置类型，避免空项目回退到 Demo 类型库。
        _set_object_types(project_store.get_object_types())
        print(f"[project] 恢复激活项目={active_id}，类型={len(_object_types)}，实例={len(project_store.get_all_ids())}")


@app.route('/api/v2/ontology/import_csv', methods=['POST'])
def import_csv_ontology():
    """
    接收前端上传的多个 CSV 文件，解析为图谱结构并缓存。
    前端通过 FormData 上传，每个 file input 的 name 就是文件名。
    """
    global _custom_graph_data

    if not request.files:
        return jsonify({"error": "未检测到任何上传文件"}), 400

    # 将 FileStorage 转为 { filename: str_content }
    file_dict = {}
    for key, fs in request.files.items():
        filename = fs.filename.lower().strip()
        content = fs.read().decode('utf-8-sig')  # 兼容 BOM
        file_dict[filename] = content

    # 严格校验必须文件
    missing = validate_files(file_dict)
    if missing:
        return jsonify({
            "error": f"缺少必须的文件: {', '.join(missing)}。请补充后重新上传。",
            "missing_files": missing
        }), 400

    try:
        graph = parse_ontology_csvs(file_dict)
        _custom_graph_data = graph
        return jsonify({
            "status": "ok",
            "node_count": len(graph["nodes"]),
            "link_count": len(graph["links"]),
            "category_count": len(graph["categories"]),
            "graph_data": graph
        })
    except Exception as e:
        return jsonify({"error": f"CSV 解析失败: {str(e)}"}), 500


@app.route('/api/v2/ontology/fetch_api', methods=['POST'])
def fetch_api_ontology():
    """
    代理拉取外部图数据库 API。
    Body: { "url": str, "token": str (可选) }
    期望目标 API 直接返回 { nodes: [...], links: [...], categories: [...] } 结构。
    """
    global _custom_graph_data

    data = request.json or {}
    url = data.get("url", "").strip()
    token = data.get("token", "").strip()

    if not url:
        return jsonify({"error": "请提供数据源 URL"}), 400

    headers = {}
    if token:
        headers["Authorization"] = f"Bearer {token}"

    try:
        resp = http_requests.get(url, headers=headers, timeout=15)
        resp.raise_for_status()
        graph = resp.json()

        # 基础格式校验
        if "nodes" not in graph or "links" not in graph:
            return jsonify({"error": "API 返回数据缺少 nodes 或 links 字段，不符合图谱格式要求"}), 422

        if "categories" not in graph:
            cat_set = set(n.get("category", "Core") for n in graph["nodes"])
            graph["categories"] = [{"name": c} for c in sorted(cat_set)]

        _custom_graph_data = graph
        return jsonify({
            "status": "ok",
            "node_count": len(graph["nodes"]),
            "link_count": len(graph["links"]),
            "category_count": len(graph["categories"]),
            "graph_data": graph
        })
    except http_requests.exceptions.Timeout:
        return jsonify({"error": "连接超时，请检查 URL 是否可达"}), 504
    except http_requests.exceptions.ConnectionError:
        return jsonify({"error": "无法连接到目标地址，请检查网络或 URL"}), 502
    except Exception as e:
        return jsonify({"error": f"拉取失败: {str(e)}"}), 500


@app.route('/api/v2/ontology/graph_from_registry', methods=['POST'])
def load_graph_from_registry():
    """
    3.4：直查 Neo4j 本体图库出图（替代外部 API 拉取的首选项）。
    产出与 import_csv / fetch_api 同构的 {nodes, links, categories}，
    同样写入 _custom_graph_data，预览/发布数据集链路零改动复用。
    """
    global _custom_graph_data
    from db import graph as _graph
    if not _graph.ping():
        return jsonify({"error": "本体图库(Neo4j)不可达，请确认 neo4j 服务已启动"}), 503
    try:
        g = _graph.fetch_graph_echarts()
    except Exception as e:
        return jsonify({"error": f"读取本体图库失败: {e}"}), 500
    _custom_graph_data = g
    return jsonify({
        "status": "ok",
        "node_count": len(g["nodes"]),
        "link_count": len(g["links"]),
        "category_count": len(g["categories"]),
        "graph_data": g
    })


@app.route('/api/v2/ontology/custom_graph', methods=['GET'])
def get_custom_graph():
    """获取最近一次导入的自定义图谱数据（如果有）"""
    if _custom_graph_data is None:
        return jsonify({"error": "尚未导入任何自定义数据"}), 404
    return jsonify(_custom_graph_data)


def _active_scene_bindings():
    """project_id → 该项目绑定的 UE 工程身份（4.8 场景级绑定）。

    一个 UE 工程在数据库里有两个标识：

    - ``ue_project.ue_project_id``：数据库主键，``project_scene_binding`` 存的是它；
    - ``ue_project.stable_key``：UE 客户端自己上报的工程 ID（如 ``ueproj_scc_w18``）。

    资产目录按「UE 上报的身份」落盘（``data/ue_asset_catalogs/<sha256(id)>.json``），
    UE 心跳、场景在线判定也都用上报身份。对外返回给网页的 ``bound_ue_project_id``
    必须是 stable_key，否则网页会拿内部主键去查目录，永远读到空清单（BUG-20）。

    返回::

        {project_id: {"ue_project_id": 上报身份, "bound_id": 内部主键,
                      "ue_project_name": 名称, "scene": 关卡 stable_key}}
    """
    bindings = {}
    try:
        from db import pg
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT b.project_id, u.ue_project_id, u.stable_key,
                              u.display_name, s.stable_key
                         FROM project_scene_binding b
                         JOIN ue_project u ON u.ue_project_id = b.ue_project_id
                         JOIN ue_scene s ON s.scene_id = b.scene_id
                        WHERE b.status='active'""",
                )
                for pid, internal_id, ue_identity, ue_name, scene_key in cur.fetchall():
                    bindings[str(pid)] = {
                        # 旧数据可能没有 stable_key；退回主键不改变原有行为。
                        "ue_project_id": (ue_identity or internal_id),
                        "bound_id": internal_id,
                        "ue_project_name": ue_name,
                        "scene": scene_key,
                    }
    except Exception as exc:
        # PG 未就绪时退回旧 dataset 字段，不能阻断整个数据集列表。
        print(f"[datasets] 读取 4.8 场景绑定失败: {exc}")
        return {}
    return bindings


@app.route('/api/v2/ontology/datasets', methods=['GET'])
def list_datasets():
    """获取所有已保存的数据集列表，包含内置 Demo。

    4.8 的项目先由 tenant API 创建，数据库里的 ``project.dataset`` 可以
    暂时为空；旧版数据集列表不能因此把整个项目隐藏。这里以项目表为
    权威目录，缺少语义图数据时返回空图占位，后续业务页仍使用同一个
    project_id 继续写入。
    """
    global _datasets
    visible_projects = legacy_project_scope()
    project_meta = {p["id"]: p for p in project_store.list_projects()}

    # 与 4.8 /api/v4.8/projects 对齐：新建项目即使尚未导入图谱，也要
    # 立刻出现在旧业务页的列表中；同时避免必须重启后端才能刷新缓存。
    known_ids = {item.get("id") for item in _datasets if item.get("id")}
    for pid, meta in project_meta.items():
        if not pid or pid == "demo" or pid in known_ids:
            continue
        _datasets.append({
            "id": pid,
            "name": meta.get("name") or pid,
            "created_at": meta.get("created_at") or "",
            "node_count": 0,
            "link_count": 0,
            "graph_data": {"nodes": [], "links": [], "categories": []},
            "bound_ue_project_id": meta.get("bound_ue_project_id", ""),
            "bound_ue_project_name": meta.get("bound_ue_project_name", ""),
        })

    # 4.8 场景级绑定：每个项目绑定的关卡（scene stable_key），供前端展示“UE工程+关卡”。
    # bound_ue_project_id 必须返回 UE 上报身份（stable_key），资产目录按它落盘（BUG-20）。
    scene_by_project = _active_scene_bindings()

    result = []
    for ds in _datasets:
        dataset_id = ds.get("id")
        if not dataset_id:
            continue
        if visible_projects is not None and dataset_id != "demo" and dataset_id not in visible_projects:
            continue
        meta = project_meta.get(dataset_id, {})
        binding = scene_by_project.get(dataset_id) or {}
        graph = ds.get("graph_data")
        node_count = ds.get("node_count")
        link_count = ds.get("link_count")
        if isinstance(graph, dict):
            if node_count is None:
                node_count = len(graph.get("nodes") or [])
            if link_count is None:
                link_count = len(graph.get("links") or [])
        result.append({
            "id": dataset_id,
            "name": ds.get("name") or meta.get("name") or dataset_id,
            "created_at": ds.get("created_at") or meta.get("created_at") or "",
            "node_count": node_count,
            "link_count": link_count,
            "project_id": dataset_id if dataset_id != "demo" else "",
            "project_name": meta.get("name") or (ds.get("name") if dataset_id != "demo" else ""),
            "type_count": meta.get("type_count"),
            "instance_count": meta.get("instance_count"),
            "zone_count": meta.get("zone_count", 0),
            "unzoned_instance_count": meta.get("unzoned_instance_count", 0),
            # 4.8 场景绑定是权威：旧 dataset 字段里的绑定可能已被换绑过、
            # 甚至还是更早的工程 ID，只有没有场景绑定时才退回旧字段。
            "bound_ue_project_id": (binding.get("ue_project_id", "")
                                    or ds.get("bound_ue_project_id")
                                    or meta.get("bound_ue_project_id", "")),
            "bound_ue_project_name": (binding.get("ue_project_name", "")
                                      or ds.get("bound_ue_project_name")
                                      or meta.get("bound_ue_project_name", "")),
            "bound_ue_scene": binding.get("scene", ""),
            "is_active": dataset_id == _active_dataset_view()
        })
    return jsonify(result)

@app.route('/api/v2/ue/bind_active_project', methods=['POST'])
def bind_active_ue_project():
    """Bind current active dataset/project to a UE project identity.
    互斥：同一 UE-ID 已绑到其他项目 → 409；带 ?force=1 可强制迁移。
    防抢占：激活项目已绑另一个 UE-ID → 409 project_already_bound；同样需 force。
    可选 target_project_id：按指定项目绑定（UE 重绑上次成功的项目），不依赖激活态。"""
    if os.environ.get("ONTOTWIN_STORE", "pg").lower() == "pg":
        return jsonify({"error": "explicit_binding_required", "message": "请登录网页，在数据集卡片的关卡绑定中选择目标；进入项目不会自动换绑。"}), 409
    global _datasets
    ue = request_ue_project(request)
    body = request.get_json(silent=True) or {}
    force = str(request.args.get("force") or body.get("force") or "").lower() in ("1", "true", "yes")
    scene_key = (ue.get("scene_id") or body.get("scene_id") or "").strip()
    target_project_id = str(
        request.args.get("target_project_id") or body.get("target_project_id") or ""
    ).strip() or None
    if scene_key and target_project_id and not force:
        # Check the new scene key before touching the legacy dataset field.
        # Otherwise a rejected scene claim could still rewrite the compatibility
        # binding on the target project.
        from db import pg
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT b.binding_id,b.project_id FROM project_scene_binding b
                       JOIN ue_scene s ON s.scene_id=b.scene_id
                      WHERE b.ue_project_id=%s AND s.stable_key=%s AND b.status='active'""",
                    (ue["id"], scene_key),
                )
                scene_conflict = cur.fetchone()
        if scene_conflict and scene_conflict[1] != target_project_id:
            return jsonify({"error": "scene_binding_conflict", "binding_id": scene_conflict[0], "project_id": scene_conflict[1]}), 409
    # A scene-aware 4.8 binding allows one UE .uproject to host several levels.
    # The legacy dataset field cannot represent that, so its old mutual
    # exclusion is bypassed only for this compatibility bridge; the new table
    # still enforces one binding per (UE project, scene).
    ok, info = bind_active_dataset(
        project_store, ue["id"], ue["name"],
        force=(force or bool(scene_key)), target_project_id=target_project_id
    )
    if not ok:
        # 互斥/抢占冲突返 409，目标项目不存在返 404，其他参数错返 400
        code = {
            "ue_project_already_bound": 409,
            "project_already_bound": 409,
            "target_project_not_found": 404,
        }.get(info.get("error"), 400)
        return jsonify(info), code
    # 4.8 bridge for existing UE builds: the old bind button has no browser
    # session, so it also materializes the configured SceneId into the new
    # scene-level binding table.  The legacy dataset binding is retained only
    # for old plugins; all subsequent explicit snapshot requests are checked
    # against this row.
    if scene_key:
        from db import pg
        project_id = info.get("project_id")
        try:
            with pg.get_conn() as conn:
                with conn.transaction():
                    with conn.cursor() as cur:
                        cur.execute("SELECT organization_id,factory_id FROM project WHERE id=%s AND deleted_at IS NULL", (project_id,))
                        owner = cur.fetchone()
                        if not owner:
                            return jsonify({"error": "project_not_found", "project_id": project_id}), 404
                        cur.execute(
                            """INSERT INTO ue_project(ue_project_id,stable_key,display_name,last_seen_at)
                               VALUES(%s,%s,%s,now())
                               ON CONFLICT(ue_project_id) DO UPDATE SET display_name=EXCLUDED.display_name,last_seen_at=now()""",
                            (ue["id"], ue["id"], ue["name"] or ue["id"]),
                        )
                        scene_id = f"{ue['id']}::{scene_key}"
                        cur.execute(
                            """INSERT INTO ue_scene(scene_id,ue_project_id,stable_key,display_name)
                               VALUES(%s,%s,%s,%s)
                               ON CONFLICT(scene_id) DO UPDATE SET display_name=EXCLUDED.display_name""",
                            (scene_id, ue["id"], scene_key, scene_key),
                        )
                        cur.execute(
                            """SELECT binding_id,project_id FROM project_scene_binding
                               WHERE ue_project_id=%s AND scene_id=%s AND status='active'""",
                            (ue["id"], scene_id),
                        )
                        scene_conflict = cur.fetchone()
                        if scene_conflict and scene_conflict[1] != project_id and not force:
                            return jsonify({"error": "scene_binding_conflict", "binding_id": scene_conflict[0], "project_id": scene_conflict[1]}), 409
                        # 迁移/重绑前先释放两个唯一索引占用的旧行：目标项目已有的
                        # 活动绑定（uq_project_scene_binding_project）和该场景已有的
                        # 活动绑定（uq_project_scene_binding_scene）。只按 project_id
                        # 清会把旧场景绑定留在原地，导致下面 INSERT 撞唯一约束。
                        cur.execute(
                            """UPDATE project_scene_binding SET status='replaced', updated_at=now()
                               WHERE status='active'
                                 AND (project_id=%s OR (ue_project_id=%s AND scene_id=%s))""",
                            (project_id, ue["id"], scene_id),
                        )
                        binding_id = scene_conflict[0] if scene_conflict and scene_conflict[1] == project_id else f"bind_{uuid.uuid4().hex}"
                        if scene_conflict and scene_conflict[1] == project_id:
                            cur.execute("UPDATE project_scene_binding SET ue_project_id=%s,scene_id=%s,status='active',updated_at=now(),revision=revision+1 WHERE binding_id=%s", (ue["id"], scene_id, binding_id))
                        else:
                            cur.execute(
                                """INSERT INTO project_scene_binding(binding_id,project_id,organization_id,factory_id,ue_project_id,scene_id,status)
                                   VALUES(%s,%s,%s,%s,%s,%s,'active')""",
                                (binding_id, project_id, owner[0], owner[1], ue["id"], scene_id),
                            )
        except Exception as exc:
            return jsonify({"error": "scene_binding_failed", "message": str(exc), "project_id": project_id}), 409
    ds = info["dataset"]
    for i, item in enumerate(_datasets):
        if item.get("id") == ds.get("id"):
            _datasets[i] = ds
            break
    return jsonify({"status": "ok", "project_id": info.get("project_id"), "scene_id": (f"{ue['id']}::{scene_key}" if scene_key else ""), "dataset": ds})

@app.route('/api/v2/ue/binding_status', methods=['GET'])
def ue_binding_status():
    from ue_project_binding import binding_status as _binding_status
    body, code = _binding_status(project_store, request)
    return jsonify(body), code


@app.route('/api/v2/ue/discovered', methods=['GET'])
def ue_discovered_projects():
    """Return recent UE identities for explicit Web UI binding selection."""
    return jsonify({"items": discovered_ue_projects(project_store)})


@app.route('/api/v2/ontology/datasets', methods=['POST'])
def create_empty_dataset():
    """
    新建空数据集（M0 — 为 2.9.2 提供合并目标）。
    Body: { "name": str, "activate": bool (默认 false) }
    """
    global _datasets, _active_dataset_id, _object_types

    import datetime
    data = request.json or {}
    name = (data.get("name") or "").strip()
    if not name:
        return jsonify({"error": "请提供数据集名称"}), 400

    # 重名检测（PRD § 10.2 漏洞 11）
    if any(ds["name"] == name for ds in _datasets):
        return jsonify({
            "error": "name_duplicated",
            "message": f"已存在同名数据集: {name}",
            "existing": [{"id": ds["id"], "name": ds["name"]}
                         for ds in _datasets if ds["name"] == name]
        }), 409

    created_at = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    # 用毫秒级时间戳，避免同一秒内创建造成 id 冲突
    ds_id = f"ds_{int(datetime.datetime.now().timestamp() * 1000)}"
    # 极端情况下仍冲突，加后缀确保唯一
    existing_ids = {d["id"] for d in _datasets}
    if ds_id in existing_ids:
        suffix = 1
        while f"{ds_id}_{suffix}" in existing_ids:
            suffix += 1
        ds_id = f"{ds_id}_{suffix}"

    new_ds = {
        "id": ds_id,
        "name": name,
        "created_at": created_at,
        "node_count": 0,
        "link_count": 0,
        "graph_data": {"nodes": [], "links": [], "categories": []},
        "bound_ue_project_id": (data.get("bound_ue_project_id") or "").strip(),
        "bound_ue_project_name": (data.get("bound_ue_project_name") or "").strip(),
    }
    _datasets.append(new_ds)

    activated = False
    if data.get("activate"):
        _set_active_dataset_view(ds_id)
        _set_object_types(_project_dataset_to_object_types(new_ds))  # 空集 → {}
        _persist_active_project()   # 与 activate_dataset 一致：建/切项目文件（否则数据集只活在内存）
        activated = True

    return jsonify({
        "status": "ok",
        "dataset_id": ds_id,
        "name": name,
        "activated": activated
    })


@app.route('/api/v2/ontology/publish', methods=['POST'])
def publish_custom_graph():
    """将预览中的自定义图谱保存到明确的项目。

    旧版页面没有 project_id 时仍保留兼容行为；4.8 页面必须先创建项目，
    再用显式 project_id 调用本路由，把图谱写回该项目，而不是写入一个
    进程级“当前激活数据集”。
    """
    global _custom_graph_data, _datasets
    body = request.get_json(silent=True) or {}
    if isinstance(body.get("graph_data"), dict):
        graph_data = body["graph_data"]
    else:
        graph_data = _custom_graph_data
    if not isinstance(graph_data, dict):
        return jsonify({"error": "没有可发布的数据，请先从 CSV 或 API 导入"}), 400
    _custom_graph_data = graph_data

    import datetime
    data = request.json or {}
    name = data.get("name", "").strip() or "自定义数据集"
    created_at = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    explicit_project_id = getattr(g, "ontotwin_project_id", None)
    ds_id = explicit_project_id or f"ds_{int(datetime.datetime.now().timestamp() * 1000)}"

    new_ds = {
        "id": ds_id,
        "name": name,
        "created_at": created_at,
        "node_count": len(_custom_graph_data["nodes"]),
        "link_count": len(_custom_graph_data["links"]),
        "graph_data": graph_data
    }
    existing_index = next((i for i, item in enumerate(_datasets) if item.get("id") == ds_id), None)
    if existing_index is None:
        _datasets.append(new_ds)
    else:
        _datasets[existing_index] = new_ds

    if explicit_project_id:
        # project_view() 已在 before_request 中绑定到本请求的项目；set_dataset
        # 会落 PostgreSQL，并同步对象类型，后续重启仍可从项目恢复。
        scoped_store = getattr(g, "ontotwin_project_store", project_store)
        scoped_store.set_dataset(new_ds)
        _set_object_types(_project_dataset_to_object_types(new_ds, existing_types={}))
        return jsonify({"status": "ok", "dataset_id": ds_id, "project_id": ds_id, "name": name})

    return jsonify({"status": "ok", "dataset_id": ds_id, "name": name})


def _project_dataset_to_object_types(ds, existing_types=None):
    """
    把数据集 ds 投影为 _object_types 字典并返回（不写全局，让调用方决定）。
    PRD 2.9.2 § "node 自带字段优先 fallback old/默认" 规则。
    """
    source_types = _object_types if existing_types is None else existing_types
    return project_dataset_to_object_types(
        ds,
        existing_types=source_types,
        demo_types=OBJECT_TYPES,
    )


def _detect_dangling_refs(removed_or_overwritten_rids):
    """
    检测 InstanceStore 中是否有实例引用了即将被移除或覆盖的 rid。
    返回 [{rid, instance_count, instance_ids:[最多5个示例]}]
    """
    if not removed_or_overwritten_rids:
        return []
    rid_set = set(removed_or_overwritten_rids)
    counter = {}
    for iid, inst in instance_store._instances.items():
        rid = inst.get("object_type_rid")
        if rid in rid_set:
            counter.setdefault(rid, []).append(iid)
    return [
        {"rid": rid, "instance_count": len(ids), "instance_ids": ids[:5]}
        for rid, ids in counter.items()
    ]


@app.route('/api/v2/ontology/datasets/activate', methods=['POST'])
def activate_dataset():
    """
    激活指定数据集，同时将该数据集的节点写入 _object_types。
    Body: { "dataset_id": str }
    """
    global _active_dataset_id, _object_types
    data = request.json or {}
    ds_id = data.get("dataset_id", "").strip()
    if not ds_id:
        return jsonify({"error": "请提供 dataset_id"}), 400

    ds = next((d for d in _datasets if d["id"] == ds_id), None)
    if not ds:
        return jsonify({"error": f"找不到数据集: {ds_id}"}), 404
    visible_projects = legacy_project_scope()
    if visible_projects is not None and ds_id != "demo" and ds_id not in visible_projects:
        return jsonify({"error": "无权访问该数据集"}), 403

    if ds_id == "demo":
        _set_active_dataset_view(ds_id)
        _set_object_types(_project_dataset_to_object_types(ds))
        project_store.deactivate()            # demo 无项目 → 不服务实例
    else:
        # Existing-project activation is read-only. Re-projecting graph nodes and
        # persisting them here used to erase type-level capability configuration.
        activated_types, _created = activate_or_create_project(
            project_store,
            ds,
            lambda target: _project_dataset_to_object_types(
                target, existing_types={}
            ),
        )
        _set_object_types(activated_types)
        _set_active_dataset_view(ds_id)
    return jsonify({"status": "ok", "active": _active_dataset_view()})


def _normalize_graph_data(graph):
    """读取端归一化：补齐节点 id/symbolSize/category，并补全节点实际引用的分类。
    保证任何来源（CAD 提交 / CSV 导入 / 旧数据）建的数据集，预览时节点都有身份、
    有分类、有图例，不再渲染成无结构散点（修复"新建数据集预览图谱空白"）。"""
    if not isinstance(graph, dict):
        return graph
    nodes = graph.get("nodes") or []
    for n in nodes:
        if not n.get("id"):
            n["id"] = n.get("rid") or n.get("name")
        if not n.get("symbolSize"):
            n["symbolSize"] = 30
        if not n.get("category"):
            n["category"] = "Core"

    # categories 不能只在完全为空时才派生。直接入库或后续增量追加节点时，调用方
    # 很容易只更新 nodes，导致新节点引用了尚未注册的分类；ECharts graph 会忽略
    # 这类节点。保留已有分类元数据，同时把所有节点实际使用的分类补齐。
    seen, categories = set(), []
    for category in graph.get("categories") or []:
        normalized = category if isinstance(category, dict) else {"name": category}
        name = normalized.get("name")
        if name and name not in seen:
            seen.add(name)
            categories.append(normalized)
    for n in nodes:
        category = n.get("category") or "Core"
        if isinstance(category, str) and category not in seen:
            seen.add(category)
            categories.append({"name": category})
    graph["categories"] = categories
    graph.setdefault("links", [])
    return graph


@app.route('/api/v2/ontology/datasets/<ds_id>/graph', methods=['GET'])
def get_dataset_graph(ds_id):
    """获取指定数据集的图谱数据（用于前端预览）"""
    visible_projects = legacy_project_scope()
    if visible_projects is not None and ds_id != "demo" and ds_id not in visible_projects:
        return jsonify({"error": "无权访问该数据集"}), 403
    ds = next((d for d in _datasets if d["id"] == ds_id), None)
    if not ds:
        return jsonify({"error": f"找不到数据集: {ds_id}"}), 404
    if ds.get("graph_data") is None:
        # Demo 数据集，重定向到 graph_data
        return get_graph_data()
    graph = _normalize_graph_data(ds["graph_data"])
    return jsonify(decorate_scc_w18_graph(ds_id, graph))


@app.route('/api/v2/ontology/datasets/<ds_id>', methods=['DELETE'])
def delete_dataset(ds_id):
    """删除指定的数据集，如果删除的是当前激活的，则退回至 Demo"""
    global _datasets, _active_dataset_id, _object_types
    if ds_id == "demo":
        return jsonify({"error": "内置数据集无法删除"}), 400

    role = legacy_project_role(ds_id)
    if role == "none":
        return jsonify({"error": "无权访问该数据集"}), 403
    if role is not None and role != "admin":
        return jsonify({"error": "只有组织管理员可以删除整个项目"}), 403

    ds_index = next((i for i, d in enumerate(_datasets) if d["id"] == ds_id), None)
    if ds_index is None:
        return jsonify({"error": f"找不到数据集: {ds_id}"}), 404

    popped_ds = _datasets.pop(ds_index)
    existed = project_store.delete_project(ds_id)   # 连带删除该项目的实例(无孤儿)
    if not existed:
        # 从未激活过的仅内存数据集：project_store 里没有文件可搬进回收站
        # 手工把 dataset 包成最小 project shell 进回收站，restore 时走标准路径写回
        project_store.snapshot_dataset_to_trash(ds_id, popped_ds)
    # UE-ID→pid 索引同步：项目消失（无论是否有文件），指向它的 UE 绑定都要清
    try:
        from ue_project_binding import index_forget_project
        index_forget_project(ds_id)
    except Exception as _e:
        print(f"[ue_binding] 索引清理 {ds_id} 失败: {_e}")

    # 如果删除的是当前激活项，重置为 demo
    if _active_dataset_view() == ds_id:
        _set_active_dataset_view("demo")
        _set_object_types({k: dict(v) for k, v in OBJECT_TYPES.items()})

    return jsonify({"status": "ok", "active": _active_dataset_view()})


# ═══════════════════════════════════════════════════════════════
# CAD 自动化生成 API (DXF -> JSON)
# ═══════════════════════════════════════════════════════════════

# 服务端内存缓存：最近一次解析结果（供 UE5 通过 HTTP 拉取）
_cad_latest_result = None
_cad_latest_filename = None
_cad_latest_timestamp = None

@app.route('/api/v2/cad/parse', methods=['POST'])
def parse_cad_dxf():
    global _cad_latest_result, _cad_latest_filename, _cad_latest_timestamp

    if 'file' not in request.files:
        return jsonify({"error": "未检测到上传文件"}), 400

    file = request.files['file']
    if file.filename == '':
        return jsonify({"error": "文件名为空"}), 400

    if not file.filename.lower().endswith('.dxf'):
        return jsonify({"error": "仅支持 .dxf 文件格式。原生 DWG 请先用 CAD 等工具另存为 DXF"}), 400

    try:
        import parser_dxf
        import tempfile
        import datetime

        _, temp_path = tempfile.mkstemp(suffix='.dxf')
        file.save(temp_path)

        wall_height = float(request.form.get('wall_height', 4500.0))
        wall_thickness = float(request.form.get('wall_thickness', 240.0))

        result_json = parser_dxf.parse_dxf_to_json(
            temp_path, 
            wall_height=wall_height, 
            wall_thickness=wall_thickness
        )
        os.remove(temp_path)

        if result_json is None:
            return jsonify({"error": "解析 DXF 文件失败，可能文件损坏或格式不支持"}), 500

        # ── 缓存到后端内存，供 UE5 拉取 ─────────────────────────────
        _cad_latest_result = result_json
        _cad_latest_filename = file.filename
        _cad_latest_timestamp = datetime.datetime.now().isoformat()

        # 给响应加入元信息，方便前端展示
        result_json["_meta"] = {
            "source_file": file.filename,
            "parsed_at": _cad_latest_timestamp,
            "pull_url": "/api/v2/cad/latest"
        }

        return jsonify(result_json)

    except Exception as e:
        return jsonify({"error": f"解析失败: {str(e)}"}), 500


@app.route('/api/v2/cad/latest', methods=['GET'])
def get_cad_latest():
    """
    获取最近一次解析的 CAD JSON 数据。
    UE5 端配置该 URL 后即可直接 HTTP GET 拉取，无需本地文件路径。
    返回格式与 /api/v2/cad/parse 完全一致。
    """
    if _cad_latest_result is None:
        return jsonify({"error": "尚未上传并解析任何 DXF 图纸"}), 404
    return jsonify(_cad_latest_result)


@app.route('/api/v2/cad/status', methods=['GET'])
def get_cad_status():
    """返回当前缓存状态（文件名、时间、实体数量），供前端轮询确认。"""
    if _cad_latest_result is None:
        return jsonify({"has_data": False})

    entities = _cad_latest_result.get("entities", [])
    wall_count = sum(1 for e in entities if e.get("generate_type") == "PROCEDURAL_WALL")
    col_count = sum(1 for e in entities if e.get("generate_type") == "INSTANCE")

    return jsonify({
        "has_data": True,
        "source_file": _cad_latest_filename,
        "parsed_at": _cad_latest_timestamp,
        "entity_count": len(entities),
        "wall_count": wall_count,
        "column_count": col_count,
        "pull_url": "/api/v2/cad/latest"
    })


# ═══════════════════════════════════════════════════════════════
# 知识图谱 Mock 数据（ontology_graph.html 用）
# ═══════════════════════════════════════════════════════════════

@app.route('/api/v2/ontology/graph_data', methods=['GET'])
def get_graph_data():
    # 此接口将始终只返回内置 Demo 数据，不受发布数据集影响
    nodes = [
        {
            "id": "Employee",
            "name": "工厂员工",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.employee",
            "api_name": "Employee",
            "display_name": "工厂员工",
            "description": "工厂员工",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Worker",
            "name": "一线作业人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.worker",
            "api_name": "Worker",
            "display_name": "一线作业人员",
            "description": "一线作业人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Manager",
            "name": "管理人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.manager",
            "api_name": "Manager",
            "display_name": "管理人员",
            "description": "管理人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "QualityInspector",
            "name": "质检人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.qualityinspector",
            "api_name": "QualityInspector",
            "display_name": "质检人员",
            "description": "质检人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "MaintenanceStaff",
            "name": "设备维保人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.maintenancestaff",
            "api_name": "MaintenanceStaff",
            "display_name": "设备维保人员",
            "description": "设备维保人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "WarehouseKeeper",
            "name": "仓储管理员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.warehousekeeper",
            "api_name": "WarehouseKeeper",
            "display_name": "仓储管理员",
            "description": "仓储管理员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Operator",
            "name": "设备操作工",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.operator",
            "api_name": "Operator",
            "display_name": "设备操作工",
            "description": "设备操作工",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Technician",
            "name": "技术人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.technician",
            "api_name": "Technician",
            "display_name": "技术人员",
            "description": "技术人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "SecurityGuard",
            "name": "安保人员",
            "category": "Personnel",
            "symbolSize": 30,
            "rid": "ri.obj.securityguard",
            "api_name": "SecurityGuard",
            "display_name": "安保人员",
            "description": "安保人员",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Equipment",
            "name": "生产设备",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.equipment",
            "api_name": "Equipment",
            "display_name": "生产设备",
            "description": "生产设备",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "MachineTool",
            "name": "机床",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.machinetool",
            "api_name": "MachineTool",
            "display_name": "机床",
            "description": "机床",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Robot",
            "name": "工业机器人",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.robot",
            "api_name": "Robot",
            "display_name": "工业机器人",
            "description": "工业机器人",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Conveyor",
            "name": "传送带",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.conveyor",
            "api_name": "Conveyor",
            "display_name": "传送带",
            "description": "传送带",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Forklift",
            "name": "叉车",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.forklift",
            "api_name": "Forklift",
            "display_name": "叉车",
            "description": "叉车",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "AGV",
            "name": "自动导引车",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.agv",
            "api_name": "AGV",
            "display_name": "自动导引车",
            "description": "自动导引车",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Cart",
            "name": "手推车",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.cart",
            "api_name": "Cart",
            "display_name": "手推车",
            "description": "手推车",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "PalletJack",
            "name": "地牛",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.palletjack",
            "api_name": "PalletJack",
            "display_name": "地牛",
            "description": "地牛",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Scanner",
            "name": "扫码设备",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.scanner",
            "api_name": "Scanner",
            "display_name": "扫码设备",
            "description": "扫码设备",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "IndustrialScale",
            "name": "地磅",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.industrialscale",
            "api_name": "IndustrialScale",
            "display_name": "地磅",
            "description": "地磅",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ProductionTool",
            "name": "工装工具",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.productiontool",
            "api_name": "ProductionTool",
            "display_name": "工装工具",
            "description": "工装工具",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Fixture",
            "name": "夹具",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.fixture",
            "api_name": "Fixture",
            "display_name": "夹具",
            "description": "夹具",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Mold",
            "name": "模具",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.mold",
            "api_name": "Mold",
            "display_name": "模具",
            "description": "模具",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "QualityInstrument",
            "name": "质检仪器",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.qualityinstrument",
            "api_name": "QualityInstrument",
            "display_name": "质检仪器",
            "description": "质检仪器",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Rack",
            "name": "仓储货架",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.rack",
            "api_name": "Rack",
            "display_name": "仓储货架",
            "description": "仓储货架",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Table",
            "name": "工作台",
            "category": "Machine",
            "symbolSize": 35,
            "rid": "ri.obj.table",
            "api_name": "Table",
            "display_name": "工作台",
            "description": "工作台",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "RawMaterial",
            "name": "原材料",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.rawmaterial",
            "api_name": "RawMaterial",
            "display_name": "原材料",
            "description": "原材料",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "SemiFinishedGood",
            "name": "半成品",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.semifinishedgood",
            "api_name": "SemiFinishedGood",
            "display_name": "半成品",
            "description": "半成品",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "FinishedGood",
            "name": "成品",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.finishedgood",
            "api_name": "FinishedGood",
            "display_name": "成品",
            "description": "成品",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Material",
            "name": "通用物料",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.material",
            "api_name": "Material",
            "display_name": "通用物料",
            "description": "通用物料",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Box",
            "name": "包装箱",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.box",
            "api_name": "Box",
            "display_name": "包装箱",
            "description": "包装箱",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Bag",
            "name": "袋装物料",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.bag",
            "api_name": "Bag",
            "display_name": "袋装物料",
            "description": "袋装物料",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Barrel",
            "name": "桶装物料",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.barrel",
            "api_name": "Barrel",
            "display_name": "桶装物料",
            "description": "桶装物料",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Pallet",
            "name": "托盘",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.pallet",
            "api_name": "Pallet",
            "display_name": "托盘",
            "description": "托盘",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "CableDrum",
            "name": "电缆盘",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.cabledrum",
            "api_name": "CableDrum",
            "display_name": "电缆盘",
            "description": "电缆盘",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ShippingCrate",
            "name": "木箱",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.shippingcrate",
            "api_name": "ShippingCrate",
            "display_name": "木箱",
            "description": "木箱",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "MaterialBatch",
            "name": "物料批次",
            "category": "Material",
            "symbolSize": 30,
            "rid": "ri.obj.materialbatch",
            "api_name": "MaterialBatch",
            "display_name": "物料批次",
            "description": "物料批次",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Workstation",
            "name": "工位",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.workstation",
            "api_name": "Workstation",
            "display_name": "工位",
            "description": "工位",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ProductionLine",
            "name": "生产线",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.productionline",
            "api_name": "ProductionLine",
            "display_name": "生产线",
            "description": "生产线",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Process",
            "name": "生产工艺",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.process",
            "api_name": "Process",
            "display_name": "生产工艺",
            "description": "生产工艺",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "WorkInstruction",
            "name": "作业指导书",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.workinstruction",
            "api_name": "WorkInstruction",
            "display_name": "作业指导书",
            "description": "作业指导书",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ProcessParameter",
            "name": "工艺参数",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.processparameter",
            "api_name": "ProcessParameter",
            "display_name": "工艺参数",
            "description": "工艺参数",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ProductionPlan",
            "name": "生产计划",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.productionplan",
            "api_name": "ProductionPlan",
            "display_name": "生产计划",
            "description": "生产计划",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "QualityStandard",
            "name": "质量标准",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.qualitystandard",
            "api_name": "QualityStandard",
            "display_name": "质量标准",
            "description": "质量标准",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "SafetyRule",
            "name": "安全规范",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.safetyrule",
            "api_name": "SafetyRule",
            "display_name": "安全规范",
            "description": "安全规范",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "MaintenancePlan",
            "name": "维保计划",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.maintenanceplan",
            "api_name": "MaintenancePlan",
            "display_name": "维保计划",
            "description": "维保计划",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "SOP",
            "name": "标准作业程序",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.sop",
            "api_name": "SOP",
            "display_name": "标准作业程序",
            "description": "标准作业程序",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "InspectionRule",
            "name": "检验规范",
            "category": "Method",
            "symbolSize": 35,
            "rid": "ri.obj.inspectionrule",
            "api_name": "InspectionRule",
            "display_name": "检验规范",
            "description": "检验规范",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Wall",
            "name": "墙体",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.wall",
            "api_name": "Wall",
            "display_name": "墙体",
            "description": "墙体",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Floor",
            "name": "地面",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.floor",
            "api_name": "Floor",
            "display_name": "地面",
            "description": "地面",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Ceiling",
            "name": "吊顶",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.ceiling",
            "api_name": "Ceiling",
            "display_name": "吊顶",
            "description": "吊顶",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Door",
            "name": "门",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.door",
            "api_name": "Door",
            "display_name": "门",
            "description": "门",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Window",
            "name": "窗",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.window",
            "api_name": "Window",
            "display_name": "窗",
            "description": "窗",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Workshop",
            "name": "车间",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.workshop",
            "api_name": "Workshop",
            "display_name": "车间",
            "description": "车间",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Warehouse",
            "name": "仓库",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.warehouse",
            "api_name": "Warehouse",
            "display_name": "仓库",
            "description": "仓库",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "OfficeArea",
            "name": "办公区",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.officearea",
            "api_name": "OfficeArea",
            "display_name": "办公区",
            "description": "办公区",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "LoadingDock",
            "name": "装卸区",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.loadingdock",
            "api_name": "LoadingDock",
            "display_name": "装卸区",
            "description": "装卸区",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Pipe",
            "name": "管道",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.pipe",
            "api_name": "Pipe",
            "display_name": "管道",
            "description": "管道",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "AirDuct",
            "name": "通风管道",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.airduct",
            "api_name": "AirDuct",
            "display_name": "通风管道",
            "description": "通风管道",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "CableTray",
            "name": "电缆桥架",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.cabletray",
            "api_name": "CableTray",
            "display_name": "电缆桥架",
            "description": "电缆桥架",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "Lamp",
            "name": "照明灯具",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.lamp",
            "api_name": "Lamp",
            "display_name": "照明灯具",
            "description": "照明灯具",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "FireExtinguisher",
            "name": "灭火器",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.fireextinguisher",
            "api_name": "FireExtinguisher",
            "display_name": "灭火器",
            "description": "灭火器",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "FireAlarm",
            "name": "火警报警器",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.firealarm",
            "api_name": "FireAlarm",
            "display_name": "火警报警器",
            "description": "火警报警器",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "FirstAidKit",
            "name": "急救箱",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.firstaidkit",
            "api_name": "FirstAidKit",
            "display_name": "急救箱",
            "description": "急救箱",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "SafetyFacility",
            "name": "安全防护设施",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.safetyfacility",
            "api_name": "SafetyFacility",
            "display_name": "安全防护设施",
            "description": "安全防护设施",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "EnvironmentalDevice",
            "name": "环境设备",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.environmentaldevice",
            "api_name": "EnvironmentalDevice",
            "display_name": "环境设备",
            "description": "环境设备",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "ColumnGuard",
            "name": "防撞柱",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.columnguard",
            "api_name": "ColumnGuard",
            "display_name": "防撞柱",
            "description": "防撞柱",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "GuardRail",
            "name": "护栏",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.guardrail",
            "api_name": "GuardRail",
            "display_name": "护栏",
            "description": "护栏",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        },
        {
            "id": "EnvironmentalMonitor",
            "name": "环境监测设备",
            "category": "Environment",
            "symbolSize": 30,
            "rid": "ri.obj.environmentalmonitor",
            "api_name": "EnvironmentalMonitor",
            "display_name": "环境监测设备",
            "description": "环境监测设备",
            "lifecycle_status": "ACTIVE",
            "primary_keys": [
                "id"
            ]
        }
    ]
    links = [
        {
            "source": "Manager",
            "target": "ProductionPlan",
            "label": "develops"
        },
        {
            "source": "Manager",
            "target": "QualityStandard",
            "label": "approves"
        },
        {
            "source": "QualityInspector",
            "target": "QualityStandard",
            "label": "enforces"
        },
        {
            "source": "QualityInspector",
            "target": "QualityInstrument",
            "label": "uses"
        },
        {
            "source": "MaintenanceStaff",
            "target": "MaintenancePlan",
            "label": "executes"
        },
        {
            "source": "MaintenanceStaff",
            "target": "Robot",
            "label": "maintains"
        },
        {
            "source": "MaintenanceStaff",
            "target": "MachineTool",
            "label": "maintains"
        },
        {
            "source": "WarehouseKeeper",
            "target": "Warehouse",
            "label": "manages"
        },
        {
            "source": "WarehouseKeeper",
            "target": "MaterialBatch",
            "label": "tracks"
        },
        {
            "source": "WarehouseKeeper",
            "target": "Forklift",
            "label": "drives"
        },
        {
            "source": "Operator",
            "target": "MachineTool",
            "label": "operates"
        },
        {
            "source": "Operator",
            "target": "WorkInstruction",
            "label": "follows"
        },
        {
            "source": "SecurityGuard",
            "target": "SafetyRule",
            "label": "enforces"
        },
        {
            "source": "Technician",
            "target": "ProcessParameter",
            "label": "tunes"
        },
        {
            "source": "MachineTool",
            "target": "RawMaterial",
            "label": "processes"
        },
        {
            "source": "MachineTool",
            "target": "ProcessParameter",
            "label": "configured_by"
        },
        {
            "source": "Robot",
            "target": "SemiFinishedGood",
            "label": "assembles"
        },
        {
            "source": "Conveyor",
            "target": "SemiFinishedGood",
            "label": "moves"
        },
        {
            "source": "AGV",
            "target": "MaterialBatch",
            "label": "transports"
        },
        {
            "source": "AGV",
            "target": "Rack",
            "label": "docks_at"
        },
        {
            "source": "Scanner",
            "target": "MaterialBatch",
            "label": "scans"
        },
        {
            "source": "IndustrialScale",
            "target": "MaterialBatch",
            "label": "weighs"
        },
        {
            "source": "ProductionTool",
            "target": "Workstation",
            "label": "used_at"
        },
        {
            "source": "Fixture",
            "target": "MachineTool",
            "label": "mounted_on"
        },
        {
            "source": "RawMaterial",
            "target": "SemiFinishedGood",
            "label": "converted_to"
        },
        {
            "source": "SemiFinishedGood",
            "target": "FinishedGood",
            "label": "assembled_into"
        },
        {
            "source": "MaterialBatch",
            "target": "Box",
            "label": "packaged_in"
        },
        {
            "source": "Box",
            "target": "Pallet",
            "label": "stacked_on"
        },
        {
            "source": "Pallet",
            "target": "Rack",
            "label": "stored_in"
        },
        {
            "source": "ProductionPlan",
            "target": "ProductionLine",
            "label": "schedules"
        },
        {
            "source": "SOP",
            "target": "Process",
            "label": "standardizes"
        },
        {
            "source": "MaintenancePlan",
            "target": "Equipment",
            "label": "applies_to"
        },
        {
            "source": "InspectionRule",
            "target": "QualityInstrument",
            "label": "guides"
        },
        {
            "source": "SafetyRule",
            "target": "Workshop",
            "label": "applies_in"
        },
        {
            "source": "Workshop",
            "target": "ProductionLine",
            "label": "contains"
        },
        {
            "source": "Warehouse",
            "target": "Rack",
            "label": "contains"
        },
        {
            "source": "LoadingDock",
            "target": "AGV",
            "label": "serves"
        },
        {
            "source": "Wall",
            "target": "Workshop",
            "label": "structure_of"
        },
        {
            "source": "Floor",
            "target": "Workshop",
            "label": "structure_of"
        },
        {
            "source": "Ceiling",
            "target": "Workshop",
            "label": "structure_of"
        },
        {
            "source": "Door",
            "target": "Wall",
            "label": "installed_in"
        },
        {
            "source": "Window",
            "target": "Wall",
            "label": "installed_in"
        },
        {
            "source": "Pipe",
            "target": "Ceiling",
            "label": "hung_from"
        },
        {
            "source": "AirDuct",
            "target": "Ceiling",
            "label": "hung_from"
        },
        {
            "source": "CableTray",
            "target": "Ceiling",
            "label": "hung_from"
        },
        {
            "source": "Lamp",
            "target": "CableTray",
            "label": "draws_power"
        },
        {
            "source": "EnvironmentalMonitor",
            "target": "Lamp",
            "label": "co_located"
        },
        {
            "source": "FireExtinguisher",
            "target": "Wall",
            "label": "mounted_on"
        },
        {
            "source": "FireAlarm",
            "target": "Wall",
            "label": "mounted_on"
        },
        {
            "source": "FirstAidKit",
            "target": "Wall",
            "label": "mounted_on"
        },
        {
            "source": "GuardRail",
            "target": "Floor",
            "label": "guards"
        },
        {
            "source": "ColumnGuard",
            "target": "Floor",
            "label": "protects"
        }
    ]
    categories = [
        {"name": "Personnel"}, {"name": "Machine"}, {"name": "Material"},
        {"name": "Method"}, {"name": "Environment"}
    ]
    
    # 动态同步对象类型中已注入的三维能力接口
    for node in nodes:
        rid = node.get("rid")
        if rid and rid in _object_types:
            node["interfaces"] = _object_types[rid].get("injected_interfaces", [])
            
    return jsonify({"nodes": nodes, "links": links, "categories": categories})



# 启动时从 ProjectStore 恢复数据集 + 激活态 + 类型表（须在所有函数定义之后调用）
_init_from_project_store()

# 启动时扫盘构建 UE-ID→pid 索引（3.5：UE 请求按 UE-ID 路由）。
# 失败（如 PG 尚未就绪）不再是永久性的：resolve_project_for_ue 未命中时会节流懒重建。
from ue_project_binding import (
    index_snapshot as _ue_index_snapshot,
    try_rebuild_index as _ue_try_rebuild_index,
)
if _ue_try_rebuild_index(project_store, force=True):
    _idx = _ue_index_snapshot()
    print(f"[ue_binding] 索引已建 {len(_idx)} 条：{list(_idx.keys())}")


def _refresh_object_types_after_overlay_save():
    global _object_types
    _set_object_types(project_store.get_object_types())


register_label_routes(app, lambda: _object_types, _persist_active_project)

from overlay import register_overlay_routes
overlay_service = register_overlay_routes(app, project_store, _refresh_object_types_after_overlay_save)

register_runtime_placement_routes(
    app, lambda: project_store,
    lambda iid, project: _build_snapshot(iid, _project_snapshot_context(project)),
    get_runtime_status,
)

from scene_interaction import register_scene_interaction_routes
register_scene_interaction_routes(app, project_store)

from scene_interaction.service import list_runtime_statuses
from scene_presentation import register_scene_presentation_routes
register_scene_presentation_routes(app, project_store, list_runtime_statuses)

from external_data_control import register_external_data_control_routes
register_external_data_control_routes(app, project_store, get_runtime_status)

from web_interaction import register_web_interaction_routes
register_web_interaction_routes(app, project_store)


def _dataset_package_lookup(dataset_id):
    return next(
        (copy.deepcopy(item) for item in _datasets if item.get("id") == dataset_id),
        None,
    )


def _dataset_package_names():
    scoped = current_factory_dataset_names()
    if scoped is not None:
        return scoped
    return [item.get("name") for item in _datasets if item.get("name")]


def _dataset_package_imported(dataset):
    """Refresh the Web catalog after a committed import, update or binding change."""
    # 导入/更新/回滚直接整份写项目，绑定字段可能随之变化 → 同步 UE-ID 索引
    _ue_try_rebuild_index(project_store, force=True)
    for index, item in enumerate(_datasets):
        if item.get('id') == dataset.get('id'):
            _datasets[index] = dataset
            return
    _datasets.append(dataset)


def _dataset_package_project_imported(project_id):
    """Attach a newly imported package project to the current 4.8 context.

    Dataset-package preflight/import is intentionally projectless: the user
    has not selected an existing project yet.  The request still carries the
    selected organization/factory headers from the workspace, so the new
    project must be assigned here before it can appear in the tenant list.
    """
    org_id = (request.headers.get("X-OntoTwin-Organization-Id") or "").strip()
    factory_id = (request.headers.get("X-OntoTwin-Factory-Id") or "").strip()
    token = request.cookies.get("ontotwin_session") or request.headers.get("X-OntoTwin-Session")
    if not org_id or not factory_id or not token:
        # JSON/legacy deployments may import without tenant ownership.
        return
    token_hash = hashlib.sha256(token.encode("utf-8")).hexdigest()
    from db import pg
    with pg.get_conn() as conn:
        with conn.transaction():
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT s.user_id,o.environment_id
                         FROM user_session s
                         JOIN organization o ON o.organization_id=%s
                        WHERE s.session_hash=%s AND s.invalidated_at IS NULL
                          AND s.expires_at>now()""",
                    (org_id, token_hash),
                )
                session_row = cur.fetchone()
                if not session_row:
                    raise RuntimeError("导入会话已失效，请重新登录")
                user_id, environment_id = session_row
                cur.execute(
                    """SELECT 1 FROM organization_member
                        WHERE organization_id=%s AND user_id=%s
                          AND status='active' AND removed_at IS NULL""",
                    (org_id, user_id),
                )
                if not cur.fetchone():
                    raise RuntimeError("当前账号无权导入到该组织")
                cur.execute(
                    """SELECT 1 FROM factory_member
                        WHERE factory_id=%s AND user_id=%s
                          AND status='active' AND removed_at IS NULL""",
                    (factory_id, user_id),
                )
                if not cur.fetchone():
                    raise RuntimeError("当前账号无权导入到该工厂")
                cur.execute(
                    """UPDATE project
                          SET environment_id=%s,organization_id=%s,factory_id=%s,updated_at=now()
                        WHERE id=%s AND deleted_at IS NULL""",
                    (environment_id, org_id, factory_id, project_id),
                )
                if cur.rowcount != 1:
                    raise RuntimeError("导入项目未找到，无法建立归属")
                cur.execute(
                    """INSERT INTO project_permission(project_id,user_id,permission,granted_by)
                        VALUES(%s,%s,'edit',%s)
                        ON CONFLICT(project_id,user_id) DO UPDATE SET permission='edit',revoked_at=NULL""",
                    (project_id, user_id, user_id),
                )


from dataset_package import register_dataset_package_routes
dataset_package_service = register_dataset_package_routes(
    app,
    project_store,
    dataset_lookup=_dataset_package_lookup,
    dataset_names=_dataset_package_names,
    on_import=_dataset_package_imported,
    on_project_imported=_dataset_package_project_imported,
)


def _dataset_admin_renamed(project_id, name):
    """重命名后同步旧页面用的内存目录。"""
    for item in _datasets:
        if item.get("id") == project_id:
            item["name"] = name
            if isinstance(item.get("dataset"), dict):
                item["dataset"]["name"] = name


def _dataset_admin_deleted(project_id):
    """删除（进回收站）后同步内存目录和 UE 绑定索引，与旧删除接口一致。"""
    global _datasets
    _datasets = [item for item in _datasets if item.get("id") != project_id]
    try:
        from ue_project_binding import index_forget_project
        index_forget_project(project_id)
    except Exception as _e:
        print(f"[ue_binding] 索引清理 {project_id} 失败: {_e}")
    if _active_dataset_id == project_id:
        _set_active_dataset_view("demo")
        _set_object_types({k: dict(v) for k, v in OBJECT_TYPES.items()})


from dataset_admin import (
    check_trashed_binding_conflict,
    cleanup_deleted_project_trash,
    current_factory_dataset_names,
    current_trash_scope,
    register_dataset_admin_routes,
)
register_dataset_admin_routes(
    app,
    project_store,
    dataset_package_service,
    on_renamed=_dataset_admin_renamed,
    on_deleted=_dataset_admin_deleted,
)

from zone_management import register_zone_management_routes
register_zone_management_routes(app, project_store)

from instance_model_binding import register_instance_model_binding_routes
instance_model_binding_service = register_instance_model_binding_routes(
    app,
    project_store,
    MOCK_ASSETS,
    artstudio_client,
    _refresh_object_types_after_overlay_save,
)

from representation_container import register_representation_container_routes
representation_container_service = register_representation_container_routes(
    app,
    project_store,
    _refresh_object_types_after_overlay_save,
)

from spatial_assets import register_spatial_asset_routes
register_spatial_asset_routes(app, project_store)

from ue_asset_catalog import register_ue_asset_catalog_routes
ue_asset_catalog_service = register_ue_asset_catalog_routes(app, project_store)
instance_model_binding_service.ue_asset_catalog = ue_asset_catalog_service

from ue_diagnostics import register_ue_diagnostics_routes
register_ue_diagnostics_routes(app, lambda: project_store)

from snapshot_delta import register_snapshot_delta_routes
from ue_project_binding import resolve_project_for_ue as _ue_resolve

def _build_snapshot_for_project(project):
    ctx = _project_snapshot_context(project)
    return lambda iid: _build_snapshot(iid, ctx=ctx)

snapshot_delta_service = register_snapshot_delta_routes(
    app,
    project_store,
    _build_snapshot,
    check_request_matches_active,
    lambda: _object_types,
    build_snapshot_for_project=_build_snapshot_for_project,
    ue_resolver=_ue_resolve,
)

# ═══════════════════════════════════════════════════════════════
# 回收站 API（文件后端专用；PG 后端有软删除，此处返回的仅是文件侧记录）
# ═══════════════════════════════════════════════════════════════

from trash_store import get_default_store as _get_trash_store
_trash = _get_trash_store()
# 启动时清一次过期条目（默认 90 天 TTL；只针对文件后端的 trash）
try:
    _swept = _trash.sweep_expired()
    if _swept:
        print(f"[trash] 启动清理过期条目 {_swept} 条")
except Exception as _e:
    print(f"[trash] 启动清理失败: {_e}")


def _resolve_trash_scope():
    """解析回收站权限范围；返回 (scope, error_response)。

    PG 运行时一旦缺少有效用户会话或组织／工厂权限，立即返回拒绝响应，绝不退回全局范围。
    """
    pg_mode = os.environ.get("ONTOTWIN_STORE", "pg").strip().lower() == "pg"
    try:
        scope = current_trash_scope()
    except ApiError as exc:
        payload = {"error": exc.code, "message": exc.message}
        payload.update(exc.extra)
        return None, (jsonify(payload), exc.status)
    except Exception as exc:
        print(f"[trash] scope check failed: {exc}")
        return None, (jsonify({"error": "storage_unavailable", "message": "无法核验回收站权限"}), 503)
    if pg_mode and scope is None:
        return None, (jsonify({"error": "auth_required", "message": "请先登录"}), 401)
    return scope, None


@app.route('/api/v2/trash', methods=['GET'])
def trash_list():
    """列出回收站条目。
    - 文件后端：来自 data/trash 快照
    - PG 后端：来自 project/instance 表的 deleted_at IS NOT NULL 记录"""
    scope, denied = _resolve_trash_scope()
    if denied:
        return denied
    items = project_store.list_trash()
    if scope is not None:
        # 只列当前组织／工厂里本人有权看到的条目（OPT-08）。
        items = [item for item in items if scope.can_view(item)]
    return jsonify({"items": items})


def _is_foreign_key_block(exc):
    """彻底删除被操作记录等外键挡住（4.8 建的数据集都有操作记录）。"""
    return type(exc).__name__ == "ForeignKeyViolation"


def _trash_item_for_change(trash_id):
    """会话下核对回收站条目归属与权限；返回 (错误响应, scope, item)。"""
    scope, denied = _resolve_trash_scope()
    if denied:
        return denied, None, None
    if scope is None:
        return None, None, None
    item = next((x for x in project_store.list_trash() if x.get("id") == trash_id), None)
    if item is None or not scope.can_view(item):
        return (jsonify({"error": "not_found"}), 404), scope, None
    if not scope.can_modify(item):
        message = "只有组织管理员可以恢复或彻底删除数据集" if item.get("kind") == "project" else "需要该数据集的编辑权限"
        return (jsonify({"error": "forbidden", "message": message}), 403), scope, item
    return None, scope, item


@app.route('/api/v2/trash/purge', methods=['POST'])
def trash_purge():
    """一键清空回收站，永久删除。"""
    scope, denied = _resolve_trash_scope()
    if denied:
        return denied
    if scope is None:
        n = project_store.purge_trash()
        return jsonify({"status": "ok", "purged": n})
    # 只清当前组织／工厂里本人有权彻底删除的条目，不碰别人的。
    n = skipped = 0
    for item in project_store.list_trash():
        if not scope.can_view(item):
            continue
        if not scope.can_modify(item):
            skipped += 1
            continue
        try:
            if project_store.delete_trash(item["id"]):
                cleanup_deleted_project_trash(
                    item["id"], dataset_package_service, scope=scope, item_name=item.get("name") or ""
                )
                n += 1
        except Exception as exc:
            if not _is_foreign_key_block(exc):
                raise
            skipped += 1
    return jsonify({"status": "ok", "purged": n, "skipped": skipped})


@app.route('/api/v2/trash/<trash_id>', methods=['DELETE'])
def trash_delete(trash_id):
    """永久删除单条。"""
    denied, scope, item = _trash_item_for_change(trash_id)
    if denied:
        return denied
    try:
        ok = project_store.delete_trash(trash_id)
    except Exception as exc:
        if not _is_foreign_key_block(exc):
            raise
        return jsonify({"error": "trash_delete_blocked",
                        "message": "这个数据集还有关联数据未解开，暂时不能彻底删除"}), 409
    if not ok:
        return jsonify({"error": "not found"}), 404
    cleanup_deleted_project_trash(
        trash_id, dataset_package_service, scope=scope, item_name=(item or {}).get("name") or ""
    )
    return jsonify({"status": "ok", "id": trash_id})


@app.route('/api/v2/trash/<trash_id>/restore', methods=['POST'])
def trash_restore(trash_id):
    """恢复单条到原位置。冲突策略：覆盖。"""
    denied, _, _ = _trash_item_for_change(trash_id)
    if denied:
        return denied
    binding_conflict = check_trashed_binding_conflict(trash_id)
    limit_error = check_placed_light_trash_restore(project_store, trash_id)
    if limit_error:
        return limit_error
    try:
        kind, restored_id = project_store.restore_trash(trash_id)
    except ValueError as e:
        code = 404 if str(e) in ("not_found", "snapshot_missing") else 400
        return jsonify({"error": str(e)}), code
    # 恢复项目后：文件后端需刷 _datasets 内存缓存 + UE 索引
    if kind == "project":
        _init_from_project_store()
        _ue_try_rebuild_index(project_store, force=True)
    return jsonify({
        "status": "ok",
        "kind": kind,
        "restored": restored_id,
        "binding_conflict": bool(binding_conflict),
    })


if __name__ == '__main__':
    # threaded=True：支持并发请求（UE 多实例同时拉模型下载代理流，单线程会串行超时）
    app.run(host='0.0.0.0', port=5000, debug=False, threaded=True)
