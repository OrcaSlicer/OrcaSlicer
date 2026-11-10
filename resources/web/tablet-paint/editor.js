import {PaintModel,add,sub,mul,dot,cross,norm,leaves,pick} from './paint-model.js';
import {connectedRegion} from './paintmesh-tools.js';
const $=id=>document.getElementById(id), canvas=$('canvas');
let model, scene, gl, program, vao, vertexCount=0, dirty=true, tool='brush',color=1,locked=false;
let center=[0,0,0],extent=50,yaw=.65,pitch=.4,zoom=1,pan=[0,0],rotation=false;
let history=[],future=[],stroke=null,pointers=new Map(),lastTouch=null,saveTimer,lastPenTime=0,lastFrame='';
const draftKey='porca-paint:'+location.pathname;
let fingerprint='',initialStatus=null;
function notice(message) {$('notice').textContent=message;$('notice').hidden=!message;}
function axes(){const view=[Math.sin(yaw)*Math.cos(pitch),-Math.cos(yaw)*Math.cos(pitch),Math.sin(pitch)];return {view,right:norm(cross([0,0,1],view)),up:cross(view,norm(cross([0,0,1],view)))};}
function offset(){return innerWidth>760?-.18:0;}
function ray(x,y){const {view,right,up}=axes(),rect=canvas.getBoundingClientRect(),aspect=rect.width/rect.height,s=extent/zoom;
    return {origin:add(center,add(mul(view,extent*4),add(mul(right,((x/rect.width*2-1-offset())*aspect)*s+pan[0]),mul(up,(1-y/rect.height*2)*s+pan[1])))),dir:mul(view,-1)};}
function compile(type,source){const shader=gl.createShader(type);gl.shaderSource(shader,source);gl.compileShader(shader);if(!gl.getShaderParameter(shader,gl.COMPILE_STATUS))throw Error('The 3D view could not start.');return shader;}
function initGL(){
    gl=canvas.getContext('webgl2',{alpha:true,antialias:true,preserveDrawingBuffer:false});
    if(!gl)throw Error('This browser cannot show the 3D view. Try a recent version of Safari.');
    program=gl.createProgram();
    gl.attachShader(program,compile(gl.VERTEX_SHADER,`#version 300 es
    in vec3 position;in vec3 normal;in vec3 color;uniform vec3 center,right,up,view;uniform vec4 projection;uniform vec2 pan;
    out vec3 n;out vec3 c;void main(){vec3 d=position-center;gl_Position=vec4((dot(d,right)-pan.x)*projection.x+projection.w,(dot(d,up)-pan.y)*projection.y,-dot(d,view)*projection.z,1.);n=vec3(dot(normal,right),dot(normal,up),dot(normal,view));c=color;}`));
    gl.attachShader(program,compile(gl.FRAGMENT_SHADER,`#version 300 es
    precision highp float;in vec3 n;in vec3 c;out vec4 result;void main(){vec3 normal=normalize(n);float diffuse=max(0.,dot(normal,normalize(vec3(-.4,.7,1.))));float rim=pow(1.-abs(normal.z),3.)*.12;result=vec4(c*(.48+.52*diffuse)+rim,1.);}`));
    gl.linkProgram(program);if(!gl.getProgramParameter(program,gl.LINK_STATUS))throw Error('The 3D view could not start.');
    vao=gl.createVertexArray();gl.bindVertexArray(vao);gl.useProgram(program);
    gl.enable(gl.DEPTH_TEST);gl.disable(gl.CULL_FACE);
    canvas.addEventListener('webglcontextlost',event=>{event.preventDefault();locked=true;notice('The 3D view paused. Save your draft, then reload this page.');});
}
const buffers=[];
function upload(){
    const count=model.roots.reduce((n,r)=>{leaves(r,()=>n++);return n;},0);
    const data=new Float32Array(count*27);let i=0;
    const palette=scene.colors.map(c=>[1,3,5].map(n=>parseInt(c.slice(n,n+2),16)/255));
    for(const root of model.roots)leaves(root,node=>{
        const n=mul(norm(cross(sub(node.v[1],node.v[0]),sub(node.v[2],node.v[0]))),scene.parts[root.part].normalSign||1),c=palette[(node.state||scene.parts[root.part].base||1)-1]||palette[0];
        for(const v of node.v){data.set(v,i);data.set(n,i+3);data.set(c,i+6);i+=9;}
    });
    if(!buffers.length)buffers.push(gl.createBuffer());
    gl.bindVertexArray(vao);gl.bindBuffer(gl.ARRAY_BUFFER,buffers[0]);gl.bufferData(gl.ARRAY_BUFFER,data,gl.DYNAMIC_DRAW);
    ['position','normal','color'].forEach((name,i)=>{const loc=gl.getAttribLocation(program,name);gl.enableVertexAttribArray(loc);gl.vertexAttribPointer(loc,3,gl.FLOAT,false,36,i*12);});
    vertexCount=count*3;dirty=false;
}
function render(){
    if(gl&&!gl.isContextLost()&&model){
        const rect=canvas.getBoundingClientRect(),dpr=Math.min(devicePixelRatio||1,2),w=Math.round(rect.width*dpr),h=Math.round(rect.height*dpr);
        if(canvas.width!==w||canvas.height!==h){canvas.width=w;canvas.height=h;}
        const frame=[w,h,yaw,pitch,zoom,...pan,dirty].join(',');
        if(frame===lastFrame){requestAnimationFrame(render);return;}lastFrame=frame;
        if(dirty)upload();gl.viewport(0,0,w,h);gl.clearColor(0,0,0,0);gl.clear(gl.COLOR_BUFFER_BIT|gl.DEPTH_BUFFER_BIT);gl.useProgram(program);
        const a=axes();for(const key of ['right','up','view'])gl.uniform3fv(gl.getUniformLocation(program,key),a[key]);
        gl.uniform3fv(gl.getUniformLocation(program,'center'),center);
        gl.uniform2fv(gl.getUniformLocation(program,'pan'),pan);
        gl.uniform4f(gl.getUniformLocation(program,'projection'),zoom/extent/(w/h),zoom/extent,1/(extent*5),offset());
        gl.bindVertexArray(vao);gl.drawArrays(gl.TRIANGLES,0,vertexCount);
    }requestAnimationFrame(render);
}
function buttons(){ $('undo').disabled=locked||!history.length;$('redo').disabled=locked||!future.length;$('apply').disabled=locked||!model; }
function record(before){history.push(before);future=[];let bytes=history.reduce((n,v)=>n+v.length,0);while(history.length>1&&(history.length>30||bytes>20*1024*1024))bytes-=history.shift().length;buttons();}
function payload(){return {version:1,parts:model.snapshot()};}
function draft(){return JSON.stringify({version:1,fingerprint,parts:model.snapshot()});}
function persist(){clearTimeout(saveTimer);saveTimer=setTimeout(()=>{try{sessionStorage.setItem(draftKey,draft());$('draft-status').textContent='Draft saved on this iPad for this session.';}catch{$('draft-status').textContent='Use Save draft to keep a copy before closing this page.';}},500);}
function restore(parts){model.restore(parts);dirty=true;persist();buttons();}
function diameter(event){return Number($('size').value)*($('pressure').checked&&event.pointerType==='pen'?Math.max(.15,event.pressure||.5):1);}
function dab(event,x,y){
    const r=ray(x,y),hit=pick(model.bvh,r.origin,r.dir);if(!hit)return;
    if(tool==='picker'){$('palette').children[(hit.node.state||scene.parts[hit.root.part].base||1)-1]?.click();return;}
    if(tool==='part'){model.fillPart(hit.root.part,color);dirty=true;return;}
    if(tool==='triangle'){hit.node.state=color;dirty=true;return;}
    if(tool==='fill'){
        const facets=[];model.parts[hit.root.part].forEach(root=>leaves(root,node=>facets.push(node)));
        const base=scene.parts[hit.root.part].base||1;
        connectedRegion(facets,hit.node,node=>node.state||base,Number($('fill-angle').value)).forEach(node=>node.state=color);
        dirty=true;return;
    }
    dirty=model.dab(hit.point,diameter(event)/2,tool==='erase'?0:color,axes().view)||dirty;
}
function coords(e){const rect=canvas.getBoundingClientRect();return [e.clientX-rect.left,e.clientY-rect.top];}
function cursor(e){if(!model)return;const p=coords(e),size=diameter(e)*zoom/extent*canvas.clientHeight/2;$('cursor').hidden=e.pointerType==='touch'||!['brush','erase'].includes(tool)||rotation||locked;$('cursor').style.left=p[0]+'px';$('cursor').style.top=p[1]+'px';$('cursor').style.width=size+'px';$('cursor').style.height=size+'px';}
function rollback(message){if(stroke){model.restore(JSON.parse(stroke.before));stroke=null;dirty=true;}notice(message);}
canvas.addEventListener('pointerdown',e=>{
    if(!model||locked)return;
    if(e.pointerType==='touch'&&Date.now()-lastPenTime<500)return;
    if(e.pointerType==='pen'){lastPenTime=Date.now();pointers.clear();lastTouch=null;}
    e.preventDefault();canvas.setPointerCapture(e.pointerId);pointers.set(e.pointerId,{p:coords(e),type:e.pointerType});
    const painting=(e.pointerType==='pen'&&!rotation)||(e.pointerType==='mouse'&&e.button===0&&!rotation&&!e.altKey);
    if(painting&&!stroke){
        stroke={id:e.pointerId,before:JSON.stringify(model.snapshot()),last:coords(e)};
        try{dab(e,...coords(e));notice('');}catch(error){rollback(error.message);}
    }else if(!stroke){lastTouch=touchState();}
    cursor(e);
});
function touchState(){const ps=[...pointers.values()].filter(p=>p.type!=='pen').map(p=>p.p);if(!ps.length)return null;const c=ps.reduce((s,p)=>[s[0]+p[0]/ps.length,s[1]+p[1]/ps.length],[0,0]);return {center:c,distance:ps.length>1?Math.hypot(ps[0][0]-ps[1][0],ps[0][1]-ps[1][1]):0,count:ps.length};}
canvas.addEventListener('pointermove',e=>{
    if(e.pointerType==='pen')lastPenTime=Date.now();
    cursor(e);if(!model||locked||!pointers.has(e.pointerId))return;e.preventDefault();
    pointers.set(e.pointerId,{p:coords(e),type:e.pointerType});
    if(stroke){if(stroke.id!==e.pointerId||['fill','part','picker'].includes(tool))return;
        try{const samples=e.getCoalescedEvents?.();for(const sample of samples?.length?samples:[e]){
            const p=coords(sample),old=stroke.last,dist=Math.hypot(p[0]-old[0],p[1]-old[1]);
            const spacing=Math.max(1,diameter(sample)*zoom/extent*canvas.clientHeight/8),steps=Math.min(100,Math.max(1,Math.ceil(dist/spacing)));
            for(let j=1;j<=steps;j++)dab(sample,old[0]+(p[0]-old[0])*j/steps,old[1]+(p[1]-old[1])*j/steps);
            stroke.last=p;
        }}catch(error){rollback(error.message);}return;
    }
    const next=touchState();if(next&&lastTouch&&next.count===lastTouch.count){const dx=next.center[0]-lastTouch.center[0],dy=next.center[1]-lastTouch.center[1];
        if(next.count>1){if(lastTouch.distance>0)zoom=Math.max(.1,Math.min(20,zoom*next.distance/lastTouch.distance));pan[0]-=dx*2*extent/zoom/canvas.clientHeight;pan[1]+=dy*2*extent/zoom/canvas.clientHeight;}
        else{yaw-=dx*.008;pitch=Math.max(-1.5,Math.min(1.5,pitch+dy*.008));}
    }lastTouch=next;
});
function finishPointer(e,cancel=false){
    if(e.pointerType==='pen')lastPenTime=Date.now();
    pointers.delete(e.pointerId);lastTouch=touchState();
    if(stroke?.id===e.pointerId){if(cancel)rollback('Stroke canceled. Your earlier painting is safe.');else{const before=stroke.before;stroke=null;const after=JSON.stringify(model.snapshot());if(before!==after){record(before);persist();}}}
    $('cursor').hidden=true;
}
canvas.addEventListener('pointerup',e=>finishPointer(e));canvas.addEventListener('pointercancel',e=>finishPointer(e,true));
canvas.addEventListener('lostpointercapture',e=>{if(pointers.has(e.pointerId))finishPointer(e,true);});
canvas.addEventListener('pointerleave',()=>$('cursor').hidden=true);
canvas.addEventListener('contextmenu',e=>e.preventDefault());
canvas.addEventListener('wheel',e=>{e.preventDefault();zoom=Math.max(.1,Math.min(20,zoom*Math.exp(-e.deltaY*.001)));},{passive:false});
$('home').onclick=()=>{zoom=1;pan=[0,0];yaw=.65;pitch=.4;};
$('rotate').onclick=()=>{rotation=!rotation;$('rotate').setAttribute('aria-pressed',String(rotation));};
$('size').oninput=()=>{$('size-value').textContent=$('size').value+' mm';};
document.querySelectorAll('[data-tool]').forEach(button=>button.onclick=()=>{
    if(stroke||locked)return;
    tool=button.dataset.tool;rotation=false;$('rotate').setAttribute('aria-pressed','false');
    document.querySelectorAll('[data-tool]').forEach(b=>b.setAttribute('aria-pressed',String(b===button)));
    $('brush-options').hidden=!['brush','erase'].includes(tool);$('fill-options').hidden=tool!=='fill';
    $('tool-help').textContent={brush:'Paint with your Pencil. Use your fingers to move the view.',erase:'Restore the original filament color under your Pencil.',fill:'Tap a connected area to fill it. Existing colors and sharp edges stop the fill.',triangle:'Paint the small triangle under your Pencil.',picker:'Tap the model to choose its filament color.',part:'Tap a part to color all of it.'}[tool];
});
$('fill-angle').oninput=()=>{$('fill-angle-value').textContent=$('fill-angle').value+'°';};
$('undo').onclick=()=>{if(locked||stroke||!history.length)return;future.push(JSON.stringify(model.snapshot()));restore(JSON.parse(history.pop()));};
$('redo').onclick=()=>{if(locked||stroke||!future.length)return;history.push(JSON.stringify(model.snapshot()));restore(JSON.parse(future.pop()));};
$('save').onclick=()=>{if(!model)return;const blob=new Blob([draft()],{type:'application/json'}),url=URL.createObjectURL(blob),link=document.createElement('a');link.href=url;link.download='Porca-paint-draft.json';link.click();setTimeout(()=>URL.revokeObjectURL(url),3000);};
$('load').onchange=async e=>{
    const file=e.target.files[0];if(!file||!model||locked)return;
    try{if(file.size>16*1024*1024)throw Error('This draft is too large.');const data=JSON.parse(await file.text());if(data.version!==1||data.fingerprint!==fingerprint)throw Error('This draft belongs to a different model or painting session.');
        const before=JSON.stringify(model.snapshot());try{restore(data.parts);}catch(error){model.restore(JSON.parse(before));throw error;}record(before);notice('Draft restored.');
    }catch(error){notice(error.message);}e.target.value='';
};
const delay=ms=>new Promise(resolve=>setTimeout(resolve,ms));
async function request(path,options={}){const controller=new AbortController(),timer=setTimeout(()=>controller.abort(),20000);try{const response=await fetch(path,{...options,signal:controller.signal,cache:'no-store'});const data=await response.json();if(!response.ok)throw Error(data.message||'Porca could not accept the painting.');return data;}finally{clearTimeout(timer);}}
async function waitForApply(){
    for(let i=0;i<60;i++){
        const result=await request('status');
        if(result.state==='applied'){notice(result.message);$('apply').textContent='Applied ✓';$('draft-status').textContent='Saved to Porca. Save your project there to keep the painting.';try{sessionStorage.removeItem(draftKey);}catch{}return;}
        if(result.state==='rejected')throw Error(result.message);
        await delay(500);
    }throw Error('Porca has not confirmed the save yet. Keep your draft and check Porca before trying again.');
}
$('apply').onclick=async()=>{
    if(!model||locked||stroke)return;locked=true;clearTimeout(saveTimer);
    try{sessionStorage.setItem(draftKey,draft());}catch{}
    buttons();notice('Sending your painting to Porca…');
    try{const body=JSON.stringify(payload());if(body.length>16*1024*1024)throw Error('This painting is too large. Save a draft before simplifying it.');
        await request('apply',{method:'POST',headers:{'Content-Type':'application/json'},body});await waitForApply();
    }catch(error){locked=false;buttons();notice(error.name==='AbortError'?'Connection interrupted. Your draft is still here. Reconnect to the same Wi-Fi and try Apply again.':error.message);}
};
window.addEventListener('beforeunload',e=>{if(model&&history.length&&!locked){e.preventDefault();e.returnValue='';}});
function signature(value){let a=2166136261,b=5381;for(let i=0;i<value.length;i++){a=Math.imul(a^value.charCodeAt(i),16777619);b=Math.imul(b,33)^value.charCodeAt(i);}return `${value.length}:${a>>>0}:${b>>>0}`;}
async function start(){
    try{
        // A local-file fixture exercises the shipped UI without opening a socket.
        if(location.protocol==='file:'&&location.hash==='#offline-demo'){
            scene={version:1,object:1,name:'Offline painting demo',colors:['#ef927e','#79a9b5','#f3e7cf'],parts:[{id:1,name:'Cube',base:1,vertices:[[-15,-15,-15],[15,-15,-15],[15,15,-15],[-15,15,-15],[-15,-15,15],[15,-15,15],[15,15,15],[-15,15,15]],faces:[[0,2,1],[0,3,2],[4,5,6],[4,6,7],[0,1,5],[0,5,4],[1,2,6],[1,6,5],[2,3,7],[2,7,6],[3,0,4],[3,4,7]],trees:Array(12).fill('0')}]};
            $('apply').textContent='Offline demo';$('apply').onclick=()=>notice('Offline demo: no connection to Porca.');
        }else {
            initialStatus=await request('status');
            if(initialStatus.state==='applied'){locked=true;$('name').textContent='Painting applied';notice(initialStatus.message);return;}
            scene=await request('scene');
        }
        document.documentElement.dataset.porcaTheme=scene.theme==='light'?'light':'dark';
        fingerprint=signature(JSON.stringify(scene));model=new PaintModel(scene);initGL();
        center=mul(add(model.bvh.min,model.bvh.max),.5);extent=Math.max(1,Math.hypot(...sub(model.bvh.max,model.bvh.min))*.65);
        $('name').textContent=scene.name;$('save').disabled=false;
        scene.colors.forEach((c,i)=>{const button=document.createElement('button');button.style.backgroundColor=c;button.style.color=([1,3,5].reduce((sum,k,i)=>sum+parseInt(c.slice(k,k+2),16)*[.2126,.7152,.0722][i],0)>150?'#17191c':'#fff');button.textContent=String(i+1);button.title=`Filament ${i+1}`;button.setAttribute('aria-label',`Filament ${i+1}, ${c}`);button.setAttribute('aria-pressed',String(i===0));button.onclick=()=>{color=i+1;[...$('palette').children].forEach((b,j)=>b.setAttribute('aria-pressed',String(i===j)));$('color-name').textContent=`Painting with filament ${i+1}`;};$('palette').append(button);});
        $('color-name').textContent='Painting with filament 1';notice('');
        try{const saved=sessionStorage.getItem(draftKey);if(saved){const data=JSON.parse(saved);if(data.fingerprint===fingerprint){const before=JSON.stringify(model.snapshot());model.restore(data.parts);record(before);notice('Your draft has been restored.');}}}catch{notice('Your saved draft could not be restored. You can open a downloaded draft.');model=new PaintModel(scene);}
        if(initialStatus?.state==='rejected'){locked=true;notice(initialStatus.message);}
        if(initialStatus?.state==='applying'){locked=true;notice('Waiting for Porca to confirm your painting…');waitForApply().catch(error=>notice(error.message));}
        buttons();requestAnimationFrame(render);
    }catch(error){notice(error.message);$('name').textContent='Unable to open model';}
}
start();
