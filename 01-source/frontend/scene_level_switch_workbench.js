(function registerSceneLevelSwitchWorkbench(global) {
  "use strict";

  // 4.7 NEW-14 关卡切换配置页。转场挂在“目标关卡”上：表示进入这个关卡时用什么转场，
  // 存在该关卡绑定的数据集里。每行单独保存：成功的行生效，冲突或无权限的行标红（D33）。
  // OPT-16：UE 下拉框的名单由这一页决定——参与切换（新绑定默认参与）、显示名称、
  // 默认打开的关卡（整页最多一个，和原默认行一起在同一个事务里改）。
  const { reactive, computed, ref, nextTick, onMounted, watch } = Vue;
  const API = "/api/v2/scene-presentation/level-switch";
  const NAME_MAX = 40;
  const clone = value => JSON.parse(JSON.stringify(value));
  const sameTransition = (a, b) => a.mode === b.mode
    && Math.abs(Number(a.duration_s) - Number(b.duration_s)) < 0.001
    && Boolean(a.show_progress) === Boolean(b.show_progress);
  const sameRow = (a, b) => sameTransition(a.transition, b.transition)
    && Boolean(a.participate) === Boolean(b.participate)
    && String(a.display_name || "").trim() === String(b.display_name || "").trim();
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
              <span class="lvl-eyebrow">关卡切换
                <span class="lvl-tip" tabindex="0" data-lvl-tip="这里列出同一个 UE 程序、同一个组织里已绑定数据集的关卡。参与切换的关卡会出现在 UE Tab 面板「空间」页签的关卡下拉框里；转场是从别的关卡进入这一行的关卡时用的效果。未绑定数据集的地图不在此列出，绑定后自动出现并默认参与切换。">?</span>
              </span>
              <span class="lvl-program">UE 程序：{{ state.ueName }}</span>
            </div>
            <div class="lvl-actions">
              <span class="lvl-save-state" :class="{dirty}">{{ dirty ? saveStateText : '已保存' }}</span>
              <button class="btn" :disabled="state.saving||!applySource" :data-lvl-tip="applyTip" @click="applyToAll">应用到全部</button>
              <button class="btn btn-primary" :disabled="state.saving||!dirty" @click="save">{{ state.saving ? '正在保存…' : '保存' }}</button>
            </div>
          </header>
          <div class="lvl-card">
            <table class="lvl-table">
              <thead><tr>
                <th>关卡</th>
                <th>参与切换</th>
                <th>显示名称 <span class="lvl-tip" tabindex="0" data-lvl-tip="UE 下拉框里显示的名字。留空时用灰字里的默认名：这个区域里只绑了这一张地图时用区域名，否则用数据集名。">?</span></th>
                <th class="lvl-center">默认打开 <span class="lvl-tip" tabindex="0" data-lvl-tip="UE 打包程序启动、连上后台后自动进入的关卡，整页最多一个。再点一次取消。下次启动 UE 程序时生效。">?</span></th>
                <th>绑定的数据集</th>
                <th>进入时的转场</th>
                <th class="lvl-num">时长</th>
                <th>进度</th>
              </tr></thead>
              <tbody>
                <tr v-for="row in rows" :key="row.project_id" :class="{'lvl-row-error': row.error, 'lvl-row-current': row.is_current, 'lvl-row-off': !row.draft.participate}">
                  <td>
                    <div class="lvl-level">{{ row.level_name }}<span v-if="row.is_current" class="lvl-current" data-lvl-tip="当前打开的数据集">当前</span></div>
                    <div class="lvl-sub">{{ row.scene_id }}</div>
                  </td>
                  <td>
                    <label class="lvl-switch" :class="{disabled: !row.can_edit}">
                      <input type="checkbox" v-model="row.draft.participate" :disabled="!row.can_edit" @change="participationChanged(row)" :aria-label="row.level_name+' 参与切换'">{{ row.draft.participate ? '开' : '关' }}
                    </label>
                  </td>
                  <td class="lvl-name-cell">
                    <input v-if="row.can_edit" class="field lvl-name" type="text" :maxlength="nameMax" :placeholder="row.default_name"
                      v-model="row.draft.display_name" :disabled="!row.draft.participate" :aria-label="row.level_name+' 显示名称'">
                    <span v-else class="lvl-readonly lvl-ellipsis" :data-lvl-tip="shownName(row)">{{ shownName(row) }}</span>
                  </td>
                  <td class="lvl-center">
                    <button type="button" class="lvl-radio" :class="{on: state.draftDefault===row.project_id}"
                      :aria-pressed="state.draftDefault===row.project_id" :disabled="!canPickDefault(row)"
                      :data-lvl-tip="defaultTip(row)" :aria-label="row.level_name+' 默认打开'" @click="toggleDefault(row)"></button>
                  </td>
                  <td>
                    <div>{{ row.project_name || row.project_id }}<span v-if="row.access==='none'" class="lvl-muted">（无权限）</span><span v-else-if="!row.can_edit" class="lvl-muted">（只读）</span></div>
                    <div v-if="row.error" class="lvl-error">{{ row.error }}
                      <button v-if="row.serverValue" class="lvl-link" type="button" @click="refreshRow(row)">刷新此行</button>
                    </div>
                  </td>
                  <td class="lvl-nowrap">
                    <select v-if="row.can_edit" class="field lvl-select" v-model="row.draft.transition.mode" :disabled="!row.draft.participate" :aria-label="row.level_name+' 进入时的转场'">
                      <option v-for="item in state.options.modes" :key="item.id" :value="item.id" :disabled="!item.available">{{ item.available ? item.label : item.label+'（待补充素材）' }}</option>
                    </select>
                    <span v-else class="lvl-readonly">{{ modeLabel(row.draft.transition.mode) }}</span>
                    <span class="lvl-tip" tabindex="0" :data-lvl-tip="modeTip(row.draft.transition.mode)">?</span>
                  </td>
                  <td class="lvl-num">
                    <input v-if="row.can_edit" class="field lvl-duration" type="number" step="0.1"
                      :min="state.options.duration_s[0]" :max="state.options.duration_s[1]" :disabled="!row.draft.participate"
                      v-model.number="row.draft.transition.duration_s" :aria-label="row.level_name+' 转场时长（秒）'">
                    <span v-else class="lvl-readonly">{{ Number(row.draft.transition.duration_s).toFixed(1) }}</span>
                    <span class="lvl-unit">秒</span>
                  </td>
                  <td>
                    <label v-if="row.draft.transition.mode!=='fade'" class="lvl-switch" :class="{disabled: !row.can_edit||!row.draft.participate}">
                      <input type="checkbox" v-model="row.draft.transition.show_progress" :disabled="!row.can_edit||!row.draft.participate">{{ row.draft.transition.show_progress ? '开' : '关' }}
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
        savedDefault: "", draftDefault: "", defaultLocked: false,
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
      const shownName = row => String(row.draft.display_name || "").trim() || row.default_name;
      const [minDuration, maxDuration] = [() => state.options.duration_s[0], () => state.options.duration_s[1]];
      const validDuration = value => Number.isFinite(Number(value)) && value !== "" && value !== null
        && Number(value) >= minDuration() - 1e-9 && Number(value) <= maxDuration() + 1e-9;
      const dirtyRows = computed(() => rows.filter(row => row.can_edit && !sameRow(row.draft, row.saved)));
      const invalidRows = computed(() => dirtyRows.value.filter(row => !validDuration(row.draft.transition.duration_s)));
      const defaultDirty = computed(() => state.draftDefault !== state.savedDefault);
      const dirty = computed(() => dirtyRows.value.length > 0 || defaultDirty.value);
      const saveStateText = computed(() => {
        const parts = [];
        if (dirtyRows.value.length) parts.push(`${dirtyRows.value.length} 行`);
        if (defaultDirty.value) parts.push("默认打开的关卡");
        return `有未保存的修改：${parts.join("、")}`;
      });
      const applySource = computed(() => rows.find(row => row.is_current && row.can_edit && row.draft.participate)
        || rows.find(row => row.can_edit && row.draft.participate) || null);
      const applyTip = computed(() => applySource.value
        ? `把「${applySource.value.level_name}」这一行的转场设定复制到所有可编辑、参与切换的行，再点保存生效（不动参与切换、显示名称和默认打开）`
        : "没有可编辑、参与切换的行");
      watch(dirty, value => emit("dirty-change", value));

      function canPickDefault(row) {
        return !state.defaultLocked && row.can_edit && row.draft.participate;
      }
      function defaultTip(row) {
        if (state.defaultLocked) return "原默认关卡所在的数据集你没有编辑权限，不能修改默认打开的关卡";
        if (!row.can_edit) return "没有该数据集的编辑权限";
        if (!row.draft.participate) return "只有参与切换的关卡才能设为默认打开";
        return state.draftDefault === row.project_id ? "再点一次取消默认" : "设为默认打开";
      }
      function toggleDefault(row) {
        if (!canPickDefault(row)) return;
        state.draftDefault = state.draftDefault === row.project_id ? "" : row.project_id;
      }
      function participationChanged(row) {
        if (!row.draft.participate && state.draftDefault === row.project_id) state.draftDefault = "";
      }

      function editable(item) {
        return { transition: clone(item.transition), participate: item.participate !== false,
          display_name: item.display_name || "" };
      }
      function makeRow(item) {
        return { ...item, saved: editable(item), draft: editable(item), error: "", serverValue: null };
      }
      async function load() {
        state.loading = true; state.loadError = "";
        try {
          const data = (await axios.get(API)).data;
          state.projectId = data.project_id || "";
          state.unbound = data.state !== "bound";
          state.ueName = data.ue_project_name || data.ue_project_id || "";
          state.savedDefault = state.draftDefault = data.default_project_id || "";
          state.defaultLocked = Boolean(data.default_locked);
          if (data.options) state.options = data.options;
          rows.splice(0, rows.length, ...(data.rows || []).map(makeRow));
        } catch (error) {
          state.loadError = error.response?.data?.message || "关卡切换配置读取失败";
        } finally { state.loading = false; }
      }
      function applyToAll() {
        const source = applySource.value;
        if (!source) return;
        for (const row of rows) {
          if (row.can_edit && row.draft.participate && row !== source) row.draft.transition = clone(source.draft.transition);
        }
        emit("toast", "已复制到所有可编辑、参与切换的行，点保存后生效", "ok");
      }
      function refreshRow(row) {
        if (!row.serverValue) return;
        row.revision = row.serverValue.revision;
        row.saved = clone(row.serverValue.editable);
        row.draft = clone(row.serverValue.editable);
        row.serverValue = null; row.error = "";
      }
      async function save() {
        if (invalidRows.value.length) {
          emit("toast", `时长只能在 ${minDuration()}–${maxDuration()} 秒之间`, "err");
          return;
        }
        const pending = dirtyRows.value.slice();
        const sendDefault = defaultDirty.value;
        if (!pending.length && !sendDefault) return;
        state.saving = true;
        for (const row of pending) { row.error = ""; row.serverValue = null; }
        try {
          const body = {
            rows: pending.map(row => ({
              project_id: row.project_id,
              expected_revision: row.revision,
              transition: { ...clone(row.draft.transition), duration_s: Math.round(Number(row.draft.transition.duration_s) * 100) / 100 },
              participate: Boolean(row.draft.participate),
              display_name: String(row.draft.display_name || "").trim().slice(0, NAME_MAX),
            })),
          };
          if (sendDefault) body.default = { project_id: state.draftDefault };
          const data = (await axios.put(API, body)).data;
          const results = data.results || [];
          let ok = 0, failed = 0;
          pending.forEach((row, index) => {
            const result = results[index] || {};
            if (result.status === "ok") {
              ok += 1;
              row.revision = result.revision;
              const saved = { transition: clone(result.transition), participate: result.participate !== false,
                display_name: result.display_name || "" };
              row.saved = clone(saved); row.draft = clone(saved);
            } else {
              failed += 1;
              row.error = STATUS_TEXT[result.status] || result.message || "保存失败";
              if (result.status === "conflict") {
                row.serverValue = { revision: result.revision, editable: { transition: clone(result.transition),
                  participate: result.participate !== false, display_name: result.display_name || "" } };
              }
              if (result.status === "forbidden") { row.can_edit = false; row.draft = clone(row.saved); }
            }
          });
          const messages = [];
          let error = failed > 0;
          if (pending.length) {
            messages.push(failed ? (ok ? `已保存 ${ok} 行，${failed} 行没有保存（已标红）` : `${failed} 行没有保存（已标红）`)
              : `已保存 ${ok} 行，下一次切换到这些关卡时生效`);
          }
          if (sendDefault) {
            const result = data.default || {};
            if (result.status === "ok" || result.status === "unchanged") {
              state.savedDefault = state.draftDefault = result.project_id || "";
              messages.push("默认打开的关卡已保存，下次启动 UE 程序时生效");
            } else {
              error = true;
              state.draftDefault = state.savedDefault = result.project_id ?? state.savedDefault;
              if (result.status === "forbidden") state.defaultLocked = true;
              messages.push(`默认打开的关卡没有修改：${result.message || "保存失败"}`);
            }
          }
          emit("toast", messages.join("；"), error ? "err" : "ok");
        } catch (error) {
          emit("toast", error.response?.data?.message || "保存失败，请稍后再试", "err");
        } finally { state.saving = false; }
      }
      function goBind() {
        try { (global.top || global).location.href = "/workspace48"; } catch (_) { global.location.href = "/workspace48"; }
      }

      onMounted(load);
      return { state, rows, tip, tipEl, showTip, hideTip, dirty, dirtyRows, invalidRows, applySource, applyTip,
        saveStateText, nameMax: NAME_MAX, modeLabel, modeTip, shownName, canPickDefault, defaultTip, toggleDefault,
        participationChanged, load, save, applyToAll, refreshRow, goBind };
    },
  };
})(window);
