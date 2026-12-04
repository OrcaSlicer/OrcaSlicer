// Offline page interaction checks. Executes the shipped script against a minimal DOM and fake host.
// No browser, network, printer or persistent project is opened.
const {readFileSync} = require('node:fs');
const {join} = require('node:path');
const vm = require('node:vm');
const test = require('node:test');
const assert = require('node:assert/strict');
const source = readFileSync(join(__dirname, '../../plugins/tmt_planner.py'), 'utf8');
const script = source.split('<script>')[1].split('</script>')[0];

function page() {
  const elements = new Map(), sent = [], quantities = [], checkedColors = [];
  let receive, poll;
  const document = {activeElement: {tagName: 'BODY'}, hidden: false, addEventListener() {}};
  function element(id) {
    if (!elements.has(id)) elements.set(id, {
      id, dataset: {}, hidden: false, disabled: false, open: false, value: '', textContent: '', tagName: 'BUTTON',
      setAttribute(name, value) { this[name] = value; }, removeAttribute(name) { delete this[name]; },
      focus() { document.activeElement = this; }, reportValidity() {},
      showModal() { this.open = true; }, close() { this.open = false; },
    });
    return elements.get(id);
  }
  const tabs = ['next', 'parts', 'history'].map(id => Object.assign(element('tab-'+id), {dataset: {tab: id}}));
  const steps = [1, 2, 3, 4].map(id => Object.assign(element('step-'+id), {dataset: {step: String(id)}}));
  document.getElementById = element;
  document.createElement = () => ({textContent: '', get innerHTML() { return this.textContent.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;'); }});
  document.querySelectorAll = selector => ({'[data-tab]': tabs, '[data-step]': steps, '[data-quantity]': quantities,
    '[data-color]:checked': checkedColors}[selector] || []);
  vm.runInNewContext(script, {document, orca: {postMessage: m => sent.push(JSON.parse(JSON.stringify(m))), onMessage: fn => receive = fn}, setInterval: fn => poll = fn});
  function respond(payload) { receive(JSON.parse(JSON.stringify(payload))); }
  return {element, sent, quantities, checkedColors, respond, poll: () => poll(),
    click: id => element(id).onclick(),
    reply(payload={}) { const m=sent.at(-1); respond({command:m.command,request_id:m.request_id,...payload}); }};
}
function snapshot() {
  return {context_token:'original-context',fleet_token:'spools',scanning:false,
    production:{model_id:7,project_id:'tmt',saved:true,revision:2,
      parts:[{key:'wheel',name:'Wheel',required:2,usable:0,outstanding:1,remaining:1}],
      runs:[{id:'run-1',plate_name:'Wheels',printer_name:'One',recorded_at:'today',parts:[{key:'wheel',printed:1,accepted:0}],reviews:[]}]},
    printers:[{destination:'one',name:'One',connected:true,state:'reported',filaments:[{material:'PLA',color:'#FF0000',slot:'0'}]}],
    plates:[{plate:1,name:'Wheels'}],color_choices:[],
    guidance:{stage:2,title:'Plan your next prints',body:'Plan the remaining pieces.',action:'arrange',label:'Arrange plates'}};
}

test('opening and polling only read progress; errors survive a refresh', () => {
  const p=page(); assert.deepEqual(p.sent,[{command:'refresh'}]);
  p.respond({snapshot:snapshot()});p.poll();
  assert.equal(p.sent.at(-1).command,'refresh');
  p.click('nextAction');p.reply({error:'No compatible filament is loaded.'});
  p.respond({snapshot:snapshot()});
  assert.equal(p.element('notice').textContent,'No compatible filament is loaded.');
  assert.equal(p.element('notice').hidden,false);
  assert.equal(p.sent.filter(x=>x.command==='rescan').length,0);
});

test('only an applied arrangement offers to open Prepare', () => {
  const p=page();p.respond({snapshot:snapshot()});p.click('nextAction');
  assert.equal(p.sent.at(-1).command,'arrange');p.reply();
  assert.equal(p.element('nextAction').textContent,'Arrange plates');
  p.respond({snapshot:{...snapshot(),plan_applied:true}});
  assert.equal(p.element('guideTitle').textContent,'Your plates are arranged. Time to slice.');
  assert.equal(p.element('nextAction').textContent,'Open Prepare');
  p.click('nextAction');assert.equal(p.sent.at(-1).command,'navigate');
  assert.equal(p.sent.at(-1).destination,'prepare');assert.equal(p.sent.at(-1).expected.model_id,7);
});

test('the planner lists locked plates and updates when they are unlocked in Prepare', () => {
  const p=page(), data=snapshot();
  data.plates.push({plate:2,name:'Wheel <left>',locked:true},{plate:3,name:'',locked:true});
  p.respond({snapshot:data});
  assert.equal(p.element('lockedPlates').hidden,false);
  assert.equal(p.element('lockedPlateSummary').textContent,'2 locked plates');
  assert.equal(p.element('lockedPlateList').innerHTML,'<li>Plate 2 — Wheel &lt;left&gt;</li><li>Plate 3</li>');
  data.plates[1].locked=false;
  p.respond({snapshot:data});
  assert.equal(p.element('lockedPlateSummary').textContent,'1 locked plate');
  data.plates[2].locked=false;
  p.respond({snapshot:data});
  assert.equal(p.element('lockedPlates').hidden,true);
});

test('unlocking all plates stays in the planner and waits for an updated lock list', () => {
  const p=page(), data=snapshot();
  data.can_unlock_plates=true;
  data.plates[0].locked=true;
  p.respond({snapshot:data});
  p.element('unlockPlates').focus();
  p.click('unlockPlates');
  assert.equal(p.sent.at(-1).command,'unlock');
  assert.equal(p.sent.at(-1).expected.model_id,7);
  assert.equal(p.element('unlockPlates').disabled,true);
  assert.equal(p.element('lockedPlates').hidden,false);
  p.reply({error:'The plates changed. Try again.'});
  assert.equal(p.element('unlockPlates').disabled,false);
  assert.equal(p.element('lockedPlates').hidden,false);
  p.click('unlockPlates');
  data.plates[0].locked=false;
  p.reply({snapshot:data,notice:'Plates unlocked.'});
  assert.equal(p.element('lockedPlates').hidden,true);
  assert.equal(p.element('notice').textContent,'Plates unlocked.');
  assert.deepEqual(p.sent.map(m=>m.command),['refresh','unlock','unlock']);
});

test('changing project clears the arrangement handoff and uses the new project guard', () => {
  const p=page();p.respond({snapshot:snapshot()});p.click('nextAction');p.reply();
  p.respond({snapshot:{...snapshot(),plan_applied:true}});
  const next=snapshot();next.production.model_id=9;next.context_token='other-project';
  p.respond({snapshot:next});assert.equal(p.element('nextAction').textContent,'Arrange plates');
  p.click('nextAction');assert.equal(p.sent.at(-1).expected.model_id,9);
});

test('failed review saves preserve entered counts and the original review guard', () => {
  const p=page();p.respond({snapshot:snapshot()});
  p.element('runs').onclick({target:{closest:()=>({dataset:{run:'run-1'}})}});
  p.quantities.push({dataset:{quantity:'wheel'},value:'1',max:'1',reportValidity(){}});
  const changed=snapshot();changed.production.revision=3;changed.context_token='changed-context';
  p.respond({snapshot:changed});p.click('saveReview');
  assert.equal(p.sent.at(-1).expected.revision,2);
  assert.equal(p.sent.at(-1).expected.context_token,'original-context');
  assert.deepEqual(p.sent.at(-1).quantities,{wheel:1});
  assert.equal(p.element('review').open,true);
  p.reply({error:'Progress changed.'});
  assert.equal(p.element('review').open,true);assert.equal(p.quantities[0].value,'1');
  assert.match(p.element('reviewError').textContent,/Progress changed/);
  assert.equal(p.element('saveReview').disabled,false);
});

test('only a successful review closes the editor and returns to the next step', () => {
  const p=page();p.respond({snapshot:snapshot()});
  p.element('runs').onclick({target:{closest:()=>({dataset:{run:'run-1'}})}});
  p.quantities.push({dataset:{quantity:'wheel'},value:'0',max:'1',reportValidity(){}});
  p.click('saveReview');p.reply({snapshot:snapshot()});
  assert.equal(p.element('review').open,false);
  assert.equal(p.element('tab-next')['aria-selected'],'true');
  assert.match(p.element('notice').textContent,/Result saved/);
});

test('unrelated refresh replies cannot unlock a pending update', () => {
  const p=page();p.respond({snapshot:snapshot()});p.click('nextAction');
  p.respond({command:'refresh',snapshot:snapshot()});
  assert.equal(p.element('nextAction').disabled,true);
  p.reply({error:'Try again.'});assert.equal(p.element('nextAction').disabled,false);
});

test('the next quantity edit uses the acknowledged revision even with keyboard focus in the field', () => {
  const p=page(), input=p.element('wheelTarget');
  p.respond({snapshot:snapshot()});
  Object.assign(input,{tagName:'INPUT',dataset:{target:'wheel'},value:'3'});input.focus();
  p.element('partRows').onchange({target:input});
  const next=snapshot();next.production.revision=3;next.production.parts[0].required=3;
  p.reply({snapshot:next});
  input.value='4';p.element('partRows').onchange({target:input});
  assert.equal(p.sent.at(-1).quantity,4);
  assert.equal(p.sent.at(-1).expected.revision,3);
});

test('an unavailable printer falls back to Automatic in the actual plan', () => {
  const p=page();p.respond({snapshot:snapshot()});
  p.element('partRows').onchange({target:{dataset:{override:'wheel'},value:'one'}});
  const next=snapshot();next.printers[0].destination='two';next.fleet_token='after-disconnect';
  p.respond({snapshot:next});
  assert.match(p.element('notice').textContent,/automatic.*Wheel/i);
  p.click('nextAction');assert.deepEqual(p.sent.at(-1).overrides,{});
});

test('rescanning a connected chosen printer retains its visible override', () => {
  const p=page();p.respond({snapshot:snapshot()});
  p.element('partRows').onchange({target:{dataset:{override:'wheel'},value:'one'}});
  const checking=snapshot();checking.printers[0].state='checking';checking.printers[0].filaments=[];
  p.respond({snapshot:checking});assert.match(p.element('partRows').innerHTML,/One \(check filament\)/);
  p.respond({snapshot:snapshot()});p.click('nextAction');assert.deepEqual(p.sent.at(-1).overrides,{wheel:'one'});
});

test('one click waits for fresh filament and arranges with original colors by default', () => {
  const p=page(), stale=snapshot();
  stale.printers[0].state='rescan'; stale.printers[0].filaments=[];
  p.respond({snapshot:stale});p.click('nextAction');
  assert.equal(p.sent.at(-1).command,'rescan');
  p.reply({snapshot:{...stale,scanning:true}});
  assert.equal(p.element('nextAction').textContent,'Cancel arrangement');
  const fresh=snapshot();fresh.fleet_token='new-spools';
  p.respond({snapshot:fresh});
  assert.equal(p.sent.at(-1).command,'arrange');
  assert.equal(p.sent.at(-1).expected.fleet_token,'new-spools');
  assert.deepEqual(p.sent.at(-1).approvals,[]);
});

test('a spool check never carries an arrangement into a different project', () => {
  const p=page(), stale=snapshot();
  stale.printers[0].state='stale';p.respond({snapshot:stale});p.click('nextAction');
  const other=snapshot();other.production.model_id=72;
  p.reply({snapshot:other});
  assert.equal(p.sent.filter(x=>x.command==='arrange').length,0);
});

test('an arrangement with no matching spools ends the wait and shows what to do next', () => {
  const p=page(), ready=snapshot();
  p.respond({snapshot:ready});p.click('nextAction');
  const working={...ready,arranging:true,guidance:{...ready.guidance,action:'working'}};
  p.reply({snapshot:working});
  assert.equal(p.element('nextAction').disabled,true);
  const outcome='Load filament that matches the requested material and color, then arrange again.';
  p.respond({snapshot:{...ready,arrangement_notice:outcome}});
  assert.equal(p.element('nextAction').disabled,false);
  assert.equal(p.element('notice').textContent,outcome);
});

test('arrange sends only the explicitly approved shade and keeps it while the spool is reported', () => {
  const p=page(), data=snapshot();
  data.required_colors=[{material:'PETG',color:'#5E43B7',exact:[]},{material:'PETG',color:'#F55A74',exact:[]}];
  const purple={material:'PETG',wanted:'#5E43B7',loaded:'#A03CF7'};
  data.color_choices=[{...purple,printers:['One'],nearby:false},
    {material:'PETG',wanted:'#F55A74',loaded:'#A03CF7',printers:['One'],nearby:false}];
  data.printers[0].filaments=[{material:'PETG',color:'#A03CF7',slot:'0'}];
  p.respond({snapshot:data});
  assert.equal(p.element('reviewColors').hidden,false);
  assert.match(p.element('colors').innerHTML,/#5E43B7.*#A03CF7.*#F55A74/);
  p.checkedColors.push({dataset:{color:'0'}});
  p.element('colors').onchange();
  data.fleet_token='other-printer-stale';
  data.printers.push({destination:'two',name:'Two',connected:true,state:'stale',filaments:[]});
  p.respond({snapshot:data});
  p.click('nextAction');
  assert.equal(p.sent.at(-1).command,'arrange');
  assert.deepEqual(p.sent.at(-1).approvals,[purple]);
});
