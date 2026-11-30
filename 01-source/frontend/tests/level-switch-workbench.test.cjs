// 4.7 NEW-14: 「关卡切换」页入口、分页白名单、组件模板、逐行保存与“应用到全部”。
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');

const root = path.join(__dirname, '..');
const read = name => fs.readFileSync(path.join(root, name), 'utf8');

// Both shells list 关卡切换 in the 场景交互 group, before 人物漫游.
for (const shell of ['nexus48.html', 'nexus.html']) {
    const html = read(shell);
    const levels = html.indexOf('/interaction?nexus=true&feature=levels');
    const roaming = html.indexOf('/interaction?nexus=true&feature=roaming');
    assert.ok(levels > 0, `${shell} lacks 关卡切换 menu`);
    assert.ok(levels < roaming, `${shell}: 关卡切换 must come before 人物漫游`);
}
const interaction = read('interaction.html');
assert.match(interaction, /\['roaming','routes','web','environment','levels'\]\.includes\(requestedFeature\)/);
assert.match(interaction, /<script src="\/scene_level_switch_workbench\.js"><\/script>/);
assert.match(interaction, /LevelSwitchWorkbench:window\.OntoTwinLevelSwitchWorkbench/);

const runtime = { console, window: {} };
vm.createContext(runtime);
vm.runInContext(read('vendor/vue-3.3.4.global.prod.js'), runtime);
runtime.Vue = runtime.Vue || runtime.window.Vue;
runtime.window.Vue = runtime.Vue;
vm.runInContext(`var Vue = this.Vue;`, runtime);
vm.runInContext(read('scene_level_switch_workbench.js').replace('})(window);', '})(this.window);'), runtime);
const component = runtime.window.OntoTwinLevelSwitchWorkbench;
assert.ok(component, 'component registered');
assert.doesNotMatch(component.template, /[\u{1F300}-\u{1FAFF}✅❌★]/u, 'no emoji');
assert.doesNotMatch(component.template, /\btitle="/, 'no native tooltips');
runtime.Vue.compile(component.template);

const fade = { mode: 'fade', duration_s: 0.5, show_progress: true };
const page = {
    project_id: 'p_factory', state: 'bound', ue_project_id: 'ueproj_standard', ue_project_name: 'OntoTwinStandardScenes',
    options: {
        modes: [['fade', '黑场', true], ['cover', '封面加载页', true], ['dissolve', '画面溶解', true],
            ['video', '过场视频', false], ['camera_dive', '镜头俯冲', false], ['fx', '特效过渡', false]]
            .map(([id, label, available]) => ({ id, label, available })),
        duration_s: [0.2, 3], default: fade,
    },
    rows: [
        { project_id: 'p_factory', project_name: '标准厂房示例', scene_id: 'standard.factory', level_name: 'Factory', is_current: true, access: 'edit', can_edit: true, revision: 2, transition: { mode: 'cover', duration_s: 1, show_progress: true } },
        { project_id: 'p_hall', project_name: '展厅示例', scene_id: 'standard.hall', level_name: 'Exhibition', is_current: false, access: 'edit', can_edit: true, revision: 0, transition: fade },
        { project_id: 'p_blank', project_name: '某某', scene_id: 'standard.blank', level_name: 'BlankSite', is_current: false, access: 'none', can_edit: false, revision: 0, transition: fade },
    ],
};
const calls = [];
runtime.axios = { get: async () => ({ data: JSON.parse(JSON.stringify(page)) }), put: async () => { throw new Error('unset'); } };
vm.runInContext('var axios = this.axios;', runtime);

(async () => {
    let exposed;
    const toasts = [];
    const scope = runtime.Vue.effectScope();
    scope.run(() => { exposed = component.setup({}, { emit: (name, ...args) => name === 'toast' && toasts.push(args) }); });
    await exposed.load();
    assert.equal(exposed.state.unbound, false);
    assert.equal(exposed.rows.length, 3);
    assert.equal(exposed.dirty.value, false);
    assert.equal(exposed.modeLabel('dissolve'), '画面溶解');

    // 应用到全部 copies the current row to every editable row, never the read-only one.
    exposed.applyToAll();
    assert.deepEqual(JSON.parse(JSON.stringify(exposed.rows[1].draft)), { mode: 'cover', duration_s: 1, show_progress: true });
    assert.deepEqual(JSON.parse(JSON.stringify(exposed.rows[2].draft)), fade);
    assert.equal(exposed.dirtyRows.value.length, 1);

    // Out-of-range duration blocks the save locally.
    exposed.rows[0].draft.duration_s = 5;
    await exposed.save();
    assert.equal(toasts.at(-1)[1], 'err');
    exposed.rows[0].draft.duration_s = 1.5;

    // Row-wise results: one saved, one conflict marked red with a refresh link.
    runtime.axios.put = async (url, body) => {
        calls.push(body);
        return { data: { results: [
            { project_id: 'p_factory', status: 'ok', revision: 3, transition: { mode: 'cover', duration_s: 1.5, show_progress: true } },
            { project_id: 'p_hall', status: 'conflict', revision: 4, transition: { mode: 'dissolve', duration_s: 2, show_progress: false }, message: '已被他人修改，请刷新' },
        ] } };
    };
    await exposed.save();
    assert.deepEqual(JSON.parse(JSON.stringify(calls[0].rows.map(row => [row.project_id, row.expected_revision]))),
        [['p_factory', 2], ['p_hall', 0]]);
    assert.equal(exposed.rows[0].revision, 3);
    assert.equal(exposed.rows[0].error, '');
    assert.equal(exposed.rows[1].error, '已被他人修改，请刷新');
    assert.equal(exposed.dirtyRows.value.length, 1, 'conflicting row keeps its draft');
    assert.match(toasts.at(-1)[0], /已保存 1 行，1 行没有保存/);
    exposed.refreshRow(exposed.rows[1]);
    assert.equal(exposed.rows[1].revision, 4);
    assert.equal(exposed.rows[1].draft.mode, 'dissolve');
    assert.equal(exposed.dirty.value, false);

    // Unbound current dataset: empty state.
    runtime.axios.get = async () => ({ data: { project_id: 'p_x', state: 'unbound', rows: [], options: page.options } });
    await exposed.load();
    assert.equal(exposed.state.unbound, true);
    scope.stop();
    console.log('PASS: 关卡切换 menu entries, feature whitelist, template compiles, apply-to-all, duration check, row-wise conflict, unbound empty state');
})().catch(error => { console.error(error); process.exit(1); });
