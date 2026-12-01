const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');

const html = fs.readFileSync(path.join(__dirname, '../interaction.html'), 'utf8');

// 1. Validate all inline scripts parse cleanly
for (const script of html.matchAll(/<script\b[^>]*>([\s\S]*?)<\/script>/g)) {
    if (script[1].trim()) new vm.Script(script[1]);
}

// 2. Verify BUG-36 anchor-spawn UI & validation hooks exist for projects without published frames
assert.match(html, /const anchorSpawnFallback=computed\(\(\)=>Boolean\(manualSpawnRequired\.value&&!roamingFrames\.value\.length\)\)/);
assert.match(html, /v-else-if="anchorSpawnFallback"/);
assert.match(html, /<label class="label">UE 出生锚点<\/label>/);
assert.match(html, /@change="roamingAnchorChanged"/);
assert.match(html, /if\(anchorSpawnFallback\.value\)\{\s*if\(item\.spawn\?\.mode!=='ue_anchor'\|\|!item\.spawn\.anchor_id\)errors\.push\('请选择 UE 出生锚点'\)/);
assert.match(html, /if\(state==='not_required'\)return '无需底图'/);

// 3. Compile the full interaction.html Vue template and render the anchor-fallback block
const decodeEntities = text => text.replace(
    /&(lt|gt|amp|quot|apos|#39);/g,
    (_, name) => ({ lt: '<', gt: '>', amp: '&', quot: '"', apos: "'", '#39': "'" })[name],
);
const runtime = { console };
vm.createContext(runtime);
vm.runInContext(fs.readFileSync(path.join(__dirname, '../vendor/vue-3.3.4.global.prod.js'), 'utf8'), runtime);
const appStart = html.indexOf('<div id="app"');
const scriptStart = html.indexOf('<script>', appStart);
assert.ok(appStart >= 0 && scriptStart > appStart, 'Expected #app root in interaction.html');
const fullCompiled = runtime.Vue.compile(html.slice(appStart, scriptStart), { decodeEntities });
assert.equal(typeof fullCompiled, 'function');

const blockMatch = html.match(/<div v-if="manualSpawnRequired && anchorSpawnFallback"[\s\S]*?<button[^>]*>去发布空间底图<\/button>\s*<\/div>/);
assert.ok(blockMatch, 'Expected anchorSpawnFallback selector block in interaction.html');
const compiled = runtime.Vue.compile(blockMatch[0], { decodeEntities });
assert.equal(typeof compiled, 'function');
const vnode = compiled({
    manualSpawnRequired: true,
    anchorSpawnFallback: true,
    roaming: {
        draft: { spawn: { mode: 'ue_anchor', anchor_id: 'spawn.character.default' } },
        catalog: { spawn_anchors: [{ id: 'spawn.character.default', display_name: '默认出生锚点' }] },
    },
    roamingAnchorChanged() {},
    goCoordinateWorkbench() {},
}, []);
assert.equal(vnode.type, 'div');

console.log('PASS: BUG-36 no-frame UE anchor roaming UI, validation, and Vue template compile');
