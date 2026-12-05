import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const source=readFileSync(new URL('./paint-model.js',import.meta.url),'utf8');
const {parseTree,encodeTree,leaves,splitVertices,PaintModel,pick,paint,distanceSquared}=await import('data:text/javascript;base64,'+Buffer.from(source).toString('base64'));
const triangle=[[0,0,0],[20,0,0],[0,20,0]];
const scene=()=>({version:1,colors:['#ff0000','#00ff00'],parts:[{id:42,base:1,vertices:triangle,faces:[[0,1,2]],trees:['0']}]});
test('Every filament, including the extended native encoding, round trips',()=>{
    for(let state=0;state<=32;state++){
        const text=encodeTree({state});assert.equal(parseTree(text,triangle).state,state);
        const tree='3000'+text;assert.equal(encodeTree(parseTree(tree,triangle)),state===0?'0':tree);
    }
});
test('Every native split orientation keeps reversed child ordering',()=>{
    for(const code of [1,5,9,2,6,10,3]){
        const count=code&3,side=code>>2,text=code.toString(16)+'0'.repeat(count)+'4',tree=parseTree(text,triangle);
        assert.equal(encodeTree(tree),text);assert.deepEqual(tree.children[0].v,splitVertices(triangle,count,side)[0]);assert.equal(tree.children[0].state,1);
    }
    assert.deepEqual(splitVertices(triangle,3)[0],[[0,0,0],[10,0,0],[0,10,0]]);
});
test('Malformed, truncated, oversized and out-of-palette trees fail closed',()=>{
    for(const text of ['', 'g','3','30000f','c','cf','cff','d00','70000','400'])assert.throws(()=>parseTree(text,triangle));
    assert.throws(()=>parseTree('8',triangle,1));assert.throws(()=>parseTree('3000'.repeat(18)+'4',triangle));
    assert.throws(()=>parseTree('30004',triangle,2,{left:4}));
});
test('A fine brush subdivides the middle of a large triangle',()=>{
    const model=new PaintModel(scene());assert.equal(distanceSquared([5,5,0],triangle),0);
    assert.equal(model.dab([5,5,0],1,2,[0,0,1]),true);
    const hit=pick(model.bvh,[5,5,10],[0,0,-1]);assert.equal(hit.node.state,2);
    assert.equal(pick(model.bvh,[1,1,10],[0,0,-1]).node.state,0);
    const saved=model.snapshot();assert.ok(saved[0].trees[0].startsWith('3'));
    model.restore(saved);assert.equal(pick(model.bvh,[5,5,10],[0,0,-1]).node.state,2);
});
test('Brushes do not paint backwards-facing triangles',()=>{
    const model=new PaintModel(scene());assert.equal(model.dab([5,5,0],1,2,[0,0,-1]),false);assert.equal(model.snapshot()[0].trees[0],'0');
});
test('Erase restores the model default without changing distant paint',()=>{
    const model=new PaintModel(scene());model.dab([5,5,0],2,2,[0,0,1]);model.dab([5,5,0],.5,0,[0,0,1]);
    assert.equal(pick(model.bvh,[5,5,10],[0,0,-1]).node.state,0);assert.equal(pick(model.bvh,[6,5,10],[0,0,-1]).node.state,2);
});
test('Undo and redo snapshots recover existing detailed paint exactly',()=>{
    const s=scene();s.parts[0].trees=['30004'];const model=new PaintModel(s),before=model.snapshot();model.dab([5,5,0],2,2,[0,0,1]);const after=model.snapshot();
    model.restore(before);assert.deepEqual(model.snapshot(),before);model.restore(after);assert.deepEqual(model.snapshot(),after);
});
test('Fill part changes only the chosen part',()=>{
    const s=scene();s.parts.push({...s.parts[0],id:43});const model=new PaintModel(s);model.fillPart(0,2);assert.deepEqual(model.snapshot(),[{id:42,trees:['8']},{id:43,trees:['0']}]);
});
test('Drafts cannot replace a different part',()=>{
    const model=new PaintModel(scene());assert.throws(()=>model.restore([{id:99,trees:['8']}]));
});
test('Exhausted subdivision budgets throw instead of silently losing detail',()=>{
    const root=parseTree('0',triangle);assert.throws(()=>paint(root,[5,5,0],1,2,[0,0,1],{left:0}));assert.equal(encodeTree(root),'0');
});
