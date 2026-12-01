(function registerPlacedLightsPanel(global) {
  "use strict";

  // 4.7 NEW-16 / OPT-14 摆放的灯：「环境」页下半区通宽卡片。
  // 后台按房间分组管理开关、亮度、颜色、名称、房间与移入回收站，每次修改立即保存。
  const { reactive, ref, computed, onMounted, onBeforeUnmount, watch } = Vue;
  const POLL_MS = 3000;
  const UNASSIGNED = "";

  global.OntoTwinPlacedLightsPanel = {
    props: { revision: { type: Number, default: 0 } },
    emits: ["toast", "limits-saved"],
    template: `
      <section class="env-card" @focusin="flags.editing=true" @focusout="flags.editing=false" @keydown.esc="closeDeleteModal">
        <div class="env-card-head">
          <div class="env-card-title-wrap">
            <h2 class="env-card-title">摆放的灯（{{ state.lights.length }}）
              <span class="env-tip" tabindex="0" data-env-tip="每项修改立即保存，约 1 秒内在 UE 里生效。可在这里调参或删入回收站；新增与移动灯请到 UE 的 F10。">?</span>
            </h2>
            <span class="env-chip-subtle">即时生效</span>
          </div>
          <div class="env-light-head-right">
            <div class="env-light-usage">
              <span :class="{over: overLights}">已用 {{ state.usage.lights }} / {{ state.limits.max_lights }} 盏<template v-if="overLights">（超限，不能再新增）</template></span>
              <span :class="{over: overShadows}">阴影 {{ state.usage.shadowed }} / {{ state.limits.max_shadowed }} 盏<template v-if="overShadows">（超限，不能再打开阴影）</template></span>
            </div>
            <button class="btn btn-ghost btn-sm" type="button" @click="flags.limitsOpen=!flags.limitsOpen" :aria-expanded="flags.limitsOpen">上限</button>
            <div class="env-light-bulk" v-if="state.lights.length">
              <button class="btn btn-sm" type="button" :disabled="busy" @click="switchAll(state.lights, true)">全部开</button>
              <button class="btn btn-sm" type="button" :disabled="busy" @click="switchAll(state.lights, false)">全部关</button>
            </div>
          </div>
        </div>

        <div v-if="flags.limitsOpen" class="env-light-limits">
          <label>总灯数 <input class="field" type="number" min="0" :max="state.options.max_lights[1]" step="1" v-model.number="limitDraft.max_lights"></label>
          <label>阴影灯 <input class="field" type="number" min="0" :max="state.options.max_shadowed[1]" step="1" v-model.number="limitDraft.max_shadowed"></label>
          <span class="env-tip" tabindex="0" data-env-tip="每个关卡的上限。总灯数 0–128，阴影灯 0–16。调低后已有的灯照常亮，只是不能再新增。">?</span>
          <button class="btn btn-sm" type="button" :disabled="busy||!limitsChanged" @click="saveLimits">保存上限</button>
        </div>

        <div class="env-card-body env-card-body-tight">
          <div v-if="state.loading" class="env-empty">正在读取摆放的灯…</div>
          <div v-else-if="state.loadError" class="env-empty"><p>{{ state.loadError }}</p><button class="btn btn-sm" type="button" @click="load">重新读取</button></div>
          <div v-else-if="!state.lights.length" class="env-light-none">
            <div>还没有摆放的灯</div>
            <p>在 UE 中按 F10 打开模型库「灯光」页签即可拖入摆放，摆好后会自动出现在这里。</p>
          </div>
          <div v-else class="env-light-groups">
            <div v-for="group in groups" :key="group.key" class="env-light-group">
              <div class="env-light-group-head">
                <button type="button" class="env-light-fold" :aria-expanded="!folded[group.key]" @click="folded[group.key]=!folded[group.key]">
                  <span class="env-light-caret" :class="{open:!folded[group.key]}"></span>
                  <span>{{ group.label }}</span>
                  <span class="env-light-count">（{{ group.lights.length }}）</span>
                </button>
                <div class="env-group-toggle">
                  <span class="env-group-state">{{ groupStateLabel(group) }}</span>
                  <button type="button" role="switch" class="env-switch"
                    :class="{on: groupHasEnabled(group)}"
                    :aria-checked="groupHasEnabled(group)"
                    :aria-label="group.label + (groupHasEnabled(group) ? '：点击全部关闭' : '：点击全部打开')"
                    :data-env-tip="groupHasEnabled(group) ? '点击关闭本组全部灯光' : '点击打开本组全部灯光'"
                    :disabled="busy"
                    @click="toggleGroup(group)">
                    <span class="env-switch-thumb"></span>
                  </button>
                </div>
              </div>
              <div v-if="!folded[group.key]" class="env-light-table-wrap">
                <table class="env-light-table">
                  <thead>
                    <tr>
                      <th>名称</th>
                      <th>类型</th>
                      <th>开关</th>
                      <th>亮度</th>
                      <th>颜色</th>
                      <th>所属房间</th>
                      <th class="env-light-ops-cell">操作</th>
                    </tr>
                  </thead>
                  <tbody>
                    <tr v-for="item in group.lights" :key="item.id" :class="{off:!item.light.enabled}">
                      <td class="env-light-name">
                        <input class="field" :value="item.display_name" maxlength="255" aria-label="名称"
                          @change="rename(item, $event)">
                      </td>
                      <td class="env-light-kind-cell">
                        <span class="env-light-kind">{{ typeLabel(item.light.light_type) }}<span v-if="item.light.cast_shadows" class="env-chip-subtle">阴影</span></span>
                      </td>
                      <td class="env-light-switch-cell">
                        <button type="button" role="switch" class="env-switch env-switch-sm"
                          :class="{on: item.light.enabled}"
                          :aria-checked="item.light.enabled"
                          :aria-label="item.display_name + (item.light.enabled ? '：已开，点击关闭' : '：已关，点击打开')"
                          :disabled="busy"
                          @click="send(item, {light:{enabled:!item.light.enabled}})">
                          <span class="env-switch-thumb"></span>
                        </button>
                      </td>
                      <td class="env-light-intensity-cell">
                        <span class="env-light-intensity">
                          <input class="field" type="number" min="0" :max="state.options.intensity_lm[1]" step="100"
                            :value="item.light.intensity_lm" aria-label="亮度（流明）" @change="setIntensity(item, $event)">
                          <span class="env-muted" data-env-tip="单位流明。普通办公室吸顶灯约 800，十几米高的厂房要几万。">lm</span>
                        </span>
                      </td>
                      <td class="env-light-color-cell">
                        <select class="field" :value="item.light.color" aria-label="颜色" @change="send(item, {light:{color:$event.target.value}})">
                          <option v-for="color in state.options.colors" :key="color.id" :value="color.id">{{ color.label }}</option>
                        </select>
                      </td>
                      <td class="env-light-zone-cell">
                        <select class="field" :value="item.zone_id||''" aria-label="房间" @change="send(item, {zone_id:$event.target.value||null})">
                          <option value="">未分配</option>
                          <option v-for="zone in state.zones" :key="zone.zone_id" :value="zone.zone_id">{{ zone.path }}</option>
                        </select>
                      </td>
                      <td class="env-light-ops-cell">
                        <button type="button" class="btn btn-ghost btn-sm env-light-del" :disabled="busy" @click="askDelete(item)">删除</button>
                      </td>
                    </tr>
                  </tbody>
                </table>
              </div>
            </div>
          </div>
        </div>

        <div v-if="deleteTarget" class="modal-mask" @click.self="closeDeleteModal">
          <div class="modal" role="dialog" aria-modal="true" aria-labelledby="env-del-light-title">
            <h3 id="env-del-light-title">删除灯光？</h3>
            <p>将「{{ deleteTarget.display_name }}」移入回收站，UE 场景中约 1 秒后同步消失；如需找回，可前往「回收站」恢复。</p>
            <div class="modal-foot">
              <button type="button" class="btn" :disabled="busy" @click="closeDeleteModal">取消</button>
              <button type="button" class="btn btn-danger" :disabled="busy" @click="confirmDelete">{{ busy ? '正在删除…' : '移入回收站' }}</button>
            </div>
          </div>
        </div>
      </section>`,
    setup(props, { emit }) {
      const state = reactive({
        loading: true, loadError: "", projectId: "", lights: [], zones: [],
        usage: { lights: 0, shadowed: 0 }, limits: { max_lights: 64, max_shadowed: 16 },
        options: { colors: [], light_types: [], intensity_lm: [0, 100000], max_lights: [0, 128], max_shadowed: [0, 16] },
      });
      const limitDraft = reactive({ max_lights: 64, max_shadowed: 16 });
      const folded = reactive({});
      const flags = reactive({ pending: 0, editing: false, limitsOpen: false });
      const deleteTarget = ref(null);
      let timer = null;

      const busy = computed(() => flags.pending > 0);
      const overLights = computed(() => state.usage.lights > state.limits.max_lights);
      const overShadows = computed(() => state.usage.shadowed > state.limits.max_shadowed);
      const limitsChanged = computed(() => limitDraft.max_lights !== state.limits.max_lights
        || limitDraft.max_shadowed !== state.limits.max_shadowed);
      const typeLabel = id => (state.options.light_types.find(item => item.id === id) || {}).label || id;
      const groups = computed(() => {
        const byZone = new Map();
        for (const light of state.lights) {
          const key = light.zone_id || UNASSIGNED;
          if (!byZone.has(key)) byZone.set(key, { key, label: light.zone_path || "未分配", lights: [] });
          byZone.get(key).lights.push(light);
        }
        // 有房间的组按路径排，“未分配”放最后。
        return [...byZone.values()].sort((a, b) => (a.key === UNASSIGNED) - (b.key === UNASSIGNED)
          || a.label.localeCompare(b.label, "zh"));
      });

      const groupEnabledCount = group => group.lights.filter(item => item.light.enabled).length;
      const groupHasEnabled = group => groupEnabledCount(group) > 0;
      function groupStateLabel(group) {
        const on = groupEnabledCount(group);
        if (!on) return "已关";
        if (on === group.lights.length) return "已开";
        return `已开 ${on}/${group.lights.length}`;
      }
      function toggleGroup(group) {
        switchAll(group.lights, !groupHasEnabled(group));
      }

      function apply(data) {
        state.projectId = data.project_id || state.projectId;
        state.lights = data.lights || [];
        state.zones = data.zones || [];
        state.usage = data.usage || state.usage;
        if (data.options) state.options = data.options;
        const limitsMoved = !data.limits || data.limits.max_lights !== state.limits.max_lights
          || data.limits.max_shadowed !== state.limits.max_shadowed;
        if (data.limits) state.limits = data.limits;
        if (limitsMoved && !flags.limitsOpen) Object.assign(limitDraft, state.limits);
      }
      async function load() {
        state.loading = !state.lights.length; state.loadError = "";
        try { apply((await axios.get("/api/v2/scene-interactions/placed-lights")).data); }
        catch (error) { state.loadError = error.response?.data?.message || "摆放的灯读取失败"; }
        finally { state.loading = false; }
      }
      async function poll() {
        // 正在输入、弹确认框或正在保存时不刷新，免得把用户手上的操作冲掉。
        if (document.hidden || flags.editing || flags.pending || deleteTarget.value || state.loadError) return;
        try { apply((await axios.get("/api/v2/scene-interactions/placed-lights")).data); } catch (_) { /* 下一轮再试 */ }
      }
      async function sendUpdates(updates) {
        flags.pending += 1;
        try {
          const res = await axios.post("/api/v2/scene-interactions/placed-lights", {
            expected_project_id: state.projectId, updates,
          });
          apply(res.data);
          return true;
        } catch (error) {
          const data = error.response?.data || {};
          const fields = (data.fields || []).map(item => item.message).join("；");
          emit("toast", fields || data.message || "保存失败，请重试", "err");
          await load();
          return false;
        } finally { flags.pending -= 1; }
      }
      const send = (item, change) => sendUpdates([{ id: item.id, ...change }]);
      function switchAll(lights, enabled) {
        const updates = lights.filter(item => item.light.enabled !== enabled)
          .map(item => ({ id: item.id, light: { enabled } }));
        if (updates.length) sendUpdates(updates);
      }
      function askDelete(item) { deleteTarget.value = item; }
      function closeDeleteModal() { if (!busy.value) deleteTarget.value = null; }
      async function confirmDelete() {
        const target = deleteTarget.value;
        if (!target) return;
        flags.pending += 1;
        try {
          const res = await axios.post("/api/v2/scene-interactions/placed-lights/delete", {
            expected_project_id: state.projectId, ids: [target.id],
          });
          apply(res.data);
          deleteTarget.value = null;
          emit("toast", `「${target.display_name}」已移入回收站，UE 约 1 秒后同步消失`, "ok");
        } catch (error) {
          const data = error.response?.data || {};
          emit("toast", data.message || "删除失败，请重试", "err");
          deleteTarget.value = null;
          await load();
        } finally { flags.pending -= 1; }
      }
      function setIntensity(item, event) {
        const value = Number(event.target.value);
        const [low, high] = state.options.intensity_lm;
        if (event.target.value === "" || !Number.isFinite(value) || value < low || value > high) {
          emit("toast", `亮度要在 ${low} 到 ${high} 流明之间`, "err");
          event.target.value = item.light.intensity_lm;
          return;
        }
        send(item, { light: { intensity_lm: value } });
      }
      function rename(item, event) {
        const name = event.target.value.trim();
        if (!name) { event.target.value = item.display_name; emit("toast", "名称不能为空", "err"); return; }
        if (name !== item.display_name) send(item, { display_name: name });
      }
      async function saveLimits() {
        flags.pending += 1;
        try {
          const res = await axios.put("/api/v2/scene-interactions/environment", {
            expected_revision: props.revision,
            expected_project_id: state.projectId || undefined,
            environment: { placed_light_limits: { max_lights: limitDraft.max_lights, max_shadowed: limitDraft.max_shadowed } },
          });
          state.limits = res.data.placed_light_limits;
          flags.limitsOpen = false;
          emit("limits-saved", res.data);
          emit("toast", "上限已保存", "ok");
        } catch (error) {
          const data = error.response?.data || {};
          const fields = (data.fields || []).map(item => item.message).join("；");
          emit("toast", error.response?.status === 409 ? "环境设置刚被别人修改过，请刷新页面后再改上限" : (fields || data.message || "上限保存失败"), "err");
        } finally { flags.pending -= 1; }
      }
      watch(() => flags.limitsOpen, open => { if (open) Object.assign(limitDraft, state.limits); });

      onMounted(async () => { await load(); timer = setInterval(poll, POLL_MS); });
      onBeforeUnmount(() => { if (timer) clearInterval(timer); });

      return {
        state, flags, limitDraft, folded, groups, busy, overLights, overShadows, limitsChanged, deleteTarget,
        typeLabel, groupHasEnabled, groupStateLabel, toggleGroup,
        load, send, switchAll, askDelete, closeDeleteModal, confirmDelete, setIntensity, rename, saveLimits,
      };
    },
  };
})(window);
