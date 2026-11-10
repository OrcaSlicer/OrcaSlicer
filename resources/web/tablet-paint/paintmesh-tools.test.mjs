import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const moduleAt=async path=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(new URL(path,import.meta.url),'utf8')).toString('base64'));
const {connectedRegion}=await moduleAt('./paintmesh-tools.js');
const {parseTree,leaves,encodeTree}=await moduleAt('./paint-model.js');
const face=(v,state=0)=>({v,state});
const color=node=>node.state;
test('Over-detailed fills fail before allocating adjacency',()=>{
    assert.throws(()=>connectedRegion(new Array(250001),null,color),/too detailed/);
});
test('Connected fill stops at painted boundaries and disconnected surfaces',()=>{
    const a=face([[0,0,0],[2,0,0],[0,2,0]]),b=face([[2,0,0],[2,2,0],[0,2,0]]),c=face([[2,0,0],[4,0,0],[2,2,0]],2),d=face([[8,0,0],[9,0,0],[8,1,0]]);
    assert.deepEqual(new Set(connectedRegion([a,b,c,d],a,color)),new Set([a,b]));
});
test('Fill can stop at a corner or include it when explicitly requested',()=>{
    const a=face([[0,0,0],[2,0,0],[0,2,0]]),b=face([[2,0,0],[0,0,0],[0,0,2]]);
    assert.equal(connectedRegion([a,b],a,color,45).length,1);
    assert.equal(connectedRegion([a,b],a,color,90).length,2);
});
test('Midpoint T-joints connect fine paint to a coarse neighboring triangle',()=>{
    const a=face([[0,0,0],[2,0,0],[0,2,0]]),b=face([[2,0,0],[2,2,0],[1,1,0]]),c=face([[2,2,0],[0,2,0],[1,1,0]]);
    assert.equal(connectedRegion([a,b,c],a,color).length,3);
});
test('Fill keeps native irregular splits and supports filament 32',()=>{
    const root=parseTree('100',[[0,0,0],[2,0,0],[0,2,0]]),facets=[];
    leaves(root,node=>facets.push(node));
    connectedRegion(facets,facets[0],color).forEach(node=>node.state=32);
    assert.equal(encodeTree(root),'cfe');
    assert.equal(root.count,1);
    assert.equal(root.children.length,2);
});
test('Equal painted colors do not cross a non-manifold edge',()=>{
    const a=face([[0,0,0],[2,0,0],[0,2,0]]),b=face([[2,0,0],[0,0,0],[0,-2,0]]),c=face([[2,0,0],[0,0,0],[2,-2,0]]);
    assert.equal(connectedRegion([a,b,c],a,color,90).length,1);
});
