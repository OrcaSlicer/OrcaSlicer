// Adapted from Strata PaintMesh, src/core/paint/fill.ts (buildSourceTopology).
// Keep PaintMesh's geometric edge matching and midpoint T-joint traversal, but
// operate on Porca's existing leaves so all native split codes and 32 slots survive.
const key = point => point.map(value => Math.round(value * 1e6)).join(',');
const edgeKey = (a,b) => {const x=key(a),y=key(b);return x<y?`${x}|${y}`:`${y}|${x}`;};
const midpoint = (a,b) => a.map((value,i)=>Math.fround((Math.fround(value)+Math.fround(b[i]))/2));

export function connectedRegion(facets, seed, colorOf, angleDegrees=45) {
    if(facets.length>250000)throw Error('This painting is too detailed to fill at once. Use the brush or Fill whole part instead.');
    const points=new Set(), edges=new Map(), neighbors=facets.map(()=>new Set());
    const normal=triangle=>{
        const [a,b,c]=triangle,u=b.map((v,i)=>v-a[i]),v=c.map((v,i)=>v-a[i]);
        const n=[u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]],length=Math.hypot(...n);
        return n.map(value=>value/(length||1));
    };
    const normals=facets.map(facet=>normal(facet.v));
    facets.forEach((facet,index)=>facet.v.forEach((a,side)=>{
        const b=facet.v[(side+1)%3],id=edgeKey(a,b);
        points.add(key(a));points.add(key(b));
        if(!edges.has(id))edges.set(id,[]);
        edges.get(id).push(index);
    }));
    function connect(index,a,b,depth) {
        const matches=(edges.get(edgeKey(a,b))||[]).filter(other=>other!==index);
        if(matches.length){
            // Non-manifold edges are ambiguous. Do not flood into unrelated sheets.
            if(matches.length===1){neighbors[index].add(matches[0]);neighbors[matches[0]].add(index);}
            return;
        }
        if(depth>=16)return;
        const middle=midpoint(a,b);
        if(key(middle)===key(a)||key(middle)===key(b)||!points.has(key(middle)))return;
        connect(index,a,middle,depth+1);connect(index,middle,b,depth+1);
    }
    facets.forEach((facet,index)=>facet.v.forEach((a,side)=>connect(index,a,facet.v[(side+1)%3],0)));
    const start=facets.indexOf(seed);
    if(start<0)return [];
    const selected=[],visited=new Set([start]),queue=[start],color=colorOf(seed),limit=Math.cos(angleDegrees*Math.PI/180);
    while(queue.length){
        const index=queue.pop();selected.push(facets[index]);
        for(const other of neighbors[index]){
            if(visited.has(other)||colorOf(facets[other])!==color)continue;
            if(normals[index].reduce((sum,n,i)=>sum+n*normals[other][i],0)<limit-1e-7)continue;
            visited.add(other);queue.push(other);
        }
    }
    return selected;
}
