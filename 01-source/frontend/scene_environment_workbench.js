(function registerSceneEnvironmentWorkbench(global) {
  "use strict";

  // 4.7 NEW-15 环境 · 全局灯光。网页只存“要求的值”；UE 每 2 秒回报实际生效情况。
  const { reactive, computed, onMounted, onBeforeUnmount, watch } = Vue;
  const clone = value => JSON.parse(JSON.stringify(value));
  const DEFAULT_LIGHTING = () => ({ preset: "level_default", exposure_bias: 0, color_shift: 0, shadows: true });
  const PRESET_HINTS = {
    level_default: "美术在关卡里调好的原始灯光，升级后默认就是它",
    day: "明亮的日间阳光",
    dusk: "低角度的暖色夕照",
    night: "太阳落下，天空和环境整体变暗",
    showcase: "均匀明亮、阴影柔和，适合展示设备",
  };
  const TARGET_LABELS = { sun: "主太阳", sky_light: "天光", sky_atmosphere: "大气", fog: "雾", sky_sphere: "天空球" };
  const STATUS_POLL_MS = 3000;

  global.OntoTwinEnvironmentWorkbench = {
    emits: ["dirty-change", "toast"],
    template: `
      <div class="env-console">
        <header class="env-topbar">
          <div>
            <span class="env-eyebrow">全局灯光</span>
            <p class="env-lead">在这里设定灯光，UE 约 1 秒内生效。UE 的 Tab 面板里也能临时切换方案，但不会保存。</p>
          </div>
          <div class="env-actions">
            <span class="env-save-state" :class="{dirty}">{{ dirty ? '有未应用修改' : '已保存' }}</span>
            <span class="env-revision">版本 {{ state.revision }}</span>
            <button class="btn" :disabled="state.saving||isDefault" @click="resetDraft">恢复关卡原样</button>
            <button class="btn btn-primary" :disabled="state.saving||!dirty" @click="save">{{ state.saving ? '正在应用…' : '保存并应用' }}</button>
          </div>
        </header>

        <div v-if="state.loading" class="env-empty">正在读取环境设置…</div>
        <div v-else-if="state.loadError" class="env-empty">
          <p>{{ state.loadError }}</p>
          <button class="btn btn-sm" @click="load">重新读取</button>
        </div>
        <div v-else class="env-grid">
          <section class="env-card">
            <h2 class="env-card-title">灯光方案</h2>
            <div class="env-presets" role="radiogroup" aria-label="灯光方案">
              <button v-for="item in state.options.presets" :key="item.id" type="button" role="radio"
                class="env-preset" :class="{active:draft.preset===item.id}" :aria-checked="draft.preset===item.id"
                @click="draft.preset=item.id">
                <span class="env-preset-name">{{ item.label }}</span>
                <span class="env-preset-hint">{{ presetHint(item.id) }}</span>
              </button>
            </div>

            <h2 class="env-card-title env-gap">参数</h2>
            <div class="env-param">
              <div class="env-param-head">
                <label for="env-exposure">整体亮度</label>
                <span class="env-value">{{ signed(draft.exposure_bias) }}</span>
              </div>
              <input id="env-exposure" type="range" step="0.1" v-model.number="draft.exposure_bias"
                :min="state.options.exposure_bias[0]" :max="state.options.exposure_bias[1]">
              <div class="env-scale"><span>更暗</span><span>0 为原样</span><span>更亮</span></div>
            </div>
            <div class="env-param">
              <div class="env-param-head">
                <label for="env-color">色温</label>
                <span class="env-value">{{ colorLabel }}</span>
              </div>
              <input id="env-color" type="range" step="0.05" v-model.number="draft.color_shift"
                :min="state.options.color_shift[0]" :max="state.options.color_shift[1]">
              <div class="env-scale"><span>偏冷</span><span>0 为原样</span><span>偏暖</span></div>
            </div>
            <label class="env-check"><input type="checkbox" v-model="draft.shadows">主太阳投射阴影</label>
            <p class="env-hint">关掉后主太阳不再产生阴影；打开时保持关卡和方案本来的阴影设置。</p>
          </section>

          <section class="env-card">
            <div class="env-card-head">
              <h2 class="env-card-title">UE 生效情况</h2>
              <span class="env-muted">每 3 秒刷新</span>
            </div>
            <p class="env-summary">{{ summaryText }}</p>
            <div v-if="state.runtime.baked_lighting" class="env-warn">
              灯光含烘焙，部分效果不生效：关卡的主太阳是静态或固定光源，它的光影提前算好“画”在了模型上，切夜晚或关阴影时可能残留亮面。
            </div>
            <ul v-if="state.runtime.clients.length" class="env-clients">
              <li v-for="(item,index) in state.runtime.clients" :key="item.run_id||'legacy'">
                <span class="dot" :class="clientDot(item)"></span>
                <div class="env-client-body">
                  <strong>第 {{ index+1 }} 台{{ item.ue_project_name ? ' · '+item.ue_project_name : '' }}</strong>
                  <span>{{ clientLine(item) }}</span>
                  <span v-if="item.missing_targets.length" class="env-muted">关卡里没有：{{ item.missing_targets.map(targetLabel).join('、') }}（其余部分照常生效）</span>
                </div>
              </li>
            </ul>
            <p v-else class="env-hint">没有 UE 连着这个数据集。打开 UE 程序后，这里会显示每台的灯光状态。</p>
          </section>
        </div>
      </div>`,
    setup(_, { emit }) {
      const state = reactive({
        loading: true, saving: false, loadError: "", revision: 0, projectId: "",
        saved: DEFAULT_LIGHTING(),
        options: { presets: [], exposure_bias: [-2, 2], color_shift: [-1, 1] },
        runtime: { online_count: 0, temporary_count: 0, baked_lighting: false, clients: [] },
      });
      const draft = reactive(DEFAULT_LIGHTING());
      let timer = null;

      const same = (a, b) => a.preset === b.preset && Number(a.exposure_bias) === Number(b.exposure_bias)
        && Number(a.color_shift) === Number(b.color_shift) && Boolean(a.shadows) === Boolean(b.shadows);
      const dirty = computed(() => !state.loading && !same(draft, state.saved));
      const isDefault = computed(() => same(draft, DEFAULT_LIGHTING()));
      watch(dirty, value => emit("dirty-change", value));

      const presetLabel = id => (state.options.presets.find(item => item.id === id) || {}).label || id || "未知";
      const presetHint = id => PRESET_HINTS[id] || "";
      const targetLabel = id => TARGET_LABELS[id] || id;
      const signed = value => (Number(value) > 0 ? "+" : "") + Number(value).toFixed(1);
      const colorLabel = computed(() => {
        const value = Number(draft.color_shift);
        if (Math.abs(value) < 0.001) return "原样";
        return (value < 0 ? "偏冷 " : "偏暖 ") + Math.abs(value).toFixed(2);
      });
      const summaryText = computed(() => {
        const runtime = state.runtime;
        if (!runtime.online_count) return "目前没有 UE 在线。";
        const temporary = runtime.clients.filter(item => item.temporary);
        if (!temporary.length) return `${runtime.online_count} 台 UE 在线，都在使用网页设定。`;
        const presets = [...new Set(temporary.map(item => presetLabel(item.lighting_preset)))].join("、");
        return `${runtime.online_count} 台 UE 在线，其中 ${temporary.length} 台临时切到了${presets}。`;
      });
      function clientLine(item) {
        if (!item.reports_environment) return "这台 UE 的插件版本较旧，没有回报灯光状态";
        const current = `当前：${presetLabel(item.lighting_preset)}`;
        if (item.temporary) return `${current}（临时切换，网页设定为：${presetLabel(item.web_preset || state.saved.preset)}）`;
        if (item.environment_revision != null && item.environment_revision < state.revision) return `${current}，正在应用最新设定`;
        return `${current}，与网页设定一致`;
      }
      function clientDot(item) {
        if (!item.reports_environment) return "dot-muted";
        if (item.temporary || item.baked_lighting) return "dot-warn";
        return "dot-ok";
      }
      function assignDraft(value) { Object.assign(draft, DEFAULT_LIGHTING(), clone(value || {})); }
      function applyResponse(data, { keepDraft } = {}) {
        state.revision = Number(data.revision || 0);
        state.projectId = data.project_id || state.projectId;
        state.saved = { ...DEFAULT_LIGHTING(), ...(data.lighting || {}) };
        if (data.options) state.options = data.options;
        if (data.runtime) state.runtime = data.runtime;
        if (!keepDraft) assignDraft(state.saved);
      }

      async function load() {
        state.loading = true; state.loadError = "";
        try {
          applyResponse((await axios.get("/api/v2/scene-interactions/environment")).data);
        } catch (error) {
          state.loadError = error.response?.data?.message || "环境设置读取失败";
        } finally { state.loading = false; }
      }
      async function pollStatus() {
        if (state.loading || state.saving || document.hidden) return;
        try {
          const data = (await axios.get("/api/v2/scene-interactions/environment")).data;
          if (Number(data.revision || 0) !== state.revision && !dirty.value) applyResponse(data);
          else state.runtime = data.runtime || state.runtime;
        } catch (_) { /* 下一轮再试，不打扰用户 */ }
      }
      function resetDraft() { assignDraft(DEFAULT_LIGHTING()); }
      async function save() {
        state.saving = true;
        try {
          const res = await axios.put("/api/v2/scene-interactions/environment", {
            expected_revision: state.revision,
            expected_project_id: state.projectId || undefined,
            environment: { lighting: clone(draft) },
          });
          applyResponse(res.data);
          emit("toast", "灯光设定已保存，UE 约 1 秒内生效", "ok");
          pollStatus();
        } catch (error) {
          const data = error.response?.data || {};
          if (error.response?.status === 409) {
            // 别人刚改过灯光：保留当前草稿，只刷新基线版本，提示再保存一次。
            try {
              applyResponse((await axios.get("/api/v2/scene-interactions/environment")).data, { keepDraft: true });
              emit("toast", `灯光设定刚被别人修改过（已刷新到版本 ${state.revision}），确认无误后请再点一次保存`, "err");
            } catch (_) { emit("toast", "保存冲突，且无法读取最新设定，请刷新页面", "err"); }
          } else {
            const fields = (data.fields || []).map(item => item.message).join("；");
            emit("toast", fields || data.message || "灯光设定保存失败", "err");
          }
        } finally { state.saving = false; }
      }

      onMounted(async () => { await load(); timer = setInterval(pollStatus, STATUS_POLL_MS); });
      onBeforeUnmount(() => { if (timer) clearInterval(timer); });

      return { state, draft, dirty, isDefault, colorLabel, summaryText, presetHint, targetLabel, signed,
        clientLine, clientDot, load, save, resetDraft };
    },
  };
})(window);
