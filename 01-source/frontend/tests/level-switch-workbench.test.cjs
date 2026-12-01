// 4.7 NEW-14 / OPT-16: 「关卡切换」页入口、分页白名单、组件模板、逐行保存与“应用到全部”，
// 以及参与切换、显示名称、默认打开（再点取消、无权限整列置灰、只随默认改动一起提交）。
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
        { project_id: 'p_factory', project_name: '标准厂房示例', scene_id: 'standard.factory', level_name: 'Factory', is_current: true, access: 'edit', can_edit: true, revision: 2, transition: { mode: 'cover', duration_s: 1, show_progress: true }, participate: true, display_name: '', default_name: '标准厂房示例' },
        { project_id: 'p_hall', project_name: '展厅示例', scene_id: 'standard.hall', level_name: 'Exhibition', is_current: false, access: 'edit', can_edit: true, revision: 0, transition: fade, participate: true, display_name: '', default_name: '展厅示例' },
        { project_id: 'p_blank', project_name: '某某', scene_id: 'standard.blank', level_name: 'BlankSite', is_current: false, access: 'none', can_edit: false, revision: 0, transition: fade, participate: true, display_name: '空地', default_name: '某某' },
    ],
    default_project_id: '', default_locked: false,
};
const plain = value => JSON.parse(JSON.stringify(value));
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
    assert.deepEqual(plain(exposed.rows[1].draft.transition), { mode: 'cover', duration_s: 1, show_progress: true });
    assert.deepEqual(plain(exposed.rows[2].draft.transition), fade);
    assert.equal(exposed.shownName(exposed.rows[2]), '空地');
    assert.equal(exposed.dirtyRows.value.length, 1);

    // Out-of-range duration blocks the save locally.
    exposed.rows[0].draft.transition.duration_s = 5;
    await exposed.save();
    assert.equal(toasts.at(-1)[1], 'err');
    exposed.rows[0].draft.transition.duration_s = 1.5;

    // Row-wise results: one saved, one conflict marked red with a refresh link.
    runtime.axios.put = async (url, body) => {
        calls.push(body);
        return { data: { results: [
            { project_id: 'p_factory', status: 'ok', revision: 3, transition: { mode: 'cover', duration_s: 1.5, show_progress: true }, participate: true, display_name: '' },
            { project_id: 'p_hall', status: 'conflict', revision: 4, transition: { mode: 'dissolve', duration_s: 2, show_progress: false }, participate: true, display_name: '大厅', message: '已被他人修改，请刷新' },
        ] } };
    };
    await exposed.save();
    assert.deepEqual(plain(calls[0].rows.map(row => [row.project_id, row.expected_revision, row.participate, row.display_name])),
        [['p_factory', 2, true, ''], ['p_hall', 0, true, '']]);
    assert.equal(calls[0].default, undefined, 'default is only sent when it changed');
    assert.equal(exposed.rows[0].revision, 3);
    assert.equal(exposed.rows[0].error, '');
    assert.equal(exposed.rows[1].error, '已被他人修改，请刷新');
    assert.equal(exposed.dirtyRows.value.length, 1, 'conflicting row keeps its draft');
    assert.match(toasts.at(-1)[0], /已保存 1 行，1 行没有保存/);
    exposed.refreshRow(exposed.rows[1]);
    assert.equal(exposed.rows[1].revision, 4);
    assert.equal(exposed.rows[1].draft.transition.mode, 'dissolve');
    assert.equal(exposed.rows[1].draft.display_name, '大厅');
    assert.equal(exposed.dirty.value, false);

    // OPT-16 默认打开：点一下选中、再点取消；只读行和不参与的行不能选。
    assert.equal(exposed.canPickDefault(exposed.rows[2]), false);
    exposed.toggleDefault(exposed.rows[1]);
    assert.equal(exposed.state.draftDefault, 'p_hall');
    exposed.toggleDefault(exposed.rows[1]);
    assert.equal(exposed.state.draftDefault, '');
    exposed.toggleDefault(exposed.rows[1]);
    // Opting the default row out clears the default; its name is kept.
    exposed.rows[1].draft.participate = false;
    exposed.participationChanged(exposed.rows[1]);
    assert.equal(exposed.state.draftDefault, '');
    assert.equal(exposed.canPickDefault(exposed.rows[1]), false);
    assert.equal(exposed.rows[1].draft.display_name, '大厅');
    exposed.rows[1].draft.participate = true;
    exposed.rows[0].draft.display_name = '北京公司';
    exposed.toggleDefault(exposed.rows[0]);
    // 应用到全部 does not touch participate / name / default.
    exposed.applyToAll();
    assert.equal(exposed.rows[1].draft.display_name, '大厅');
    assert.equal(exposed.state.draftDefault, 'p_factory');
    runtime.axios.put = async (url, body) => {
        calls.push(body);
        return { data: { results: body.rows.map(row => ({ project_id: row.project_id, status: 'ok', revision: row.expected_revision + 1,
            transition: row.transition, participate: row.participate, display_name: row.display_name })),
            default: { status: 'ok', project_id: 'p_factory' } } };
    };
    await exposed.save();
    assert.deepEqual(plain(calls.at(-1).default), { project_id: 'p_factory' });
    assert.equal(calls.at(-1).rows[0].display_name, '北京公司');
    assert.equal(exposed.state.savedDefault, 'p_factory');
    assert.match(toasts.at(-1)[0], /下次启动 UE 程序时生效/);
    assert.equal(exposed.dirty.value, false);

    // Default refused by the server: the column locks and the old default comes back.
    exposed.toggleDefault(exposed.rows[1]);
    runtime.axios.put = async () => ({ data: { results: [], default: { status: 'forbidden', project_id: 'p_factory', message: '原默认关卡或新默认关卡所在的数据集你没有编辑权限' } } });
    await exposed.save();
    assert.equal(exposed.state.draftDefault, 'p_factory');
    assert.equal(exposed.state.defaultLocked, true);
    assert.equal(exposed.canPickDefault(exposed.rows[1]), false);
    assert.equal(toasts.at(-1)[1], 'err');

    // A locked column comes from the server too.
    runtime.axios.get = async () => ({ data: { ...plain(page), default_project_id: 'p_blank', default_locked: true } });
    await exposed.load();
    assert.equal(exposed.state.savedDefault, 'p_blank');
    assert.equal(exposed.canPickDefault(exposed.rows[0]), false);

    // Unbound current dataset: empty state.
    runtime.axios.get = async () => ({ data: { project_id: 'p_x', state: 'unbound', rows: [], options: page.options } });
    await exposed.load();
    assert.equal(exposed.state.unbound, true);
    scope.stop();
    console.log('PASS: 关卡切换 menu entries, feature whitelist, template compiles, apply-to-all, duration check, row-wise conflict, participate / name / default level, unbound empty state');
})().catch(error => { console.error(error); process.exit(1); });
