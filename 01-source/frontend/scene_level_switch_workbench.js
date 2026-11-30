(function registerSceneLevelSwitchWorkbench(global) {
  "use strict";

  // 4.7 NEW-14 关卡切换配置页。转场挂在“目标关卡”上：表示进入这个关卡时用什么转场，
  // 存在该关卡绑定的数据集里。每行单独保存：成功的行生效，冲突或无权限的行标红（D33）。
  const { reactive, computed, ref, nextTick, onMounted, watch } = Vue;
  const API = "/api/v2/scene-presentation/level-switch";
  const clone = value => JSON.parse(JSON.stringify(value));
  const DEFAULT = () => ({ mode: "fade", duration_s: 0.5, show_progress: true });
  const sameTransition = (a, b) => a.mode === b.mode
    && Math.abs(Number(a.duration_s) - Number(b.duration_s)) < 0.001
    && Boolean(a.show_progress) === Boolean(b.show_progress);
  const MODE_TIPS = {
    fade: "画面渐暗，黑屏加载，新关卡开始后渐亮",
    cover: "渐暗后全屏显示目标关卡的预览图和名称，设备加载完（最多等 5 秒）再渐亮",
    dissolve: "加载期间停在旧画面上，新关卡设备加载完（最多等 5 秒）后旧画面淡出",
  };
  const STATUS_TEXT = {
    conflict: "已被他人修改，请刷新",
    forbidden: "没有该数据集的编辑权限",
    not_found: "该数据集已不在这个 UE 程序里，请刷新",
  };

  global.OntoTwinLevelSwitchWorkbench = {
    emits: ["dirty-change", "toast"],
    template: `
      <div class="lvl-console" @mouseover="showTip" @mouseout="hideTip" @focusin="showTip" @focusout="hideTip">
        <div v-if="tip.text" ref="tipEl" class="lvl-float-tip" :style="{left: tip.x+'px', top: tip.y+'px'}" role="tooltip">{{ tip.text }}</div>
        <div v-if="state.loading" class="lvl-empty">正在读取关卡切换配置…</div>
        <div v-else-if="state.loadError" class="lvl-empty">
          <p>{{ state.loadError }}</p>
          <button class="btn btn-sm" @click="load">重新读取</button>
        </div>
        <div v-else-if="state.unbound" class="lvl-empty">
          <p>当前数据集尚未绑定 UE 关卡，绑定后才能配置关卡切换。</p>
          <button class="btn btn-sm" @click="goBind">去绑定关卡</button>
        </div>
        <template v-else>
          <header class="lvl-topbar">
            <div class="lvl-title">
              <span class="lvl-eyebrow">进入关卡时的转场
                <span class="lvl-tip" tabindex="0" data-lvl-tip="在 UE 里从别的关卡切换到这一行的关卡时，用这里设定的转场。未绑定数据集的关卡进入时固定使用黑场，不在此列出。">?</span>
              </span>
              <span class="lvl-program">UE 程序：{{ state.ueName }}</span>
            </div>
            <div class="lvl-actions">
              <span class="lvl-save-state" :class="{dirty}">{{ dirty ? '有 '+dirtyRows.length+' 行未保存' : '已保存' }}</span>
              <button class="btn" :disabled="state.saving||!applySource" :data-lvl-tip="applyTip" @click="applyToAll">应用到全部</button>
              <button class="btn btn-primary" :disabled="state.saving||!dirty" @click="save">{{ state.saving ? '正在保存…' : '保存' }}</button>
            </div>
          </header>
          <div class="lvl-card">
            <table class="lvl-table">
              <thead><tr><th>关卡</th><th>绑定的数据集</th><th>进入时的转场</th><th class="lvl-num">时长</th><th>进度</th></tr></thead>
              <tbody>
                <tr v-for="row in rows" :key="row.project_id" :class="{'lvl-row-error': row.error, 'lvl-row-current': row.is_current}">
                  <td>
                    <div class="lvl-level">{{ row.level_name }}<span v-if="row.is_current" class="lvl-current" data-lvl-tip="当前打开的数据集">当前</span></div>
                    <div class="lvl-sub">{{ row.scene_id }}</div>
                  </td>
                  <td>
                    <div>{{ row.project_name || row.project_id }}<span v-if="row.access==='none'" class="lvl-muted">（无权限）</span><span v-else-if="!row.can_edit" class="lvl-muted">（只读）</span></div>
                    <div v-if="row.error" class="lvl-error">{{ row.error }}
                      <button v-if="row.serverValue" class="lvl-link" type="button" @click="refreshRow(row)">刷新此行</button>
                    </div>
                  </td>
                  <td>
                    <select v-if="row.can_edit" class="field lvl-select" v-model="row.draft.mode" :aria-label="row.level_name+' 进入时的转场'">
                      <option v-for="item in state.options.modes" :key="item.id" :value="item.id" :disabled="!item.available">{{ item.available ? item.label : item.label+'（待补充素材）' }}</option>
                    </select>
                    <span v-else class="lvl-readonly">{{ modeLabel(row.draft.mode) }}</span>
                    <span class="lvl-tip" tabindex="0" :data-lvl-tip="modeTip(row.draft.mode)">?</span>
                  </td>
                  <td class="lvl-num">
                    <input v-if="row.can_edit" class="field lvl-duration" type="number" step="0.1"
                      :min="state.options.duration_s[0]" :max="state.options.duration_s[1]"
                      v-model.number="row.draft.duration_s" :aria-label="row.level_name+' 转场时长（秒）'">
                    <span v-else class="lvl-readonly">{{ Number(row.draft.duration_s).toFixed(1) }}</span>
                    <span class="lvl-unit">秒</span>
                  </td>
                  <td>
                    <label v-if="row.draft.mode!=='fade'" class="lvl-switch" :class="{disabled: !row.can_edit}">
                      <input type="checkbox" v-model="row.draft.show_progress" :disabled="!row.can_edit">{{ row.draft.show_progress ? '开' : '关' }}
                    </label>
                    <span v-else class="lvl-muted">—</span>
                  </td>
                </tr>
              </tbody>
            </table>
            <p v-if="invalidRows.length" class="lvl-error lvl-foot">时长只能在 {{ state.options.duration_s[0] }}–{{ state.options.duration_s[1] }} 秒之间</p>
          </div>
        </template>
      </div>`,
    setup(_, { emit }) {
      const state = reactive({
        loading: true, saving: false, loadError: "", unbound: false, ueName: "", projectId: "",
        options: { modes: [], duration_s: [0.2, 3] },
      });
      const rows = reactive([]);
      const tip = reactive({ text: "", x: 0, y: 0 });
      const tipEl = ref(null);
      let tipTarget = null;

      function showTip(event) {
        const target = event.target.closest?.("[data-lvl-tip]");
        if (!target || !target.dataset.lvlTip || target === tipTarget) return;
        tipTarget = target;
        tip.text = target.dataset.lvlTip;
        const box = target.getBoundingClientRect();
        tip.x = box.left; tip.y = box.bottom + 6;
        nextTick(() => {
          const el = tipEl.value;
          if (!el) return;
          const w = el.offsetWidth, h = el.offsetHeight;
          const x = Math.max(8, Math.min(box.left + box.width / 2 - w / 2, window.innerWidth - w - 8));
          let y = box.bottom + 6;
          if (y + h > window.innerHeight - 8) y = box.top - h - 6;
          tip.x = x; tip.y = Math.max(8, y);
        });
      }
      function hideTip(event) {
        if (!tipTarget) return;
        if (event.relatedTarget && tipTarget.contains(event.relatedTarget)) return;
        tipTarget = null; tip.text = "";
      }

      const modeLabel = id => (state.options.modes.find(item => item.id === id) || {}).label || id;
      const modeTip = id => MODE_TIPS[id] || "";
      const [minDuration, maxDuration] = [() => state.options.duration_s[0], () => state.options.duration_s[1]];
      const validDuration = value => Number.isFinite(Number(value)) && value !== "" && value !== null
        && Number(value) >= minDuration() - 1e-9 && Number(value) <= maxDuration() + 1e-9;
      const dirtyRows = computed(() => rows.filter(row => row.can_edit && !sameTransition(row.draft, row.saved)));
      const invalidRows = computed(() => dirtyRows.value.filter(row => !validDuration(row.draft.duration_s)));
      const dirty = computed(() => dirtyRows.value.length > 0);
      const applySource = computed(() => rows.find(row => row.is_current && row.can_edit) || rows.find(row => row.can_edit) || null);
      const applyTip = computed(() => applySource.value
        ? `把「${applySource.value.level_name}」这一行的转场设定复制到所有可编辑的行，再点保存生效`
        : "没有可编辑的行");
      watch(dirty, value => emit("dirty-change", value));

      function makeRow(item) {
        return {
          ...item,
          saved: clone(item.transition),
          draft: clone(item.transition),
          error: "",
          serverValue: null,
        };
      }
      async function load() {
        state.loading = true; state.loadError = "";
        try {
          const data = (await axios.get(API)).data;
          state.projectId = data.project_id || "";
          state.unbound = data.state !== "bound";
          state.ueName = data.ue_project_name || data.ue_project_id || "";
          if (data.options) state.options = data.options;
          rows.splice(0, rows.length, ...(data.rows || []).map(makeRow));
        } catch (error) {
          state.loadError = error.response?.data?.message || "关卡切换配置读取失败";
        } finally { state.loading = false; }
      }
      function applyToAll() {
        const source = applySource.value;
        if (!source) return;
        for (const row of rows) if (row.can_edit && row !== source) row.draft = clone(source.draft);
        emit("toast", "已复制到所有可编辑的行，点保存后生效", "ok");
      }
      function refreshRow(row) {
        if (!row.serverValue) return;
        row.revision = row.serverValue.revision;
        row.saved = clone(row.serverValue.transition);
        row.draft = clone(row.serverValue.transition);
        row.serverValue = null; row.error = "";
      }
      async function save() {
        if (invalidRows.value.length) {
          emit("toast", `时长只能在 ${minDuration()}–${maxDuration()} 秒之间`, "err");
          return;
        }
        const pending = dirtyRows.value.slice();
        if (!pending.length) return;
        state.saving = true;
        for (const row of pending) { row.error = ""; row.serverValue = null; }
        try {
          const payload = pending.map(row => ({
            project_id: row.project_id,
            expected_revision: row.revision,
            transition: { ...clone(row.draft), duration_s: Math.round(Number(row.draft.duration_s) * 100) / 100 },
          }));
          const results = (await axios.put(API, { rows: payload })).data.results || [];
          let ok = 0, failed = 0;
          pending.forEach((row, index) => {
            const result = results[index] || {};
            if (result.status === "ok") {
              ok += 1;
              row.revision = result.revision;
              row.saved = clone(result.transition);
              row.draft = clone(result.transition);
            } else {
              failed += 1;
              row.error = STATUS_TEXT[result.status] || result.message || "保存失败";
              if (result.status === "conflict") row.serverValue = { revision: result.revision, transition: result.transition };
              if (result.status === "forbidden") { row.can_edit = false; row.draft = clone(row.saved); }
            }
          });
          if (failed) emit("toast", ok ? `已保存 ${ok} 行，${failed} 行没有保存（已标红）` : `${failed} 行没有保存（已标红）`, "err");
          else emit("toast", `已保存 ${ok} 行，下一次切换到这些关卡时生效`, "ok");
        } catch (error) {
          emit("toast", error.response?.data?.message || "保存失败，请稍后再试", "err");
        } finally { state.saving = false; }
      }
      function goBind() {
        try { (global.top || global).location.href = "/workspace48"; } catch (_) { global.location.href = "/workspace48"; }
      }

      onMounted(load);
      return { state, rows, tip, tipEl, showTip, hideTip, dirty, dirtyRows, invalidRows, applySource, applyTip,
        modeLabel, modeTip, load, save, applyToAll, refreshRow, goBind };
    },
  };
})(window);
