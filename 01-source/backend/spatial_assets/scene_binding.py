"""数据集当前生效的 UE 关卡绑定（OPT-10）。

底图的 ``ue_level`` 不再让人手填，由后台按数据集的场景级绑定自动填写：
取 ``project_scene_binding`` 里 ``status='active'`` 那条对应的 ``ue_scene.stable_key``
（即 UE 上报的场景编号，默认等于地图包路径，也可以是 ``standard.factory`` 这类自定义编号）。

``ue_scene.level_path`` 不可靠（绑定弹窗写进去的是场景编号，旧代码甚至没写），这里不用它。
"""


class SceneBindingUnavailable(RuntimeError):
    """读绑定失败（数据库不可用等），和“没有绑定”区分开。"""


def active_scene_key(project_id):
    """返回该数据集生效绑定的场景编号；没有生效绑定返回空串。"""
    project_id = str(project_id or "").strip()
    if not project_id:
        return ""
    try:
        from db import pg
        with pg.get_conn() as conn:
            with conn.cursor() as cur:
                cur.execute(
                    """SELECT s.stable_key
                         FROM project_scene_binding b
                         JOIN ue_scene s ON s.scene_id = b.scene_id
                        WHERE b.project_id = %s AND b.status = 'active'
                        ORDER BY b.updated_at DESC NULLS LAST
                        LIMIT 1""",
                    (project_id,),
                )
                row = cur.fetchone()
    except Exception as exc:  # noqa: BLE001 - 统一转成可识别的“读不到绑定”
        raise SceneBindingUnavailable(str(exc)) from exc
    return str((row or [""])[0] or "").strip()
