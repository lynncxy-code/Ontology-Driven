(function registerSceneEnvironmentWorkbench(global) {
  "use strict";

  // 4.7 环境工作台（全局灯光、天气与摆放的灯）。后台只存“要求的值”；UE 每 2 秒回报实际生效情况。
  const { reactive, ref, computed, nextTick, onMounted, onBeforeUnmount, watch } = Vue;
  const clone = value => JSON.parse(JSON.stringify(value));
  // 每个灯光方案各记一套参数（产品 2026-11-29 决定）：切换方案时滑块显示该方案自己的数值。
  const PRESET_IDS = ["level_default", "day", "dusk", "night", "showcase"];
  const NEUTRAL = () => ({ exposure_bias: 0, color_shift: 0, shadows: true });
  const DEFAULT_LIGHTING = () => ({
    preset: "level_default",
    adjustments: Object.fromEntries(PRESET_IDS.map(id => [id, NEUTRAL()])),
  });
  const sameAdjustment = (a, b) => Number(a?.exposure_bias ?? 0) === Number(b?.exposure_bias ?? 0)
    && Number(a?.color_shift ?? 0) === Number(b?.color_shift ?? 0)
    && Boolean(a?.shadows ?? true) === Boolean(b?.shadows ?? true);
  // 后台返回的数据补齐成“5 个方案各一套”，不认识的方案丢掉。
  function normalizeLighting(value) {
    const result = DEFAULT_LIGHTING();
    if (value && PRESET_IDS.includes(value.preset)) result.preset = value.preset;
    const adjustments = (value && value.adjustments) || {};
    for (const id of PRESET_IDS) Object.assign(result.adjustments[id], clone(adjustments[id] || {}));
    return result;
  }
  const PRESET_HINTS = {
    level_default: "美术在关卡里调好的原始灯光，升级后默认就是它",
    day: "明亮的日间阳光",
    dusk: "低角度的暖色夕照",
    night: "太阳落下，天空和环境整体变暗",
    showcase: "均匀明亮、阴影柔和，适合展示设备",
  };
  // NEW-17 天气：晴、阴、雾、雨、雪，各分小、中、大三档；晴没有强度。
  const WEATHER_TYPES = [["clear", "晴"], ["overcast", "阴"], ["fog", "雾"], ["rain", "雨"], ["snow", "雪"]];
  const WEATHER_INTENSITIES = [["light", "小"], ["medium", "中"], ["heavy", "大"]];
  const DEFAULT_WEATHER = () => ({ type: "clear", intensity: "medium" });
  function normalizeWeather(value) {
    const result = DEFAULT_WEATHER();
    if (value && WEATHER_TYPES.some(([id]) => id === value.type)) result.type = value.type;
    if (value && WEATHER_INTENSITIES.some(([id]) => id === value.intensity)) result.intensity = value.intensity;
    return result;
  }
  // 晴没有强度，两种不同强度值的「晴」视作同一天气。
  const sameWeather = (a, b) => a.type === b.type && (a.type === "clear" || a.intensity === b.intensity);
  const WEATHER_HINTS = {
    clear: "关卡原样，不加天气效果",
    overcast: "云层变厚，阳光变暗",
    fog: "远处被雾遮住",
    rain: "雨跟着镜头下，室内不下；阳光变暗",
    snow: "雪跟着镜头下，室内不下；阳光变暗",
  };
  const TARGET_LABELS = { sun: "主太阳", sky_light: "天光", sky_atmosphere: "大气", fog: "雾", sky_sphere: "天空球" };
  const STATUS_POLL_MS = 3000;

  global.OntoTwinEnvironmentWorkbench = {
    emits: ["dirty-change", "toast"],
    components: { PlacedLightsPanel: global.OntoTwinPlacedLightsPanel },
    template: `
      <div class="env-shell" @mouseover="showTip" @mouseout="hideTip" @focusin="showTip" @focusout="hideTip">
        <div v-if="tip.text" ref="tipEl" class="env-float-tip" :style="{left: tip.x+'px', top: tip.y+'px'}" role="tooltip">{{ tip.text }}</div>
        <div class="env-toolbar">
          <div class="env-toolbar-left">
            <div v-if="ueReady" class="env-ue">
              <button type="button" class="env-ue-chip" :aria-expanded="ueOpen" @click="ueOpen=!ueOpen">
                <span class="dot" :class="ueDot"></span>{{ ueChipText }}
              </button>
              <div v-if="ueOpen" class="env-ue-pop">
                <p class="env-ue-summary">{{ summaryText }}</p>
                <ul v-if="state.runtime.clients.length" class="env-clients">
                  <li v-for="(item,index) in state.runtime.clients" :key="item.run_id||'legacy'">
                    <span class="dot" :class="clientDot(item)"></span>
                    <div class="env-client-body">
                      <strong>第 {{ index+1 }} 台{{ item.ue_project_name ? ' · '+item.ue_project_name : '' }}</strong>
                      <span>{{ clientLine(item) }}</span>
                      <span v-if="item.missing_targets.length" class="env-muted">缺：{{ item.missing_targets.map(targetLabel).join('、') }}，其余照常生效</span>
                    </div>
                  </li>
                </ul>
              </div>
            </div>
            <span v-if="ueReady" class="env-toolbar-sep" aria-hidden="true"></span>
            <span class="env-scope-label">全局环境（灯光与天气）
              <span class="env-tip" tabindex="0" data-env-tip="保存后 UE 约 1 秒内生效。UE 的 Tab 面板里也能临时切换灯光或天气，但不会改写后台设定。下方“摆放的灯”每次调整即时保存。">?</span>
            </span>
          </div>
          <div class="env-toolbar-right">
            <span class="env-save-state" :class="{dirty}">{{ dirty ? dirtyText : '已保存' }}</span>
            <span class="env-revision">版本 {{ state.revision }}</span>
            <button class="btn btn-sm" :disabled="state.saving||isDefault" @click="resetDraft">恢复关卡原样</button>
            <button class="btn btn-primary btn-sm" :disabled="state.saving||!dirty" @click="save">{{ state.saving ? '正在应用…' : '保存并应用' }}</button>
          </div>
        </div>

        <div v-if="state.loading" class="env-empty">正在读取环境设置…</div>
        <div v-else-if="state.loadError" class="env-empty">
          <p>{{ state.loadError }}</p>
          <button class="btn btn-sm" @click="load">重新读取</button>
        </div>
        <div v-else class="env-console">
          <div class="env-global-grid">
            <section class="env-card">
              <div class="env-card-head">
                <div class="env-card-title-wrap">
                  <h2 class="env-card-title">全局灯光
                    <span class="env-tip" tabindex="0" data-env-tip="选择场景的整体光影基调，再按需微调亮度、色温与阴影。点顶部“保存并应用”后生效。">?</span>
                  </h2>
                </div>
                <span class="env-muted">当前生效：{{ presetLabel(state.saved.preset) }}</span>
              </div>
              <div class="env-card-body">
                <div v-if="state.runtime.baked_lighting" class="env-warn">灯光含烘焙，部分效果不生效
                  <span class="env-tip" tabindex="0" data-env-tip="主太阳是静态或固定光源，光影提前“画”在了模型上，切夜晚或关阴影时可能残留亮面。">?</span>
                </div>
                <div class="env-option-tray" role="radiogroup" aria-label="灯光方案">
                  <button v-for="item in state.options.presets" :key="item.id" type="button" role="radio"
                    class="env-preset" :class="{active:draft.preset===item.id}" :aria-checked="draft.preset===item.id"
                    :data-env-tip="presetHint(item.id)" @click="draft.preset=item.id">
                    <span class="env-preset-top">
                      <span class="env-preset-name">{{ item.label }}</span>
                      <span v-if="presetUnsaved(item.id)" class="dot dot-warn env-mark" aria-label="参数未保存" data-env-tip="参数未保存"></span>
                      <span v-else-if="presetTuned(item.id)" class="dot dot-muted env-mark" aria-label="已微调" data-env-tip="已微调"></span>
                    </span>
                    <span class="env-preset-foot">
                      <span v-if="state.saved.preset===item.id" class="env-live-pill"><span class="dot dot-ok"></span>生效中</span>
                    </span>
                  </button>
                </div>

                <div class="env-tune">
                  <div class="env-tune-head">
                    <h3 class="env-tune-title">{{ presetLabel(draft.preset) }} · 参数微调
                      <span class="env-tip" tabindex="0" data-env-tip="每个方案各记一套参数。0 为方案本来的样子。">?</span>
                    </h3>
                    <button class="btn btn-ghost btn-sm" type="button" :disabled="state.saving||!presetTuned(draft.preset)" @click="resetCurrent">归零</button>
                  </div>
                  <div class="env-param-grid">
                    <div class="env-param">
                      <div class="env-param-head">
                        <label for="env-exposure">整体亮度</label>
                        <span class="env-value">{{ signed(current.exposure_bias) }}</span>
                      </div>
                      <input id="env-exposure" type="range" step="0.1" v-model.number="current.exposure_bias"
                        :min="state.options.exposure_bias[0]" :max="state.options.exposure_bias[1]">
                      <div class="env-scale"><span>暗</span><span>亮</span></div>
                    </div>
                    <div class="env-param">
                      <div class="env-param-head">
                        <label for="env-color">色温</label>
                        <span class="env-value">{{ colorLabel }}</span>
                      </div>
                      <input id="env-color" type="range" step="0.05" v-model.number="current.color_shift"
                        :min="state.options.color_shift[0]" :max="state.options.color_shift[1]">
                      <div class="env-scale"><span>冷</span><span>暖</span></div>
                    </div>
                  </div>
                  <div class="env-check-row">
                    <label class="env-check"><input type="checkbox" v-model="current.shadows">主太阳阴影</label>
                    <span class="env-tip" tabindex="0" data-env-tip="关卡里主太阳是否投射阴影。关掉可减轻杂乱阴影；打开时保持关卡和方案本来的阴影。">?</span>
                  </div>
                </div>
              </div>
            </section>

            <section class="env-card" :class="{'env-card-off': weatherGray}">
              <div class="env-card-head">
                <div class="env-card-title-wrap">
                  <h2 class="env-card-title">天气
                    <span class="env-tip" tabindex="0" data-env-tip="雨雪跟着镜头下，室内不下；阴、雨、雪会压暗阳光。UE 的 Tab 面板里也能临时切换天气，但不会改写后台设定。">?</span>
                  </h2>
                </div>
                <span v-if="weatherPartial" class="env-muted">{{ weatherPartial }}</span>
                <span v-else-if="weatherGray" class="env-chip-subtle">未安装插件</span>
                <span v-else class="env-muted">当前生效：{{ weatherLabel(state.savedWeather) }}</span>
              </div>
              <div class="env-card-body">
                <p v-if="weatherGray" class="env-reason">本工程未安装天气插件，灯光与摆放的灯仍可正常使用。</p>
                <div class="env-option-tray env-weather" role="radiogroup" aria-label="天气">
                  <button v-for="item in weatherTypes" :key="item.id" type="button" role="radio"
                    class="env-preset" :class="{active:weather.type===item.id}" :aria-checked="weather.type===item.id"
                    :disabled="weatherGray" :data-env-tip="weatherGray ? '' : weatherHint(item.id)" @click="weather.type=item.id">
                    <span class="env-preset-top">
                      <span class="env-preset-name">{{ item.label }}</span>
                    </span>
                    <span class="env-preset-foot">
                      <span v-if="state.savedWeather.type===item.id" class="env-live-pill"><span class="dot dot-ok"></span>生效</span>
                    </span>
                  </button>
                </div>
                <div class="env-strength-block">
                  <div class="env-strength-head">
                    <span class="env-strength-label">天气强度</span>
                    <span v-if="showClearStrengthHint" class="env-muted">晴天无需调节强度</span>
                  </div>
                  <div class="env-segment" role="radiogroup" aria-label="天气强度">
                    <button v-for="item in weatherIntensities" :key="item.id" type="button" role="radio"
                      :class="{active:intensityActive(item.id)}" :aria-checked="intensityActive(item.id)"
                      :disabled="!strengthEnabled" @click="weather.intensity=item.id">{{ item.label }}</button>
                  </div>
                </div>
                <p v-if="!weatherGray" class="env-weather-note">{{ weatherHint(weather.type) }}</p>
              </div>
            </section>
          </div>

          <placed-lights-panel :revision="state.revision" @toast="(message, type) => emit('toast', message, type)"
            @limits-saved="data => applyResponse(data, { keepDraft: true })"></placed-lights-panel>
        </div>
      </div>`,
    setup(_, { emit }) {
      const state = reactive({
        loading: true, saving: false, loadError: "", revision: 0, projectId: "",
        saved: DEFAULT_LIGHTING(),
        savedWeather: DEFAULT_WEATHER(),
        options: { presets: [], exposure_bias: [-2, 2], color_shift: [-1, 1] },
        runtime: { online_count: 0, temporary_count: 0, baked_lighting: false, weather: { state: "unknown" }, clients: [] },
      });
      const draft = reactive(DEFAULT_LIGHTING());
      const weather = reactive(DEFAULT_WEATHER());
      let timer = null;

      const same = (a, b) => a.preset === b.preset
        && PRESET_IDS.every(id => sameAdjustment(a.adjustments[id], b.adjustments[id]));
      const dirty = computed(() => !state.loading && (!same(draft, state.saved) || !sameWeather(weather, state.savedWeather)));
      const ueOpen = ref(false);
      // 悬停提示用一个固定定位的浮层，按窗口边缘自动挪位，不会被页面滚动区裁掉。
      const tip = reactive({ text: "", x: 0, y: 0 });
      const tipEl = ref(null);
      let tipTarget = null;
      function showTip(event) {
        const target = event.target.closest?.("[data-env-tip]");
        if (!target || !target.dataset.envTip || target === tipTarget) return;
        tipTarget = target;
        tip.text = target.dataset.envTip;
        const box = target.getBoundingClientRect();
        tip.x = box.left; tip.y = box.bottom + 6;
        nextTick(() => {
          const el = tipEl.value;
          if (!el) return;
          const w = el.offsetWidth, h = el.offsetHeight, vw = window.innerWidth, vh = window.innerHeight;
          let x = box.left + box.width / 2 - w / 2;
          x = Math.max(8, Math.min(x, vw - w - 8));
          let y = box.bottom + 6;
          if (y + h > vh - 8) y = box.top - h - 6;
          tip.x = x; tip.y = Math.max(8, y);
        });
      }
      function hideTip(event) {
        if (!tipTarget) return;
        if (event.relatedTarget && tipTarget.contains(event.relatedTarget)) return;
        tipTarget = null; tip.text = "";
      }
      const ueReady = computed(() => !state.loading && !state.loadError);
      const ueChipText = computed(() => {
        const runtime = state.runtime;
        if (!runtime.online_count) return "UE 未连接";
        const g = runtimeGroups.value;
        const other = g.temporary.length + g.pending.length + g.legacy.length;
        return other ? `${runtime.online_count} 台 UE · ${other} 台未用后台设定` : `${runtime.online_count} 台 UE 在线`;
      });
      const ueDot = computed(() => {
        if (!state.runtime.online_count) return "dot-muted";
        return runtimeGroups.value.ok.length === state.runtime.clients.length ? "dot-ok" : "dot-warn";
      });
      const current = computed(() => draft.adjustments[draft.preset]);
      const presetUnsaved = id => !sameAdjustment(draft.adjustments[id], state.saved.adjustments[id]);
      const presetTuned = id => !sameAdjustment(draft.adjustments[id], NEUTRAL());
      const dirtyText = computed(() => {
        const parts = [];
        if (draft.preset !== state.saved.preset) parts.push(`方案改为「${presetLabel(draft.preset)}」`);
        const tuned = PRESET_IDS.filter(presetUnsaved).map(id => `「${presetLabel(id)}」`);
        if (tuned.length) parts.push(`${tuned.join("")}的参数`);
        if (!sameWeather(weather, state.savedWeather)) parts.push(`天气改为「${weatherLabel(weather)}」`);
        return `未保存：${parts.join("，")}`;
      });
      const isDefault = computed(() => same(draft, DEFAULT_LIGHTING()) && weather.type === "clear");
      // 天气选项来自后台；旧后台没有时用本地默认，避免页面空白。
      const weatherTypes = computed(() => state.options.weather_types || WEATHER_TYPES.map(([id, label]) => ({ id, label })));
      const weatherIntensities = computed(() => state.options.weather_intensities
        || WEATHER_INTENSITIES.map(([id, label]) => ({ id, label })));
      const weatherHint = id => WEATHER_HINTS[id] || "";
      // 晴没有强度：强度按钮不可选，也不显示选中。
      const strengthEnabled = computed(() => !weatherGray.value && weather.type !== "clear");
      const showClearStrengthHint = computed(() => !weatherGray.value && weather.type === "clear");
      const intensityActive = id => weather.type !== "clear" && weather.intensity === id;
      // 在线的 UE 都回报“没装天气插件”时才置灰；没有 UE 在线时无法确认，照常可选。
      const weatherGray = computed(() => state.runtime.weather?.state === "none");
      const weatherPartial = computed(() => {
        const info = state.runtime.weather || {};
        if (info.state !== "some") return "";
        return `${info.reporting_count - info.available_count} 台 UE 未安装天气插件`;
      });
      watch(dirty, value => emit("dirty-change", value));

      const presetLabel = id => (state.options.presets.find(item => item.id === id) || {}).label || id || "未知";
      function weatherLabel(value) {
        const type = (WEATHER_TYPES.find(([id]) => id === value?.type) || [])[1] || "未知";
        if (!value || value.type === "clear") return type;
        const intensity = (WEATHER_INTENSITIES.find(([id]) => id === value.intensity) || [])[1] || "";
        return intensity ? `${type} · ${intensity}` : type;
      }
      const presetHint = id => PRESET_HINTS[id] || "";
      const targetLabel = id => TARGET_LABELS[id] || id;
      const signed = value => (Number(value) > 0 ? "+" : "") + Number(value).toFixed(1);
      const colorLabel = computed(() => {
        const value = Number(current.value.color_shift);
        if (Math.abs(value) < 0.001) return "原样";
        return (value < 0 ? "偏冷 " : "偏暖 ") + Math.abs(value).toFixed(2);
      });
      // 逐台归类，汇总和明细用同一套判断，不会互相矛盾。
      const clientKind = item => {
        if (!item.reports_environment) return "legacy";
        if (item.temporary || item.weather_temporary) return "temporary";
        if (item.environment_revision != null && item.environment_revision < state.revision) return "pending";
        return "ok";
      };
      const runtimeGroups = computed(() => {
        const groups = { ok: [], temporary: [], pending: [], legacy: [] };
        for (const item of state.runtime.clients || []) groups[clientKind(item)].push(item);
        return groups;
      });
      const summaryText = computed(() => {
        const runtime = state.runtime;
        if (!runtime.online_count) return "目前没有 UE 在线。";
        const g = runtimeGroups.value;
        const parts = [];
        if (g.temporary.length) {
          const labels = [...new Set(g.temporary.flatMap(item => [
            item.temporary ? presetLabel(item.lighting_preset) : "",
            item.weather_temporary ? weatherLabel({ type: item.weather_type, intensity: item.weather_intensity }) : "",
          ]).filter(Boolean))].join("、");
          parts.push(`${g.temporary.length} 台临时切到了${labels}`);
        }
        if (g.pending.length) parts.push(`${g.pending.length} 台正在应用最新设定`);
        if (g.legacy.length) parts.push(`${g.legacy.length} 台插件较旧，没有回报灯光`);
        if (!parts.length) return `${runtime.online_count} 台 UE 在线，都在使用后台设定。`;
        return `${runtime.online_count} 台 UE 在线，其中 ${parts.join("，")}。`;
      });
      function lightingLine(item) {
        const current = `当前：${presetLabel(item.lighting_preset)}`;
        if (item.temporary) return `${current}（临时切换，后台设定为：${presetLabel(item.web_preset || state.saved.preset)}）`;
        if (item.environment_revision != null && item.environment_revision < state.revision) return `${current}，正在应用最新设定`;
        return `${current}，与后台设定一致`;
      }
      function clientLine(item) {
        if (!item.reports_environment) return "这台 UE 的插件版本较旧，没有回报灯光状态";
        const line = lightingLine(item);
        if (item.weather_available == null) return line;  // 插件早于天气功能
        if (!item.weather_available) return `${line}；未安装天气插件`;
        const current = weatherLabel({ type: item.weather_type, intensity: item.weather_intensity });
        return item.weather_temporary ? `${line}；天气临时：${current}` : `${line}；天气：${current}`;
      }
      function clientDot(item) {
        if (!item.reports_environment) return "dot-muted";
        if (item.temporary || item.weather_temporary || item.baked_lighting) return "dot-warn";
        return "dot-ok";
      }
      function assignDraft(value, weatherValue) {
        Object.assign(draft, normalizeLighting(value));
        Object.assign(weather, normalizeWeather(weatherValue));
      }
      function applyResponse(data, { keepDraft } = {}) {
        state.revision = Number(data.revision || 0);
        state.projectId = data.project_id || state.projectId;
        state.saved = normalizeLighting(data.lighting);
        state.savedWeather = normalizeWeather(data.weather);
        if (data.options) state.options = data.options;
        if (data.runtime) state.runtime = data.runtime;
        if (!keepDraft) assignDraft(state.saved, state.savedWeather);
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
          if (data.project_id && state.projectId && data.project_id !== state.projectId) projectSwitched(data);
          else if (Number(data.revision || 0) !== state.revision && !dirty.value) applyResponse(data);
          else state.runtime = data.runtime || state.runtime;
        } catch (_) { /* 下一轮再试，不打扰用户 */ }
      }
      function projectSwitched(data) {
        const hadDraft = dirty.value;
        applyResponse(data);
        emit("toast", hadDraft ? "打开的数据集已切换，已读取新数据集的环境设定，之前未保存的修改没有保存" : "打开的数据集已切换，已读取新数据集的环境设定", hadDraft ? "err" : "ok");
      }
      // 恢复关卡原样 = 灯光全部归零 + 晴（强度保留，下次选天气时沿用）。
      function resetDraft() { assignDraft(DEFAULT_LIGHTING(), { ...clone(weather), type: "clear" }); }
      function resetCurrent() { Object.assign(draft.adjustments[draft.preset], NEUTRAL()); }
      async function save() {
        state.saving = true;
        try {
          const res = await axios.put("/api/v2/scene-interactions/environment", {
            expected_revision: state.revision,
            expected_project_id: state.projectId || undefined,
            environment: { lighting: clone(draft), weather: clone(weather) },
          });
          applyResponse(res.data);
          emit("toast", "环境设定已保存，UE 约 1 秒内生效", "ok");
          pollStatus();
        } catch (error) {
          const data = error.response?.data || {};
          if (error.response?.status === 409) {
            // 打开的数据集换了：丢掉草稿、读新数据集，绝不把旧草稿存进新数据集。
            // 同一数据集别人刚改过灯光：保留草稿，只刷新基线版本，提示再保存一次。
            try {
              const latest = (await axios.get("/api/v2/scene-interactions/environment")).data;
              if (data.error === "project changed" || (latest.project_id && latest.project_id !== state.projectId)) {
                projectSwitched(latest);
                return;
              }
              applyResponse(latest, { keepDraft: true });
              emit("toast", `环境设定刚被别人修改过（已刷新到版本 ${state.revision}），确认无误后请再点一次保存`, "err");
            } catch (_) { emit("toast", "保存冲突，且无法读取最新设定，请刷新页面", "err"); }
          } else {
            const fields = (data.fields || []).map(item => item.message).join("；");
            emit("toast", fields || data.message || "环境设定保存失败", "err");
          }
        } finally { state.saving = false; }
      }

      // 点浮层外任意处收起 UE 生效情况。
      const closeUe = event => { if (ueOpen.value && !event.target.closest?.(".env-ue")) ueOpen.value = false; };
      onMounted(async () => { document.addEventListener?.("click", closeUe); await load(); timer = setInterval(pollStatus, STATUS_POLL_MS); });
      onBeforeUnmount(() => { document.removeEventListener?.("click", closeUe); if (timer) clearInterval(timer); });

      return { emit, applyResponse, state, draft, weather, weatherTypes, weatherIntensities, weatherHint, weatherGray, weatherPartial, weatherLabel,
        strengthEnabled, showClearStrengthHint, intensityActive,
        current, dirty, ueOpen, ueReady, tip, tipEl, showTip, hideTip, ueChipText, ueDot, dirtyText, isDefault, colorLabel, summaryText, presetHint, presetLabel,
        presetUnsaved, presetTuned, targetLabel, signed, clientLine, clientDot, load, save, resetDraft, resetCurrent };
    },
  };
})(window);
