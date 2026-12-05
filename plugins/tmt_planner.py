# /// script
# requires-python = ">=3.12"
# [tool.orcaslicer.plugin]
# name = "TMT Planner"
# description = "Plan the remaining Toddler Mobility Trainer parts around your connected printers and loaded filament."
# author = "Strata Print Works"
# version = "0.1.0"
# ///
"""Porca TMT planner. Install this file through File > Plugins > Install local plugin, then activate it.
The TMT Planner tab appears in the main navigation.

Connections, geometry, production persistence and printing remain host-owned.
Opening the panel reads current reports; Rescan explicitly requests fresh reads.
Requires Porca's production_* host API; other hosts show a compatibility message.
"""
import json
import re

import orca


def opaque_color(value):
    if not isinstance(value, str):
        return None
    match = re.fullmatch(r"#?([0-9a-f]{6})(?:ff)?", value, re.IGNORECASE)
    return "#" + match[1].upper() if match else None


def filament_choices(snapshot, nearby):
    """List the required colors and the same-material spools the user can approve."""
    needed = {part["key"] for part in snapshot.get("production", {}).get("parts", [])
              if part.get("remaining", 0) > 0 and not part.get("outstanding", 0)}
    plates_needed = {instance["plate"] for obj in snapshot.get("objects", []) if obj.get("printable")
                     for instance in obj.get("instances", [])
                     if instance.get("printable") and instance.get("production_id") in needed}
    wanted = {(item.get("type", "").strip().upper(), opaque_color(item.get("colour", "")))
              for plate in snapshot.get("plates", []) if plate["plate"] in plates_needed
              for item in plate.get("filaments", []) if item.get("used")}
    loaded = {}
    for printer in snapshot.get("printers", []):
        if printer.get("state") != "reported" or not printer.get("connected") or not printer.get("destination"):
            continue
        for spool in printer.get("filaments", []):
            material = spool.get("material", "").strip().upper()
            color = opaque_color(spool.get("color", ""))
            if material and color:
                loaded.setdefault(material, {}).setdefault(color, set()).add(printer["name"])

    requirements = []
    choices = []
    for material, color in sorted((material, color) for material, color in wanted if material and color):
        spools = loaded.get(material, {})
        requirements.append({"material": material, "color": color, "exact": sorted(spools.get(color, []))})
        alternatives = [{"material": material, "wanted": color, "loaded": candidate,
                         "printers": sorted(printers), "nearby": nearby(material, color, candidate)}
                        for candidate, printers in spools.items() if candidate != color]
        choices.extend(sorted(alternatives, key=lambda option: (not option["nearby"], option["loaded"])))
    return requirements, choices


def next_step(snapshot):
    """Choose guidance from observed progress, never from a presumed print outcome."""
    p = snapshot.get("production", {})
    parts = p.get("parts", [])
    instances = [i for obj in snapshot.get("objects", []) if obj.get("printable")
                 for i in obj.get("instances", []) if i.get("printable")]
    remaining = sum(x.get("remaining", 0) for x in parts)
    ready = sum(x.get("remaining", 0) for x in parts if not x.get("outstanding", 0))
    pending = sum(x.get("outstanding", 0) for x in parts)
    required = sum(x.get("required", 0) for x in parts)

    def step(stage, title, body, action, label):
        return dict(stage=stage, title=title, body=body, action=action, label=label)

    if not instances and not parts:
        return step(1, "Open your TMT project", "Choose the 3MF containing the parts you want to make.", "open", "Open a 3MF…")
    if not p.get("saved"):
        return step(1, "Save your project to begin", "Your 3MF will carry the parts you need and the results of each print.", "save", "Save project…")
    first_run = not p.get("project_id")
    counted = {x["key"] for x in parts}
    identities = [x.get("production_id") for x in instances]
    new_parts = any(key not in counted for key in identities) or len(set(identities)) != len(identities)
    if snapshot.get("arranging"):
        return step(2, "Arranging your plates…", "Matching parts to printers and grouping the prints into stages.", "working", "Arranging plates…")
    if not first_run and not new_parts:
        if required == 0:
            return step(1, "Choose how many parts to make", "Set the quantities you need in Parts & quantities.", "parts", "Set quantities")
        if not ready and pending:
            return step(4, "Check your prints when they finish", f"{pending} pieces are waiting for your check. Failed pieces return to the next plan.", "history", "Review finished prints")
        if not remaining:
            return step(4, "All required pieces are confirmed good", "Save your latest results in the 3MF. You can correct a print result later if you find a bad piece.", "save", "Save project")
    if snapshot.get("scanning"):
        return step(2, "Checking loaded filament…", "Reading the spools on your connected printers.", "cancel", "Cancel check")
    printers = [x for x in snapshot.get("printers", []) if x.get("connected")]
    if not printers:
        return step(2, "Connect your printers", "Open Devices to connect a printer, then return here to arrange the plates.", "devices", "Open Devices")
    if all(not x.get("destination") or x.get("state") == "unavailable" for x in printers):
        return step(2, "Check your printers in Devices", "Choose a saved printer profile that can report its loaded filament.", "devices", "Open Devices")
    body = "Group the remaining parts into print stages in Prepare. Parts without a filament match stay on their plates in their original colors."
    if first_run:
        body = "Save this project to track each print. " + body
    return step(2, "Arrange your plates for printing", body, "arrange",
                "Save and arrange plates" if first_run else "Arrange plates")


PAGE = r"""
<style>
* { box-sizing: border-box; }
body { margin: 0 auto; max-width: 1120px; padding: 28px 32px; font: 14px/1.5 var(--orca-font, system-ui);
       color: var(--orca-fg); background: var(--orca-bg); }
h1 { font-size: 26px; margin: 0; } h2 { font-size: 21px; margin: 0 0 8px; } h3 { font-size: 16px; margin: 22px 0 8px; }
p { margin: 6px 0 12px; max-width: 72ch; } small, .muted { color: var(--orca-muted); }
button, select, input { font: inherit; } button { cursor: pointer; padding: 9px 15px; border-radius: 6px; }
button.quiet { color: var(--orca-fg); background: transparent; border: 1px solid var(--orca-border); }
button:disabled { opacity: .5; cursor: default; }
:focus-visible { outline: 2px solid var(--orca-accent) !important; outline-offset: 3px; }
input, select { color: var(--orca-fg); background: var(--orca-bg); border: 1px solid var(--orca-border); padding: 7px; border-radius: 4px; max-width: 230px; caret-color: var(--orca-accent); }
input[type=number] { width: 80px; } input[type=checkbox] { accent-color: var(--orca-accent); }
.actions, .chips, .pagehead, .rowhead { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; }
.actions { margin: 16px 0 0; } .pagehead, .rowhead { justify-content: space-between; }
#progress { margin-top: 12px; font-variant-numeric: tabular-nums; }
.steps { display: flex; list-style: none; gap: 24px; padding: 18px 0; margin: 18px 0 0; border-top: 1px solid var(--orca-border); color: var(--orca-muted); }
.steps li[aria-current=step] { color: var(--orca-fg); font-weight: 650; }
.steps span { display: inline-flex; align-items: center; justify-content: center; width: 25px; height: 25px; margin-right: 7px; border: 1px solid var(--orca-border); border-radius: 50%; }
.steps li[aria-current=step] span { background: var(--orca-accent); color: var(--orca-accent-fg); border-color: var(--orca-accent); }
#guide { padding: 22px 0 24px; } #guideTitle { font-size: 28px; line-height: 1.2; }
#guideBody { font-size: 15px; } #guideHint { margin-top: 10px; }
#lockedPlates { margin: 12px 0; padding-left: 12px; border-left: 2px solid var(--orca-accent); }
#lockedPlates .rowhead { align-items: flex-start; }
#lockedPlates details { border: 0; padding: 0; margin: 0; }
#lockedPlates p { margin: 4px 0 0; } #lockedPlateList { margin: 4px 0; padding-left: 22px; overflow-wrap: anywhere; }
#notice { margin: 12px 0; padding: 12px; border: 1px solid var(--orca-border); white-space: pre-wrap; }
#notice.error { border-color: var(--orca-accent); }
#reviewPrompt { padding: 16px 0; border-top: 1px solid var(--orca-border); }
.tabs { display: flex; flex-wrap: wrap; gap: 20px; border-bottom: 1px solid var(--orca-border); }
.tabs button { padding: 12px 0; border: 0; border-radius: 0; background: transparent; color: var(--orca-muted); }
.tabs button[aria-selected=true] { color: var(--orca-fg); border-bottom: 2px solid var(--orca-accent); font-weight: 650; }
section[role=tabpanel] { padding-top: 20px; }
details { border-top: 1px solid var(--orca-border); margin-top: 22px; padding-top: 14px; }
summary { cursor: pointer; font-weight: 600; } details > p { margin-top: 12px; }
.row { padding: 14px 0; border-bottom: 1px solid var(--orca-border); }
.choice { display: flex; gap: 10px; align-items: flex-start; padding: 12px 0; border-bottom: 1px solid var(--orca-border); }
.choice input { margin-top: 5px; } .chip { display: inline-flex; gap: 6px; align-items: center; }
.swatch { display: inline-block; width: 17px; height: 17px; border: 1px solid var(--orca-muted); border-radius: 50%; vertical-align: middle; }
.table-scroll { overflow-x: auto; } table { width: 100%; border-collapse: collapse; font-variant-numeric: tabular-nums; }
td, th { padding: 12px 8px; border-bottom: 1px solid var(--orca-border); text-align: left; } th { font-size: 12px; color: var(--orca-muted); } td.name { overflow-wrap: anywhere; min-width: 160px; }
[hidden] { display: none !important; }
dialog { color: var(--orca-fg); background: var(--orca-bg); border: 1px solid var(--orca-border); border-radius: 12px; width: min(640px, 94vw); max-height: 85vh; padding: 26px; }
dialog::backdrop { background: #0006; } .review-row { display: flex; justify-content: space-between; align-items: center; gap: 12px; }
#reviewError { white-space: pre-wrap; } ::selection { background: var(--orca-accent); color: var(--orca-accent-fg); }
@media(max-width:700px) { body { padding: 20px 16px; } .steps { gap: 10px; flex-wrap: wrap; } .steps li { flex: 1 0 42%; } #guideTitle { font-size: 24px; } .tabs { gap: 16px; } }
</style>
<header class="pagehead"><h1>TMT planner</h1><button id="saveProject" class="quiet" hidden>Save project</button></header>
<p id="progress" class="muted" hidden></p>
<div id="notice" role="status" aria-live="polite">Reading the open project…</div>
<div id="content" hidden>
  <ol class="steps" aria-label="Your printing workflow">
    <li data-step="1"><span>1</span>Choose parts</li><li data-step="2"><span>2</span>Plan prints</li>
    <li data-step="3"><span>3</span>Slice & print</li><li data-step="4"><span>4</span>Check results</li>
  </ol>
  <section id="guide" aria-labelledby="guideTitle">
    <h2 id="guideTitle"></h2><p id="guideBody"></p>
    <div id="lockedPlates" hidden>
      <div class="rowhead">
        <details><summary id="lockedPlateSummary"></summary><ul id="lockedPlateList"></ul></details>
        <button id="unlockPlates" class="quiet" hidden>Unlock all plates</button>
      </div>
      <p id="lockedPlatesHint" class="muted"></p>
    </div>
    <div class="actions"><button id="nextAction"></button><button id="reviewColors" class="quiet" hidden>Review loaded colors</button><button id="changePlan" class="quiet" hidden>Back to planning</button><button id="trackOnly" class="quiet" hidden>Save and track parts only</button></div>
    <p id="guideHint" class="muted"></p>
  </section>
  <div id="reviewPrompt" class="rowhead" hidden><span id="reviewCount"></span><button id="reviewFinished" class="quiet">Review finished prints</button></div>
  <div id="workTabs" class="tabs" role="tablist" aria-label="TMT planning">
    <button id="tab-next" role="tab" aria-selected="true" aria-controls="next" data-tab="next">Next step</button>
    <button id="tab-parts" role="tab" aria-selected="false" aria-controls="parts" data-tab="parts" tabindex="-1">Parts & quantities</button>
    <button id="tab-history" role="tab" aria-selected="false" aria-controls="history" data-tab="history" tabindex="-1">Print results</button>
  </div>
  <section id="next" role="tabpanel" aria-labelledby="tab-next">
    <div id="planningTools" hidden>
      <div class="rowhead"><div><strong>Moved or changed a spool?</strong><p class="muted">Check again so the next plan uses what is loaded now.</p></div>
        <button id="rescan" class="quiet">Rescan filament</button><button id="cancelScan" class="quiet" hidden>Cancel check</button></div>
      <section id="colorsSection" aria-labelledby="colorTitle" hidden>
        <h3 id="colorTitle" tabindex="-1">Filament for the next prints</h3>
        <p class="muted">If you’re happy with a different shade, check it for the requested color. When you print, select that spool in the printer dialog.</p>
        <div id="colors"></div>
      </section>
      <details id="printerDetails"><summary id="printerSummary">Printer details</summary><div id="printers"></div>
        <div class="actions"><button id="devices" class="quiet">Open Devices</button></div></details>
      <details><summary>Printing from another app?</summary><p>After starting a print outside Porca, record its plate here. Those pieces will wait for your result instead of appearing in another plan.</p>
        <div class="actions"><select id="plate" aria-label="Plate started elsewhere"></select><button id="record" class="quiet">Record this print</button></div></details>
    </div>
    <p id="setupHint" class="muted">Already printed some of these parts? Once tracking is on, record those prints under “Printing from another app?” and confirm the good pieces in Print results.</p>
  </section>
  <section id="parts" role="tabpanel" aria-labelledby="tab-parts" hidden>
    <div class="rowhead"><p>Set the total number you need. Confirmed good pieces and prints waiting for review are kept out of the next plan.</p><button id="count" class="quiet">Count new parts</button></div>
    <details id="overrideOptions"><summary>Choose printers yourself</summary><p>Leave Automatic selected to let the planner choose. Overrides still need a suitable bed, material and color.</p></details>
    <p id="partsEmpty" class="muted" hidden>Start tracking to see the parts and quantities here.</p>
    <div class="table-scroll"><table><thead><tr><th>Part</th><th>Total needed</th><th>Confirmed good</th><th>Awaiting check</th><th>Still to print</th><th class="overrideColumn" hidden>Printer</th></tr></thead><tbody id="partRows"></tbody></table></div>
  </section>
  <section id="history" role="tabpanel" aria-labelledby="tab-history" hidden>
    <h2>Which pieces came out good?</h2><p>Review a print after it finishes. If you find a bad piece later, choose <strong>Correct result</strong> and reduce the good count. It will return to the next plan.</p><div id="runs"></div>
  </section>
  <details id="printHelp"><summary>What happens after arranging?</summary>
    <ol><li>Choose <strong>Arrange plates</strong> to group parts by printer and print order.</li><li>Open <strong>Prepare</strong>, select a planned plate and choose <strong>Slice plate</strong>.</li><li>Check the printer and filament slots in the print dialog, then start that plate.</li><li>Return to <strong>Print results</strong> to count the good pieces.</li></ol>
    <p class="muted">Each plan arranges one copy of each remaining part. Extra quantities stay on your list for later prints.</p>
  </details>
</div>
<dialog id="review" aria-labelledby="reviewTitle"><h2 id="reviewTitle">Check print result</h2>
  <p>Count the good pieces. Leave failed or missing pieces at zero so they return to the next plan.</p><div id="reviewRows"></div>
  <div class="actions"><button id="allGood" class="quiet">All pieces good</button><button id="allBad" class="quiet">All pieces failed</button></div>
  <p id="reviewError" role="alert" hidden></p>
  <div class="actions"><button id="saveReview">Save result</button><button id="closeReview" class="quiet">Cancel</button></div>
</dialog>
<script>
(() => {
 const $ = id => document.getElementById(id);
 let snapshot, editing, choices = [], approvals = [], overrides = {}, project, fleet, busy = false, handoff = false;
 let requestId = 0, activeRequest = null, activeTab = 'next';
 let dismissedPlan, scanForArrangement, lastArrangementNotice;
 const escape = value => { const e = document.createElement('span'); e.textContent = String(value ?? ''); return e.innerHTML.replace(/"/g,'&quot;').replace(/'/g,'&#39;'); };
 const swatch = value => /^#[0-9a-f]{6}$/i.test(value || '') ? '<span class="swatch" style="background:'+value+'"></span>' : '';
 const send = message => orca.postMessage(message);
 const sameChoice = (a,b) => a.material===b.material && a.wanted===b.wanted && a.loaded===b.loaded;
 const guard = () => ({context_token: snapshot.context_token, fleet_token: snapshot.fleet_token,
     model_id: snapshot.production.model_id, project_id: snapshot.production.project_id, revision: snapshot.production.revision});
 function notice(text, error=false) { $('notice').textContent=text; $('notice').className=error?'error':''; $('notice').hidden=!text; }
 function setBusy(value) {
   busy=value; $('nextAction').disabled=value; $('saveReview').disabled=value; $('saveProject').disabled=value;
   $('unlockPlates').disabled=value;
   document.querySelectorAll('[data-target]').forEach(input=>input.readOnly=value);
 }
 function action(command, extra={}) {
   if(!snapshot || busy)return;
   notice(''); setBusy(true); activeRequest=++requestId;
   send({command,expected:guard(),...extra,request_id:activeRequest});
 }
 function showTab(tab, focus=false) {
   activeTab=tab;
   document.querySelectorAll('[data-tab]').forEach(x=>{const selected=x.dataset.tab===tab; x.setAttribute('aria-selected',String(selected)); x.tabIndex=selected?0:-1; $(x.dataset.tab).hidden=!selected;});
   if(snapshot)guidance();
   if(focus)$('tab-'+tab).focus();
 }
 function guidance() {
   const p=snapshot.production, g=snapshot.guidance;
   const printStep=handoff && g.stage===2 && !snapshot.scanning && !snapshot.arranging && !scanForArrangement;
   const stage=activeTab==='history'?4:activeTab==='parts'?1:printStep?3:g.stage;
   document.querySelectorAll('[data-step]').forEach(x=>{ if(Number(x.dataset.step)===stage)x.setAttribute('aria-current','step'); else x.removeAttribute('aria-current'); });
   $('guide').hidden=activeTab!=='next';
   $('guideTitle').textContent=printStep?'Your plates are arranged. Time to slice.':g.title;
   $('guideBody').textContent=printStep?'Open Prepare, select a planned plate and choose Slice plate. Then check its printer and filament slots before starting the print.':g.body;
   $('nextAction').textContent=printStep?'Open Prepare':g.label;
   $('nextAction').dataset.action=printStep?'prepare':g.action;
   $('nextAction').disabled=busy || g.action==='working';
   $('unlockPlates').disabled=busy || snapshot.arranging || !!scanForArrangement;
   $('changePlan').hidden=!printStep;
   $('reviewColors').hidden=printStep || g.action!=='arrange' || !(snapshot.required_colors||[]).length;
   $('trackOnly').hidden=!!p.project_id || !p.saved || !['arrange','devices'].includes(g.action) || !!scanForArrangement;
   $('guideHint').textContent=printStep?'After each print finishes, return here to confirm the good pieces.':
     g.action==='arrange'?'You can undo the arrangement in Prepare.':
     g.stage===4?'A printer reporting “finished” does not confirm that the pieces are good.':'';
   if(printStep && snapshot.unarranged>0)$('guideHint').textContent=snapshot.unarranged+' pieces stayed on their original plates. Check their filament and printer requirements before printing.';
   if(scanForArrangement) {
     $('guideTitle').textContent='Checking filament before arranging…';
     $('nextAction').textContent='Cancel arrangement'; $('nextAction').dataset.action='cancel';
   }
   $('guideHint').hidden=!$('guideHint').textContent;
   $('planningTools').hidden=!p.project_id;
   $('setupHint').hidden=!!p.project_id || g.action!=='arrange';
   $('workTabs').hidden=!p.project_id;
   $('printHelp').hidden=!p.project_id||activeTab!=='next';
   $('reviewPrompt').hidden=activeTab!=='next'||!p.parts.some(x=>x.outstanding>0)||g.action==='history';
   $('reviewCount').textContent=p.parts.reduce((n,x)=>n+x.outstanding,0)+' pieces are printing or awaiting your check.';
 }
 function render(data) {
   snapshot=data;
   const p=data.production,key=String(p.model_id)+':'+p.project_id;
   if(key!==project) { approvals=[]; overrides={}; handoff=false; dismissedPlan=undefined; lastArrangementNotice=undefined; project=key; notice(''); showTab('next'); }
   handoff=!!data.plan_applied && dismissedPlan!==data.context_token;
   choices=data.color_choices||[];
   const validApprovals=approvals.filter(approval=>choices.some(choice=>sameChoice(approval,choice)));
   if(fleet!==data.fleet_token && validApprovals.length<approvals.length)
     notice('A color you selected is no longer reported. Review the loaded colors again.');
   approvals=validApprovals;
   fleet=data.fleet_token;
   $('content').hidden=false;
   const total=p.parts.reduce((n,x)=>n+x.required,0),good=p.parts.reduce((n,x)=>n+Math.min(x.required,x.usable),0),
     pending=p.parts.reduce((n,x)=>n+x.outstanding,0),left=p.parts.reduce((n,x)=>n+x.remaining,0);
   $('progress').hidden=!p.project_id;
   $('progress').textContent=good+' of '+total+' pieces confirmed good · '+pending+' awaiting check · '+left+' still to print';
   $('saveProject').hidden=!p.project_id;
   $('count').disabled=!p.project_id||busy; $('record').disabled=!p.project_id||busy||!data.plates.length;
   const lockedPlates=data.plates.filter(plate=>plate.locked);
   $('lockedPlates').hidden=!lockedPlates.length;
   $('unlockPlates').hidden=!data.can_unlock_plates;
   $('lockedPlatesHint').textContent=data.can_unlock_plates?'Locked plates are skipped when you arrange prints.':
     'Locked plates are skipped. Use the lock icon in Prepare to include them.';
   $('lockedPlateSummary').textContent=lockedPlates.length===1?'1 locked plate':lockedPlates.length+' locked plates';
   $('lockedPlateList').innerHTML=lockedPlates.map(plate=>'<li>Plate '+escape(plate.plate)+(plate.name?' — '+escape(plate.name):'')+'</li>').join('');
   $('rescan').hidden=data.scanning; $('cancelScan').hidden=!data.scanning;
   const states={reported:'Loaded filament reported',failed:'Filament check failed. Try Rescan filament.',rescan:'Check loaded filament before planning.',checking:'Checking loaded filament…',stale:'Waiting for a fresh printer report.',unavailable:'This connection cannot report loaded filament.',setup:'Choose a saved printer profile in Devices.'};
   $('printerSummary').textContent='Printer details — '+data.printers.filter(x=>x.connected).length+' connected';
   $('printers').innerHTML=data.printers.length?data.printers.map(x=>'<div class="row"><div class="rowhead"><strong>'+escape(x.name)+'</strong><small>'+(!x.connected?'Awaiting connection':x.busy?'Printing now, available for later jobs':'Connected')+'</small></div><p class="muted">'+escape(!x.connected?'Open Devices to check the connection.':states[x.state]||x.state)+(x.destination||x.state==='setup'?'':' Save this printer with a profile in Devices before planning.')+'</p><div class="chips">'+x.filaments.map(f=>'<span class="chip">'+swatch(f.color)+escape(f.material)+' <small>slot '+escape(f.slot)+'</small></span>').join('')+'</div></div>').join(''):'<p>No connected printers yet. Open Devices to connect them, then return here.</p>';
   const requiredColors=data.required_colors||[];
   $('colorsSection').hidden=!requiredColors.length;
   $('colors').innerHTML=requiredColors.map(required=>{
     const alternatives=choices.flatMap((x,i)=>{
       if(x.material!==required.material || x.wanted!==required.color)return [];
       const checked=approvals.some(approval=>sameChoice(approval,x));
       return ['<label class="choice"><input type="checkbox" data-color="'+i+'" '+(checked?'checked':'')+'><span>'+
         'Use '+swatch(x.loaded)+escape(x.loaded)+'<br><small>Loaded on '+escape(x.printers.join(', '))+
         (x.nearby?' · Nearby shade':'')+'</small></span></label>'];
     }).join('');
     const status=required.exact.length?'Exact color loaded on '+required.exact.join(', '):
       alternatives?'Choose a loaded shade or load the requested color.':'Load a spool with this material and color.';
     return '<div class="row"><strong>'+escape(required.material)+' '+swatch(required.color)+escape(required.color)+
       '</strong><p class="muted">'+escape(status)+'</p>'+alternatives+'</div>';
   }).join('');
   const plateValue=$('plate').value;
   $('plate').innerHTML=data.plates.map(x=>'<option value="'+x.plate+'">'+escape(x.name||'Plate '+x.plate)+'</option>').join('');
   if(data.plates.some(x=>String(x.plate)===plateValue))$('plate').value=plateValue;
   const printers=data.printers.filter(x=>x.connected && x.destination && x.state==='reported' && x.filaments.length);
   const showOverrides=$('overrideOptions').open;
   const resetParts=p.parts.filter(x=>overrides[x.key] && !data.printers.some(y=>y.connected && y.destination===overrides[x.key]));
   if(resetParts.length) {
     resetParts.forEach(x=>delete overrides[x.key]);
     notice('Printer unavailable. Switched to automatic printer selection for '+resetParts.map(x=>x.name).join(', ')+'.');
   }
   function overrideOptions(part) {
     const chosen=overrides[part.key];
     let options='<option value="">Automatic</option>';
     if(chosen && !printers.some(y=>y.destination===chosen)) {
       const printer=data.printers.find(y=>y.destination===chosen);
       options+='<option selected disabled value="'+escape(chosen)+'">'+escape(printer.name)+' (check filament)</option>';
     }
     return options+printers.map(y=>'<option value="'+escape(y.destination)+'" '+(chosen===y.destination?'selected':'')+'>'+escape(y.name)+'</option>').join('');
   }
   $('partsEmpty').hidden=!!p.parts.length;
   $('partRows').innerHTML=p.parts.map(x=>'<tr><td class="name">'+escape(x.name)+'</td><td><input type="number" min="0" max="10000" step="1" value="'+x.required+'" data-target="'+escape(x.key)+'" aria-label="Total needed for '+escape(x.name)+'"></td><td>'+x.usable+'</td><td>'+x.outstanding+'</td><td>'+x.remaining+'</td><td class="overrideColumn" '+(showOverrides?'':'hidden')+'><select data-override="'+escape(x.key)+'" aria-label="Printer for '+escape(x.name)+'">'+overrideOptions(x)+'</select></td></tr>').join('');
   $('runs').innerHTML=p.runs.length?p.runs.slice().reverse().map(x=>{const latest=x.reviews.length?x.reviews[x.reviews.length-1].parts:x.parts,good=latest.reduce((n,q)=>n+q.accepted,0),printed=x.parts.reduce((n,q)=>n+q.printed,0);return '<div class="row"><div class="rowhead"><strong>'+escape(x.plate_name||'Print')+'</strong><button class="quiet" data-run="'+escape(x.id)+'">'+(x.reviews.length?'Correct result':'Review finished print')+'</button></div><p>'+escape(x.printer_name||'Printer not recorded')+' · '+escape(x.recorded_at)+'</p><small>'+(x.reviews.length?good+' of '+printed+' pieces confirmed good':'Check after printing finishes — '+printed+' pieces awaiting your result')+'</small></div>';}).join(''):'<p>No prints recorded yet. Prints sent through Porca appear here. For a print started in another app, use “Printing from another app?” on Next step.</p>';
   guidance();
   if(data.arrangement_notice && data.arrangement_notice!==lastArrangementNotice)notice(data.arrangement_notice,true);
   lastArrangementNotice=data.arrangement_notice;
 }
 orca.onMessage(message=>{
   const reply=message.request_id && message.request_id===activeRequest;
   if(reply) { activeRequest=null; setBusy(false); }
   if(message.error) {
     if($('review').open && message.command==='review') { $('reviewError').textContent=message.error+' Your entries are still here. Cancel to refresh if the project changed.'; $('reviewError').hidden=false; }
     else { if(reply)scanForArrangement=null; notice(message.error,true); if(snapshot)guidance(); }
     return;
   }
   if(reply && message.command==='review') { $('review').close(); handoff=false; showTab('next'); notice('Result saved. Failed or missing pieces are back in the next plan. Save the project to include these results in the 3MF.'); }
   if(reply && message.command==='arrange') { showTab('next'); }
   const focused=document.activeElement, editingField=['INPUT','SELECT'].includes(focused.tagName);
   if(message.snapshot && !busy && !$('review').open && (reply || scanForArrangement || !editingField)) {
     const target=focused.dataset?.target;
     render(message.snapshot);
     if(scanForArrangement)continueAfterScan();
     if(reply && target)Array.from(document.querySelectorAll('[data-target]')).find(el=>el.dataset.target===target)?.focus();
     if(reply && message.command==='unlock' && focused===$('unlockPlates') && $('lockedPlates').hidden) $('nextAction').focus();
   }
   if(message.notice)notice(message.notice);
 });
 document.querySelectorAll('[data-tab]').forEach((button,index)=>{
   button.onclick=()=>showTab(button.dataset.tab);
   button.onkeydown=event=>{ const tabs=Array.from(document.querySelectorAll('[data-tab]')); let next;
     if(event.key==='ArrowRight')next=(index+1)%tabs.length; if(event.key==='ArrowLeft')next=(index+tabs.length-1)%tabs.length;
     if(event.key==='Home')next=0;if(event.key==='End')next=tabs.length-1;
     if(next!==undefined){event.preventDefault();showTab(tabs[next].dataset.tab,true);}
   };
 });
 function continueAfterScan() {
   const waiting=scanForArrangement, now=guard();
   if(['context_token','model_id','project_id','revision'].some(key=>waiting.expected[key]!==now[key])) {
     scanForArrangement=null; guidance(); notice('The project changed. Arrange the plates again.'); return;
   }
   if(snapshot.scanning)return;
   const printers=snapshot.printers.filter(p=>p.connected && p.destination);
   const usable=printers.some(p=>p.state==='reported' && p.filaments.length);
   // A Bambu status message can arrive after the pull-based scan finishes.
   if(printers.some(p=>p.state==='stale' || p.state==='checking') && Date.now()<waiting.until)return;
   scanForArrangement=null; guidance();
   if(usable)action('arrange',{approvals,overrides});
   else notice('No loaded filament was reported. Check the spools in Devices, then arrange again.',true);
 }
 function perform(command) {
   if(command==='history'||command==='parts'){showTab(command,true);return;}
   if(['open','save','prepare','devices'].includes(command)){action('navigate',{destination:command});return;}
   if(command==='rescan'){approvals=[];dismissedPlan=snapshot.context_token;handoff=false;}
   if(command==='cancel')scanForArrangement=null;
   if(command==='arrange') {
     const printers=snapshot.printers.filter(p=>p.connected && p.destination && p.state!=='unavailable');
     const hasReportedSpools=printers.some(p=>p.state==='reported' && p.filaments.length);
     if(!hasReportedSpools || (!approvals.length && printers.some(p=>p.state!=='reported'))) {
       scanForArrangement={expected:guard(),until:Date.now()+15000};
       action('rescan'); guidance(); return;
     }
     action('arrange',{approvals,overrides}); return;
   }
   action(command);
 }
 $('nextAction').onclick=()=>perform($('nextAction').dataset.action);
 $('unlockPlates').onclick=()=>action('unlock');
 $('reviewColors').onclick=()=>$('colorTitle').focus();
 $('changePlan').onclick=()=>{dismissedPlan=snapshot.context_token;handoff=false;guidance();};
 $('trackOnly').onclick=()=>action('begin');
 $('reviewFinished').onclick=()=>showTab('history',true);
 $('saveProject').onclick=()=>perform('save'); $('devices').onclick=()=>perform('devices');
 $('count').onclick=()=>action('count'); $('rescan').onclick=()=>perform('rescan'); $('cancelScan').onclick=()=>action('cancel');
 $('record').onclick=()=>action('record',{plate:Number($('plate').value)});
 $('colors').onchange=()=>{
   approvals=Array.from(document.querySelectorAll('[data-color]:checked'),input=>{
     const {material,wanted,loaded}=choices[Number(input.dataset.color)];
     return {material,wanted,loaded};
   });
 };
 $('overrideOptions').ontoggle=()=>document.querySelectorAll('.overrideColumn').forEach(x=>x.hidden=!$('overrideOptions').open);
 $('partRows').onchange=event=>{const e=event.target;
   if(e.dataset.target) { const quantity=Number(e.value); if(e.value!==''&&Number.isInteger(quantity)&&quantity>=0&&quantity<=10000)action('target',{part_key:e.dataset.target,quantity}); else e.reportValidity(); }
   if(e.dataset.override) { if(e.value)overrides[e.dataset.override]=e.value;else delete overrides[e.dataset.override]; }
 };
 $('runs').onclick=event=>{
   const button=event.target.closest('[data-run]');if(!button||busy)return;
   const run=snapshot.production.runs.find(x=>x.id===button.dataset.run);if(!run)return;
   editing={run,expected:guard()};const previous=run.reviews.length?run.reviews[run.reviews.length-1].parts:run.parts;
   $('reviewTitle').textContent=(run.reviews.length?'Correct result: ':'Check result: ')+(run.plate_name||'Print');
   $('reviewRows').innerHTML=run.parts.map(x=>{const part=snapshot.production.parts.find(y=>y.key===x.key),accepted=previous.find(y=>y.key===x.key);return '<label class="row review-row"><span>'+escape(part?part.name:'Part')+'</span><span><input type="number" required min="0" step="1" max="'+x.printed+'" value="'+(accepted?accepted.accepted:0)+'" data-quantity="'+escape(x.key)+'"> good out of '+x.printed+'</span></label>';}).join('');
   $('reviewError').hidden=true;$('review').showModal();
 };
 $('allGood').onclick=()=>document.querySelectorAll('[data-quantity]').forEach(x=>x.value=x.max);
 $('allBad').onclick=()=>document.querySelectorAll('[data-quantity]').forEach(x=>x.value=0);
 $('closeReview').onclick=()=>{if(!busy)$('review').close();};
 $('review').oncancel=event=>{if(busy)event.preventDefault();};
 $('review').onclose=()=>{send({command:'refresh'});$('tab-'+activeTab).focus();};
 $('saveReview').onclick=()=>{
   if(busy)return;const quantities={};for(const e of document.querySelectorAll('[data-quantity]')){const value=Number(e.value);if(e.value===''||!Number.isInteger(value)||value<0||value>Number(e.max)){e.reportValidity();return;}quantities[e.dataset.quantity]=value;}
   $('reviewError').hidden=true;action('review',{run_id:editing.run.id,quantities,expected:editing.expected});
 };
 setInterval(()=>{if(!busy&&!$('review').open&&(scanForArrangement || (!document.hidden&&!['INPUT','SELECT'].includes(document.activeElement.tagName))))send({command:'refresh'});},3000);
 document.addEventListener('visibilitychange',()=>{if(!document.hidden&&!busy)send({command:'refresh'});});
 send({command:'refresh'});
})();
</script>
"""


class TMTPlanner(orca.pages.PagesPluginCapabilityBase):
    def get_name(self):
        return "TMT Planner"

    def get_ui(self):
        return PAGE

    def on_message(self, message):
        reply = {"command": message.get("command", "refresh"), "request_id": message.get("request_id")} if isinstance(message, dict) else {}
        if not hasattr(orca.host, "production_snapshot"):
            self.post_message({**reply, "error": "Open this plugin in an updated Porca build to plan and track your prints."})
            return
        try:
            if not isinstance(message, dict):
                raise ValueError("Unknown planner action.")
            command = message.get("command", "refresh")
            if command == "navigate":
                if not hasattr(orca.host, "production_open_step"):
                    raise ValueError("Update Porca to open this step directly. You can also use File for Open/Save, or the Prepare and Devices tabs above.")
                orca.host.production_open_step(message["destination"], message["expected"]["model_id"])
            elif command == "rescan":
                orca.host.production_rescan()
            elif command == "cancel":
                orca.host.production_cancel_rescan()
            elif command == "unlock":
                if not hasattr(orca.host, "production_unlock_plates"):
                    raise ValueError("Update Porca to unlock plates from the planner.")
                expected = message["expected"]
                orca.host.production_unlock_plates(expected["context_token"], expected["model_id"])
                reply["notice"] = "Plates unlocked."
            elif command in {"plan", "arrange"}:
                request = dict(message["expected"])
                request.update(approvals=message.get("approvals", []), overrides=message.get("overrides", {}))
                if command == "arrange":
                    if not hasattr(orca.host, "production_arrange"):
                        raise ValueError("Update Porca to arrange plates directly in Prepare.")
                    orca.host.production_arrange(json.dumps(request))
                else:
                    orca.host.production_plan(json.dumps(request))
                    self.post_message(reply)
                    return
            elif command in {"begin", "count", "enable_setups", "review", "target", "record"}:
                request = dict(message)
                request.pop("request_id", None)
                request.update(request.pop("expected"))
                orca.host.production_update(json.dumps(request))
            elif command != "refresh":
                raise ValueError("Unknown planner action.")
            snapshot = orca.host.production_snapshot()
            snapshot["can_unlock_plates"] = hasattr(orca.host, "production_unlock_plates")
            snapshot["required_colors"], snapshot["color_choices"] = filament_choices(snapshot, orca.host.production_color_options)
            snapshot["guidance"] = next_step(snapshot)
            self.post_message({**reply, "snapshot": snapshot})
        except (RuntimeError, ValueError, KeyError, TypeError) as error:
            self.post_message({**reply, "error": str(error)})

    def on_unload(self):
        if hasattr(orca.host, "production_cancel_rescan"):
            orca.host.production_cancel_rescan()


@orca.plugin
class TMTPlannerPlugin(orca.base):
    def register_capabilities(self):
        orca.register_capability(TMTPlanner)
