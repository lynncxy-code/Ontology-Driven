// 4.7 NEW-15 / NEW-17: 「环境」页入口、分页白名单、组件模板、运行汇总文案与天气。
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');

const root = path.join(__dirname, '..');
const read = name => fs.readFileSync(path.join(root, name), 'utf8');

// Both shells expose the menu entry; the workbench accepts the feature.
for (const shell of ['nexus48.html', 'nexus.html']) {
    assert.match(read(shell), /\/interaction\?nexus=true&feature=environment/, `${shell} lacks 环境 menu`);
}
const interaction = read('interaction.html');
assert.match(interaction, /\['roaming','routes','web','environment'(,'[a-z]+')*\]\.includes\(requestedFeature\)/);
assert.match(interaction, /<script src="\/scene_environment_workbench\.js"><\/script>/);
assert.match(interaction, /EnvironmentWorkbench:window\.OntoTwinEnvironmentWorkbench/);

const runtime = { console, window: {} };
vm.createContext(runtime);
vm.runInContext(read('vendor/vue-3.3.4.global.prod.js'), runtime);
runtime.Vue = runtime.Vue || runtime.window.Vue;
runtime.window.Vue = runtime.Vue;
vm.runInContext(`var Vue = this.Vue;`, runtime);
vm.runInContext(read('scene_placed_lights.js').replace('})(window);', '})(this.window);'), runtime);
vm.runInContext(read('scene_environment_workbench.js').replace('})(window);', '})(this.window);'), runtime);
const component = runtime.window.OntoTwinEnvironmentWorkbench;
const placedLightsComponent = runtime.window.OntoTwinPlacedLightsPanel;
assert.ok(component, 'component registered');
assert.ok(placedLightsComponent, 'placed lights component registered');
for (const tpl of [component.template, placedLightsComponent.template]) {
    assert.doesNotMatch(tpl, /[\u{1F300}-\u{1FAFF}✅❌]/u, 'no emoji');
    assert.doesNotMatch(tpl, /\btitle="/, 'no native tooltips');
    assert.doesNotMatch(tpl, /网页设定/, 'uses 后台设定 instead of 网页设定');
    runtime.Vue.compile(tpl); // throws on template syntax errors
}
const envCss = read('scene_environment_workbench.css');
assert.doesNotMatch(envCss, /inset 0 0 0 1px var\(--ink\)/, 'no heavy double black outline on active option');
assert.match(envCss, /\.env-global-grid/, 'global lighting and weather share top section grid');
// Top global grid places weather alongside global lighting above placed lights.
assert.ok(
    component.template.indexOf('aria-label="天气"') < component.template.indexOf('<placed-lights-panel'),
    'weather sits with global lighting above placed lights',
);
assert.doesNotMatch(component.template, /env-weather-note|晴天无需调节强度|全局环境（灯光与天气）|当前生效：/, 'no redundant explanatory hints in environment workbench');
assert.doesNotMatch(placedLightsComponent.template, /本组开|本组关|env-group-state|即时生效/, 'uses clean toggle switches without redundant state labels');
assert.match(placedLightsComponent.template, /role="switch"/, 'room and light toggles use accessible switch controls');
assert.match(placedLightsComponent.template, /env-light-del-icon[^>]*>×<\/button>/, 'row delete uses compact × icon button');
assert.match(placedLightsComponent.template, /移入回收站/, 'web placed lights panel supports deleting lights to trash with confirmation modal');

// Mount with a fake axios to check the multi-UE summary wording (D35).
const environment = {
    project_id: 'p1', revision: 3,
    // Each preset keeps its own adjustment; 'day' was tuned and saved earlier.
    lighting: {
        preset: 'level_default',
        adjustments: {
            level_default: { exposure_bias: 0, color_shift: 0, shadows: true },
            day: { exposure_bias: -0.9, color_shift: 0.2, shadows: true },
            dusk: { exposure_bias: 0, color_shift: 0, shadows: true },
            night: { exposure_bias: 0, color_shift: 0, shadows: true },
            showcase: { exposure_bias: 0, color_shift: 0, shadows: true },
        },
    },
    options: {
        presets: [['level_default', '关卡原样'], ['day', '白天'], ['dusk', '黄昏'], ['night', '夜晚'], ['showcase', '展示']]
            .map(([id, label]) => ({ id, label })),
        exposure_bias: [-2, 2], color_shift: [-1, 1],
    },
    runtime: {
        online_count: 2, temporary_count: 1, baked_lighting: true,
        clients: [
            { run_id: 'a', reports_environment: true, lighting_preset: 'level_default', temporary: false, baked_lighting: false, environment_revision: 3, missing_targets: [] },
            { run_id: 'b', reports_environment: true, lighting_preset: 'night', web_preset: 'level_default', temporary: true, baked_lighting: true, environment_revision: 3, missing_targets: ['fog'] },
        ],
    },
};
runtime.document = { hidden: false };
runtime.axios = { get: async () => ({ data: environment }), put: async () => { throw new Error('not used'); } };
runtime.setInterval = () => 1;
runtime.clearInterval = () => {};
vm.runInContext('var axios = this.axios; var document = this.document; var setInterval = this.setInterval; var clearInterval = this.clearInterval;', runtime);

(async () => {
    let exposed;
    // Without a DOM, drive setup directly inside an effect scope; lifecycle
    // hooks do not fire here, so load() is called explicitly.
    const scope = runtime.Vue.effectScope();
    scope.run(() => { exposed = component.setup({}, { emit: () => {} }); });
    await exposed.load();
    assert.equal(exposed.summaryText.value, '2 台 UE 在线，其中 1 台临时切到了夜晚。');
    assert.equal(exposed.clientLine(environment.runtime.clients[1]), '当前：夜晚（临时切换，后台设定为：关卡原样）');
    assert.equal(exposed.clientLine(environment.runtime.clients[0]), '当前：关卡原样，与后台设定一致');
    assert.equal(exposed.dirty.value, false);
    // Switching preset shows that preset's own values, not the previous slider position.
    assert.equal(exposed.current.value.exposure_bias, 0);
    exposed.draft.preset = 'day';
    assert.equal(exposed.current.value.exposure_bias, -0.9);
    assert.equal(exposed.presetTuned('day'), true);
    assert.equal(exposed.presetUnsaved('day'), false);
    assert.equal(exposed.dirtyText.value, '未保存：方案改为「白天」');
    exposed.draft.preset = 'night';
    assert.equal(exposed.current.value.exposure_bias, 0);
    exposed.current.value.exposure_bias = 0.5;
    assert.equal(exposed.presetUnsaved('night'), true);
    assert.equal(exposed.presetUnsaved('day'), false);
    assert.equal(exposed.dirtyText.value, '未保存：方案改为「夜晚」，「夜晚」的参数');
    exposed.draft.preset = 'day';
    assert.equal(exposed.current.value.exposure_bias, -0.9, 'day keeps its own value');
    exposed.draft.preset = 'night';
    assert.equal(exposed.current.value.exposure_bias, 0.5, 'night keeps the unsaved tuning');
    exposed.resetCurrent();
    assert.equal(exposed.presetUnsaved('night'), false);
    exposed.draft.preset = 'level_default';
    assert.equal(exposed.dirty.value, false);
    exposed.draft.preset = 'night';
    assert.equal(exposed.dirty.value, true);
    // 恢复关卡原样 clears every preset, including the saved 'day' tuning, so it is a change to save.
    exposed.resetDraft();
    assert.equal(exposed.isDefault.value, true);
    assert.equal(exposed.dirty.value, true);
    assert.equal(exposed.dirtyText.value, '未保存：「白天」的参数');
    // Summary must agree with the per-UE lines: an old plugin or a UE still applying is not "using the web".
    exposed.state.runtime = { online_count: 2, temporary_count: 0, baked_lighting: false, clients: [
        { run_id: 'a', reports_environment: false, temporary: false, missing_targets: [] },
        { run_id: 'b', reports_environment: true, lighting_preset: 'level_default', temporary: false, environment_revision: 2, missing_targets: [] },
    ] };
    assert.equal(exposed.summaryText.value, '2 台 UE 在线，其中 1 台正在应用最新设定，1 台插件较旧，没有回报灯光。');
    assert.equal(exposed.ueDot.value, 'dot-warn');

    // Dataset switched before saving: the old draft must not be written into the new dataset.
    let puts = 0;
    exposed.draft.preset = 'night';
    runtime.axios.put = async () => { puts += 1; const e = new Error('409'); e.response = { status: 409, data: { error: 'project changed' } }; throw e; };
    runtime.axios.get = async () => ({ data: { ...environment, project_id: 'p2', revision: 0,
        lighting: { preset: 'level_default', adjustments: {} } } });
    await exposed.save();
    assert.equal(puts, 1, 'no automatic retry');
    assert.equal(exposed.state.projectId, 'p2');
    assert.equal(exposed.draft.preset, 'level_default', 'draft replaced by the new dataset');
    assert.equal(exposed.dirty.value, false);
    scope.stop();

    // ---- NEW-17 weather ----
    const weatherScope = runtime.Vue.effectScope();
    let w;
    const saves = [];
    const weatherEnv = { ...environment, project_id: 'p1', revision: 3, weather: { type: 'rain', intensity: 'heavy' },
        runtime: { online_count: 0, temporary_count: 0, baked_lighting: false, weather: { state: 'unknown' }, clients: [] } };
    runtime.axios.get = async () => ({ data: weatherEnv });
    runtime.axios.put = async (url, body) => { saves.push(body); return { data: { ...weatherEnv, revision: 4,
        lighting: body.environment.lighting, weather: body.environment.weather } }; };
    weatherScope.run(() => { w = component.setup({}, { emit: () => {} }); });
    await w.load();
    assert.equal(w.weather.type, 'rain');
    assert.equal(w.weatherGray.value, false, 'no UE online: cannot tell, stays selectable');
    assert.equal(w.strengthEnabled.value, true);
    assert.equal(w.intensityActive('heavy'), true);
    w.weather.type = 'clear';
    assert.equal(w.strengthEnabled.value, false, 'clear has no strength');
    assert.equal(w.intensityActive('heavy'), false);
    assert.equal(w.dirtyText.value, '未保存：天气改为「晴」');
    w.weather.type = 'snow'; w.weather.intensity = 'light';
    assert.equal(w.dirtyText.value, '未保存：天气改为「雪 · 小」');
    await w.save();
    assert.deepEqual(JSON.parse(JSON.stringify(saves[0].environment.weather)), { type: 'snow', intensity: 'light' });
    assert.ok(saves[0].environment.lighting, 'lighting saved together');
    assert.equal(w.dirty.value, false);
    // 恢复关卡原样 = lighting neutral + clear weather.
    w.resetDraft();
    assert.equal(w.weather.type, 'clear');
    assert.equal(w.isDefault.value, true);
    // Every online UE says "no weather plugin": gray.
    w.state.runtime = { online_count: 1, temporary_count: 0, baked_lighting: false,
        weather: { state: 'none', reporting_count: 1, available_count: 0 },
        clients: [{ run_id: 'a', reports_environment: true, lighting_preset: 'level_default', temporary: false,
            environment_revision: 4, missing_targets: [], weather_available: false, weather_type: 'clear', weather_intensity: 'medium' }] };
    assert.equal(w.weatherGray.value, true);
    assert.equal(w.strengthEnabled.value, false);
    assert.equal(w.clientLine(w.state.runtime.clients[0]), '当前：关卡原样，与后台设定一致；未安装天气插件');
    // Two UEs, one with the plugin and temporarily on heavy snow.
    w.state.runtime = { online_count: 2, temporary_count: 1, baked_lighting: false,
        weather: { state: 'some', reporting_count: 2, available_count: 1 },
        clients: [
            { run_id: 'a', reports_environment: true, lighting_preset: 'level_default', temporary: false,
                environment_revision: 4, missing_targets: [], weather_available: false },
            { run_id: 'b', reports_environment: true, lighting_preset: 'level_default', temporary: false,
                environment_revision: 4, missing_targets: [], weather_available: true, weather_type: 'snow',
                weather_intensity: 'heavy', weather_temporary: true },
        ] };
    assert.equal(w.weatherGray.value, false);
    assert.equal(w.weatherPartial.value, '1 台 UE 未安装天气插件');
    assert.equal(w.summaryText.value, '2 台 UE 在线，其中 1 台临时切到了雪 · 大。');
    assert.equal(w.clientLine(w.state.runtime.clients[1]), '当前：关卡原样，与后台设定一致；天气临时：雪 · 大');
    assert.equal(w.clientDot(w.state.runtime.clients[1]), 'dot-warn', 'weather temporary shows warning dot');
    // Returning from rain/heavy to clear when saved is already clear/medium is not dirty.
    w.state.savedWeather = { type: 'clear', intensity: 'medium' };
    w.state.saved = JSON.parse(JSON.stringify(w.draft));
    w.weather.type = 'rain'; w.weather.intensity = 'heavy';
    assert.equal(w.dirty.value, true);
    w.weather.type = 'clear';
    assert.equal(w.dirty.value, false, 'clear ignores intensity when checking dirty');
    weatherScope.stop();
    console.log('PASS: environment menu entries, feature whitelist, template compiles, multi-UE summary wording, per-preset adjustments, dirty tracking, summary consistency, dataset switch on save, weather selection/strength/gray/summary');
})().catch(error => { console.error(error); process.exit(1); });
