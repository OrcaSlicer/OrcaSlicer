// Native TriangleSelector trees: child order and midpoint splits match perform_split().
export const add = (a,b) => a.map((x,i)=>x+b[i]);
export const sub = (a,b) => a.map((x,i)=>x-b[i]);
export const mul = (a,s) => a.map(x=>x*s);
export const dot = (a,b) => a.reduce((s,x,i)=>s+x*b[i],0);
export const cross = (a,b) => [a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]];
export const norm = a => mul(a,1/(Math.hypot(...a)||1));
const mid = (a,b) => a.map((x,i)=>Math.fround((Math.fround(x)+Math.fround(b[i]))/2));
export function splitVertices(v, count, side=0) {
    const [a,b,c] = [v[side],v[(side+1)%3],v[(side+2)%3]];
    if(count===1) { const m=mid(b,c); return [[a,b,m],[m,c,a]]; }
    if(count===2) { const ab=mid(a,b),ca=mid(c,a); return [[a,ab,ca],[ab,b,ca],[b,c,ca]]; }
    const ab=mid(a,b),bc=mid(b,c),ca=mid(c,a);
    return [[a,ab,ca],[ab,b,bc],[bc,c,ca],[ab,bc,ca]];
}
export function parseTree(text,v,colors=32,budget={left:1000000}) {
    let pos=0;
    const nibble=()=>{
        if(pos>=text.length || !/^[0-9a-f]$/.test(text[pos])) throw Error('Invalid painting data.');
        return parseInt(text[pos++],16);
    };
    function read(vertices,depth) {
        if(depth>16 || --budget.left<0) throw Error('This painting is too detailed.');
        const code=nibble(), count=code&3, side=code>>2;
        const node={v:vertices,depth};
        if(count) {
            if(side>2 || (count===3 && side!==0)) throw Error('Invalid triangle split.');
            node.count=count; node.side=side;
            const vs=splitVertices(vertices,count,side);
            node.children=new Array(count+1);
            for(let i=count;i>=0;--i) node.children[i]=read(vs[i],depth+1);
        } else {
            node.state=side;
            if(side===3) { const extra=nibble(); node.state=extra===15 ? 18+nibble() : 3+extra; }
            if(node.state>colors) throw Error('A filament color is unavailable.');
        }
        return node;
    }
    const result=read(v,0);
    if(pos!==text.length) throw Error('Unexpected painting data.');
    return result;
}
export function encodeTree(node) {
    if(node.children) {
        const children=node.children.map(encodeTree);
        if(children.every(s=>s===children[0]) && !(parseInt(children[0][0],16)&3)) return children[0];
        return (node.count+4*node.side).toString(16)+children.reverse().join('');
    }
    const s=node.state;
    return s<3 ? (s*4).toString(16) : s<18 ? 'c'+(s-3).toString(16) : 'cf'+(s-18).toString(16);
}
export function leaves(node,fn) { if(node.children) node.children.forEach(c=>leaves(c,fn)); else fn(node); }
export function rayTriangle(origin,dir,v) {
    const e1=sub(v[1],v[0]),e2=sub(v[2],v[0]),p=cross(dir,e2),det=dot(e1,p);
    if(Math.abs(det)<1e-10) return null;
    const t=sub(origin,v[0]),u=dot(t,p)/det;
    if(u<0||u>1) return null;
    const q=cross(t,e1),w=dot(dir,q)/det;
    if(w<0||u+w>1) return null;
    const distance=dot(e2,q)/det;
    return distance>0 ? distance : null;
}
// Closest point on a triangle (including edges): small strokes must reach the middle of large facets.
export function distanceSquared(p,v) {
    const [a,b,c]=v, ab=sub(b,a),ac=sub(c,a),ap=sub(p,a);
    const d1=dot(ab,ap),d2=dot(ac,ap);
    if(d1<=0&&d2<=0) return dot(ap,ap);
    const bp=sub(p,b),d3=dot(ab,bp),d4=dot(ac,bp);
    if(d3>=0&&d4<=d3) return dot(bp,bp);
    const vc=d1*d4-d3*d2;
    if(vc<=0&&d1>=0&&d3<=0) {const d=sub(p,add(a,mul(ab,d1/(d1-d3))));return dot(d,d);}
    const cp=sub(p,c),d5=dot(ab,cp),d6=dot(ac,cp);
    if(d6>=0&&d5<=d6) return dot(cp,cp);
    const vb=d5*d2-d1*d6;
    if(vb<=0&&d2>=0&&d6<=0) {const d=sub(p,add(a,mul(ac,d2/(d2-d6))));return dot(d,d);}
    const va=d3*d6-d5*d4;
    if(va<=0&&(d4-d3)>=0&&(d5-d6)>=0) {const d=sub(p,add(b,mul(sub(c,b),(d4-d3)/((d4-d3)+(d5-d6)))));return dot(d,d);}
    const d=sub(p,add(a,add(mul(ab,vb/(va+vb+vc)),mul(ac,vc/(va+vb+vc)))));
    return dot(d,d);
}
const bounds=nodes=>{
    const min=[Infinity,Infinity,Infinity],max=[-Infinity,-Infinity,-Infinity];
    nodes.forEach(n=>n.v.forEach(v=>v.forEach((x,k)=>{min[k]=Math.min(min[k],x);max[k]=Math.max(max[k],x);})));return {min,max};
};
export function buildBVH(nodes) {
    const box=bounds(nodes);
    if(nodes.length<=12) return {...box,nodes};
    const spans=sub(box.max,box.min),axis=spans.indexOf(Math.max(...spans));
    nodes.sort((a,b)=>a.v.reduce((s,v)=>s+v[axis],0)-b.v.reduce((s,v)=>s+v[axis],0));
    const half=nodes.length>>1;
    return {...box,left:buildBVH(nodes.slice(0,half)),right:buildBVH(nodes.slice(half))};
}
export function querySphere(bvh,p,r,fn) {
    let d=0;
    for(let k=0;k<3;k++) d+=Math.max(bvh.min[k]-p[k],0,p[k]-bvh.max[k])**2;
    if(d>r*r) return;
    if(bvh.nodes) bvh.nodes.forEach(fn); else {querySphere(bvh.left,p,r,fn);querySphere(bvh.right,p,r,fn);}
}
export function pick(bvh,origin,dir) {
    let hit=null,best=Infinity;
    function visit(box) {
        let near=0,far=best;
        for(let k=0;k<3;k++) {
            if(Math.abs(dir[k])<1e-12) {if(origin[k]<box.min[k]||origin[k]>box.max[k]) return;continue;}
            let a=(box.min[k]-origin[k])/dir[k],b=(box.max[k]-origin[k])/dir[k];
            if(a>b) [a,b]=[b,a]; near=Math.max(near,a);far=Math.min(far,b);
            if(near>far) return;
        }
        if(box.nodes) box.nodes.forEach(root=>leaves(root,node=>{
            const t=rayTriangle(origin,dir,node.v);
            if(t!==null&&t<best) {best=t;hit={node,root,point:add(origin,mul(dir,t))};}
        }));else {visit(box.left);visit(box.right);}
    }
    visit(bvh);return hit;
}
export function paint(node,point,radius,state,view,budget) {
    if(distanceSquared(point,node.v)>radius*radius) return false;
    if(dot(cross(sub(node.v[1],node.v[0]),sub(node.v[2],node.v[0])),view)<=0) return false;
    if(node.children) {let changed=false;node.children.forEach(c=>{changed=paint(c,point,radius,state,view,budget)||changed;});return changed;}
    if(node.state===state) return false;
    const inside=node.v.every(v=>dot(sub(v,point),sub(v,point))<=radius*radius);
    const edge=Math.max(...node.v.map((v,i)=>Math.hypot(...sub(v,node.v[(i+1)%3]))));
    if(inside || edge<=Math.max(0.15,radius/5) || node.depth>=16) {node.state=state;return true;}
    if(budget.left<4) throw Error('This painting is too detailed. Undo a stroke or use a larger brush.');
    budget.left-=4;node.count=3;node.side=0;
    node.children=splitVertices(node.v,3).map(v=>({v,state:node.state,depth:node.depth+1}));
    let changed=false;node.children.forEach(c=>{changed=paint(c,point,radius,state,view,budget)||changed;});return changed;
}
export class PaintModel {
    constructor(scene) {
        if(scene.version!==1||!scene.parts.length||!scene.colors.length||scene.colors.length>32) throw Error('This model cannot be opened.');
        this.scene=scene;this.restore(scene.parts.map(p=>({id:p.id,trees:p.trees})));
    }
    restore(parts) {
        if(parts.length!==this.scene.parts.length) throw Error('This draft belongs to another model.');
        this.budget={left:1000000};this.roots=[];
        this.parts=this.scene.parts.map((p,i)=>{
            if(parts[i].id!==p.id||parts[i].trees.length!==p.faces.length) throw Error('This draft belongs to another model.');
            const roots=p.faces.map((face,f)=>{
                const root=parseTree(parts[i].trees[f],face.map(v=>p.vertices[v]),this.scene.colors.length,this.budget);
                root.part=i;return root;
            });this.roots.push(...roots);return roots;
        });
        this.bvh=buildBVH([...this.roots]);
    }
    snapshot() { return this.parts.map((roots,i)=>({id:this.scene.parts[i].id,trees:roots.map(encodeTree)})); }
    dab(point,radius,state,view) {let changed=false;querySphere(this.bvh,point,radius,root=>{changed=paint(root,point,radius,state,mul(view,this.scene.parts[root.part].normalSign||1),this.budget)||changed;});return changed;}
    fillPart(part,state) {
        const count=node=>1+(node.children?node.children.reduce((sum,c)=>sum+count(c),0):0);
        this.parts[part].forEach(root=>{this.budget.left+=count(root)-1;delete root.children;root.state=state;});
    }
}
