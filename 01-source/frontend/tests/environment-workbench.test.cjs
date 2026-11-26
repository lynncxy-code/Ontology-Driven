// 4.7 NEW-15: 「环境」页入口、分页白名单、组件模板与运行汇总文案。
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
assert.match(interaction, /\['roaming','routes','web','environment'\]\.includes\(requestedFeature\)/);
assert.match(interaction, /<script src="\/scene_environment_workbench\.js"><\/script>/);
assert.match(interaction, /EnvironmentWorkbench:window\.OntoTwinEnvironmentWorkbench/);

const runtime = { console, window: {} };
vm.createContext(runtime);
vm.runInContext(read('vendor/vue-3.3.4.global.prod.js'), runtime);
runtime.Vue = runtime.Vue || runtime.window.Vue;
runtime.window.Vue = runtime.Vue;
vm.runInContext(`var Vue = this.Vue;`, runtime);
vm.runInContext(read('scene_environment_workbench.js').replace('})(window);', '})(this.window);'), runtime);
const component = runtime.window.OntoTwinEnvironmentWorkbench;
assert.ok(component, 'component registered');
assert.doesNotMatch(component.template, /[\u{1F300}-\u{1FAFF}✅❌]/u, 'no emoji');
assert.doesNotMatch(component.template, /\btitle="/, 'no native tooltips');
runtime.Vue.compile(component.template); // throws on template syntax errors

// Mount with a fake axios to check the multi-UE summary wording (D35).
const environment = {
    project_id: 'p1', revision: 3,
    lighting: { preset: 'level_default', exposure_bias: 0, color_shift: 0, shadows: true },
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
    assert.equal(exposed.clientLine(environment.runtime.clients[1]), '当前：夜晚（临时切换，网页设定为：关卡原样）');
    assert.equal(exposed.clientLine(environment.runtime.clients[0]), '当前：关卡原样，与网页设定一致');
    assert.equal(exposed.dirty.value, false);
    exposed.draft.preset = 'night';
    assert.equal(exposed.dirty.value, true);
    exposed.resetDraft();
    assert.equal(exposed.dirty.value, false);
    assert.equal(exposed.isDefault.value, true);
    scope.stop();
    console.log('PASS: environment menu entries, feature whitelist, template compiles, multi-UE summary wording, dirty tracking');
})().catch(error => { console.error(error); process.exit(1); });
