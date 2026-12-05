import test from 'node:test';
import assert from 'node:assert/strict';
import {PorcaPaintBridge, PorcaConnection} from './porca-session.js';
import {parseTree, encodeTree, splitVertices, rayTriangle} from './paint-model.js';
const triangle = [[0,0,0],[20,0,0],[0,20,0]];
const scene = (trees = ['0'], options = {}) => ({version:1, object:7, name:'Model', theme:'light', colors:Array.from({length:32}, (_,i) => '#'+(i*312427).toString(16).padStart(6,'0')), parts:[{id:42,base:2,vertices:structuredClone(triangle),faces:trees.map(() => [0,1,2]),trees,...options}]});
const initial = bridge => (mesh, tri) => ({kind:'whole', slot:bridge.parts[mesh].mapping[tri].state || bridge.base(mesh)});
const leaf = slot => ({kind:'leaf',slot});
const split = (...children) => ({kind:'split',children});
const payload = (bridge, read = initial(bridge)) => JSON.parse(bridge.payload(read));

test('All 32 filaments and every native split orientation survive opening and Apply without edits', () => {
    const streams = Array.from({length:33},(_,state) => encodeTree({state}));
    for (const code of [1,5,9,2,6,10,3]) streams.push(code.toString(16) + ['4','8','c0','c1'].slice(0,(code&3)+1).reverse().join(''));
    // Redundant but valid subdivision must survive untouched too.
    streams.push('34444', '30004');
    const s = scene(streams), bridge = new PorcaPaintBridge(s);
    assert.deepEqual(payload(bridge).parts[0],{id:42,trees:streams});
    assert.equal(bridge.meshes[0].paintRaw[32],'EFC');
});

test('Editing one existing leaf keeps other faces and split sides intact', () => {
    const bridge = new PorcaPaintBridge(scene(['984','30004']));
    const read = initial(bridge), changed=1;
    const result = payload(bridge,(mesh,tri) => tri === changed ? {kind:'whole',slot:32} : read(mesh,tri));
    const before=parseTree('984',triangle), after=parseTree(result.parts[0].trees[0],triangle);
    assert.equal(after.count,before.count);assert.equal(after.side,before.side);
    assert.equal(result.parts[0].trees[1],'30004');
    assert.deepEqual(after.children[0].v,before.children[0].v);
});

test('Native partial split paint can receive new fine PaintMesh strokes without replacing original facets', () => {
    const bridge = new PorcaPaintBridge(scene(['984']));
    const read=initial(bridge), paint={kind:'adaptive',tree:split(leaf(1),leaf(2),leaf(31),leaf(32))};
    const result=payload(bridge,(mesh,tri) => tri === 0 ? paint : read(mesh,tri));
    const root=parseTree(result.parts[0].trees[0],triangle);
    assert.equal(root.count,1); assert.equal(root.children[0].count,3);
    assert.equal(root.children[1].state,read(0,1).slot);
});

function collectAdaptive(tree, vertices, out=[]) {
    if(tree.kind==='leaf') out.push({vertices,state:tree.slot});
    else splitVertices(vertices,3).forEach((v,i) => collectAdaptive(tree.children[i],v,out));
    return out;
}
function collectNative(node,out=[]) {
    if(node.children) node.children.forEach(n=>collectNative(n,out));
    else out.push({vertices:node.v,state:node.state});
    return out;
}
for (const normalSign of [1,-1]) test(`Nested asymmetric brush details stay on the same physical surface (normal ${normalSign})`, () => {
    const bridge=new PorcaPaintBridge(scene(['0'],{normalSign}));
    const paint=split(split(leaf(3),leaf(4),leaf(5),leaf(6)), split(leaf(7),leaf(8),leaf(9),leaf(10)), split(leaf(11),leaf(12),leaf(13),leaf(14)),split(leaf(15),leaf(16),leaf(31),leaf(32)));
    const mesh=bridge.meshes[0], vertices=Array.from(mesh.indices, i=>Array.from(mesh.positions.slice(i*3,i*3+3)));
    const native=collectNative(parseTree(payload(bridge,()=>({kind:'adaptive',tree:paint})).parts[0].trees[0],triangle));
    for (const expected of collectAdaptive(paint,vertices)) {
        const center=[0,1,2].map(k=>expected.vertices.reduce((sum,v)=>sum+v[k],0)/3);
        const hit=native.filter(n=>rayTriangle([center[0],center[1],10],[0,0,-1],n.vertices)!==null);
        assert.equal(hit.length,1); assert.equal(hit[0].state,expected.state);
    }
});

test('Erase resolves the native base per part, including inside adaptive strokes', () => {
    const s=scene(['4']);s.parts.push({...s.parts[0],id:43,base:32});
    const bridge=new PorcaPaintBridge(s);
    assert.deepEqual(bridge.resolveBase(1,null),{kind:'whole',slot:32});
    assert.deepEqual(bridge.resolveBase(0,{kind:'adaptive',tree:split(leaf(0),leaf(1),leaf(2),leaf(0))}).tree.children.map(n=>n.slot),[2,1,2,2]);
});

test('Existing subdivision depth limits new strokes instead of silently simplifying them', () => {
    let root={state:1};for(let i=0;i<16;i++) root={count:1,side:0,children:[root,{state:2}]};
    const bridge=new PorcaPaintBridge(scene([encodeTree(root)]));
    assert.equal(bridge.maxDepth(0,0),0);
    const read=initial(bridge);
    assert.throws(()=>bridge.payload((mesh,tri)=>tri===0 ? {kind:'adaptive',tree:split(leaf(1),leaf(2),leaf(3),leaf(4))} : read(mesh,tri)), /too detailed/);
});

test('Invalid palettes, duplicate parts, bad geometry and out-of-range paint are rejected', () => {
    for(const mutate of [s=>s.colors.push('#ffffff'),s=>s.parts.push(s.parts[0]),s=>s.parts[0].faces[0][0]=99,s=>s.parts[0].vertices[0][0]=Infinity,s=>s.parts[0].trees[0]='f']) {
        const s=scene();mutate(s);assert.throws(()=>new PorcaPaintBridge(s));
    }
    const bridge=new PorcaPaintBridge(scene());
    assert.throws(()=>bridge.payload(()=>({kind:'whole',slot:33})),/unavailable/);
});

test('Recovery geometry must match the exact session mesh, including triangle order', () => {
    const bridge=new PorcaPaintBridge(scene(['30004']));
    const document={meshes:bridge.meshes.map(m=>({...m, positions:m.positions.slice(),indices:m.indices.slice()}))};
    assert.equal(bridge.matches(document),true);
    document.meshes[0].indices.reverse();assert.equal(bridge.matches(document),false);
});

test('Apply sends JSON only to its paired origin and preserves the exact body on retry', async () => {
    const calls=[];
    const connection=new PorcaConnection(new URL('http://127.0.0.1:12345/session/'),async function(url,options) {
        assert.equal(this,globalThis);
        calls.push({url:String(url),options});return {ok:true,json:async()=>({state:'applied'})};
    });
    const body=new PorcaPaintBridge(scene()).payload(()=>({kind:'whole',slot:2}));
    await connection.submit(body);await connection.submit(body);
    assert.equal(calls[0].url,'http://127.0.0.1:12345/session/apply');
    assert.equal(calls[0].options.headers['Content-Type'],'application/json');
    assert.equal(calls[0].options.body,calls[1].options.body);
});

test('The bundled PaintMesh encoder reads and writes every native filament, including continuation nibbles', async () => {
    const {encodeWholeTriangle,encodeAdaptivePaint,decodePaintColor}=await import('./vendor/paintmesh/core/threemf/paint.ts');
    for(let state=0;state<=32;state++) {
        const expected=encodeTree({state}).split('').reverse().join('').toUpperCase();
        if(state) assert.equal(encodeWholeTriangle(state),expected);
        assert.equal(encodeAdaptivePaint(leaf(state)),expected);
        assert.deepEqual(decodePaintColor(expected),{kind:'whole',slot:state});
    }
    const tree=split(leaf(1),leaf(18),leaf(31),leaf(32));
    assert.deepEqual(decodePaintColor(encodeAdaptivePaint(tree)),{kind:'adaptive',tree});
});
